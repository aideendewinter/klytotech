// GPU skinning and morph targets (include/kly/anim_gpu.h): one thread per
// vertex. Morph entries (vertex-major, KlyMorphEntry) add their weighted
// deltas to the rest vertex, then linear-blend, dual-quaternion or
// centre-of-rotation skinning moves it into the palette's space. The previous output position is kept
// for motion vectors before the vertex is overwritten. Mirrors
// kly_anim_deform (engine/anim/anim_mesh.c).
import bindless;

struct SkinPush {
    uint rest;        // 48 B per vertex: pos3 normal3 tangent4 uv2
    uint skin;        // KlyVertexSkin, 24 B (NONE: every vertex on joint 0)
    uint offsets;     // uint per vertex + 1
    uint entries;     // KlyMorphEntry, 40 B
    uint weights;     // float per morph target
    uint palette;     // LBS: float4x4 column-major (64 B); DQ: real, dual, (scale, 0, 0, 0) (48 B);
                      // CoR: rows 0-2 of the affine matrix, then the rotation quaternion (64 B)
    uint output;      // KlyGpuVertex, 32 B
    uint prev;        // float4 per vertex (kly_renderer_zone_prev_positions)
    uint vertex_count;
    uint mode;        // 0 linear, 1 dual quaternion, 2 centres of rotation
    uint first;       // 1: no previous output yet
    uint morph_count;
    uint skin2;       // influences 5-8, KlyVertexSkin (NONE: four)
    uint centers;     // float4 per vertex: rest centre of rotation (mode 2)
};
[[vk::push_constant]] ConstantBuffer<SkinPush> pc;

static const uint NONE = 0xffffffffu;

int snorm16(float v) { return int(round(clamp(v, -1.0, 1.0) * 32767.0)); }

uint oct_encode(float3 n) {
    float l1 = abs(n.x) + abs(n.y) + abs(n.z);
    if (l1 <= 0.0) return 0;
    float x = n.x / l1, y = n.y / l1;
    if (n.z < 0.0) {
        float ox = (1.0 - abs(y)) * (x >= 0.0 ? 1.0 : -1.0);
        float oy = (1.0 - abs(x)) * (y >= 0.0 ? 1.0 : -1.0);
        x = ox;
        y = oy;
    }
    return (uint(snorm16(x)) & 0xffffu) | (uint(snorm16(y)) << 16);
}

float4 qmul(float4 a, float4 b) {
    return float4(a.w * b.xyz + b.w * a.xyz + cross(a.xyz, b.xyz), a.w * b.w - dot(a.xyz, b.xyz));
}

float3 qrot(float4 q, float3 v) {
    float3 t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

float4x4 load_mat(uint j) {
    RWByteAddressBuffer b = buf(pc.palette);
    float4 c0 = asfloat(b.Load4(j * 64)), c1 = asfloat(b.Load4(j * 64 + 16));
    float4 c2 = asfloat(b.Load4(j * 64 + 32)), c3 = asfloat(b.Load4(j * 64 + 48));
    return float4x4(c0, c1, c2, c3); // rows of the transposed matrix = columns
}

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_skin(uint3 id: SV_DispatchThreadID) {
    uint v = id.x;
    if (v >= pc.vertex_count) return;
    RWByteAddressBuffer rest = buf(pc.rest);
    float3 p = asfloat(load3(rest, v * 48));
    float3 n = asfloat(load3(rest, v * 48 + 12));
    float4 t4 = asfloat(rest.Load4(v * 48 + 24));
    float2 uv = asfloat(rest.Load2(v * 48 + 40));
    float3 t = t4.xyz;
    if (pc.morph_count != 0) {
        RWByteAddressBuffer off = buf(pc.offsets), ent = buf(pc.entries), w = buf(pc.weights);
        uint e0 = off.Load(v * 4), e1 = off.Load(v * 4 + 4);
        for (uint e = e0; e < e1; e++) {
            uint base = e * 40;
            uint target = ent.Load(base);
            float wt = asfloat(w.Load(target * 4));
            if (wt == 0.0) continue;
            p += asfloat(load3(ent, base + 4)) * wt;
            n += asfloat(load3(ent, base + 16)) * wt;
            t += asfloat(load3(ent, base + 28)) * wt;
        }
    }
    uint4 joints = uint4(0, 0, 0, 0), joints2 = uint4(0, 0, 0, 0);
    float4 wts = float4(1, 0, 0, 0), wts2 = float4(0, 0, 0, 0);
    if (pc.skin != NONE) {
        RWByteAddressBuffer sk = buf(pc.skin);
        uint2 jj = sk.Load2(v * 24);
        joints = uint4(jj.x & 0xffffu, jj.x >> 16, jj.y & 0xffffu, jj.y >> 16);
        wts = asfloat(sk.Load4(v * 24 + 8));
    }
    if (pc.skin != NONE && pc.skin2 != NONE) {
        RWByteAddressBuffer sk2 = buf(pc.skin2);
        uint2 jj = sk2.Load2(v * 24);
        joints2 = uint4(jj.x & 0xffffu, jj.x >> 16, jj.y & 0xffffu, jj.y >> 16);
        wts2 = asfloat(sk2.Load4(v * 24 + 8));
    }
    if (pc.mode == 1) {
        RWByteAddressBuffer pal = buf(pc.palette);
        float4 pivot = asfloat(pal.Load4(joints.x * 48));
        float4 br = float4(0, 0, 0, 0), bd = float4(0, 0, 0, 0);
        float sc = 0.0;
        for (uint k = 0; k < 8; k++) {
            float wk = k < 4 ? wts[k] : wts2[k - 4];
            uint jk = k < 4 ? joints[k] : joints2[k - 4];
            if (wk == 0.0) continue;
            float4 r = asfloat(pal.Load4(jk * 48)), d = asfloat(pal.Load4(jk * 48 + 16));
            sc += asfloat(pal.Load(jk * 48 + 32)) * wk;
            if (dot(r, pivot) < 0.0) wk = -wk;
            br += r * wk;
            bd += d * wk;
        }
        float len = length(br);
        float inv = len > 0.0 ? 1.0 / len : 0.0;
        br *= inv;
        bd *= inv;
        float3 tr = 2.0 * (br.w * bd.xyz - bd.w * br.xyz + cross(br.xyz, bd.xyz));
        p = qrot(br, p * sc) + tr;
        n = qrot(br, n);
        t = qrot(br, t);
    } else if (pc.mode == 2) {
        // v' = s R(q) (v - c) + (sum w M) c; s from the matrices' column
        // lengths (kly_mat4_uniform_scale), q blended with signs aligned to
        // the first influence's
        RWByteAddressBuffer pal = buf(pc.palette);
        float4 pivot = asfloat(pal.Load4(joints.x * 64 + 48));
        float4 r0 = float4(0, 0, 0, 0), r1 = float4(0, 0, 0, 0), r2 = float4(0, 0, 0, 0), bq = float4(0, 0, 0, 0);
        float sc = 0.0;
        for (uint k = 0; k < 8; k++) {
            float wk = k < 4 ? wts[k] : wts2[k - 4];
            uint jk = k < 4 ? joints[k] : joints2[k - 4];
            if (wk == 0.0) continue;
            uint b = jk * 64;
            float4 a0 = asfloat(pal.Load4(b)), a1 = asfloat(pal.Load4(b + 16)), a2 = asfloat(pal.Load4(b + 32));
            float4 q = asfloat(pal.Load4(b + 48));
            r0 += a0 * wk;
            r1 += a1 * wk;
            r2 += a2 * wk;
            float s = length(float3(a0.x, a1.x, a2.x)) + length(float3(a0.y, a1.y, a2.y)) + length(float3(a0.z, a1.z, a2.z));
            sc += s / 3.0 * wk;
            if (dot(q, pivot) < 0.0) wk = -wk;
            bq += q * wk;
        }
        float len = length(bq);
        bq = len > 0.0 ? bq / len : float4(0, 0, 0, 1);
        float3 c = asfloat(load3(buf(pc.centers), v * 16));
        float3 lc = float3(dot(r0.xyz, c) + r0.w, dot(r1.xyz, c) + r1.w, dot(r2.xyz, c) + r2.w);
        p = qrot(bq, (p - c) * sc) + lc;
        n = qrot(bq, n);
        t = qrot(bq, t);
    } else {
        float4x4 m = float4x4(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
        for (uint k = 0; k < 8; k++) {
            float wk = k < 4 ? wts[k] : wts2[k - 4];
            if (wk == 0.0) continue;
            m += load_mat(k < 4 ? joints[k] : joints2[k - 4]) * wk;
        }
        // m holds the columns as rows: p' = p.x * c0 + p.y * c1 + p.z * c2 + c3
        p = m[0].xyz * p.x + m[1].xyz * p.y + m[2].xyz * p.z + m[3].xyz;
        n = m[0].xyz * n.x + m[1].xyz * n.y + m[2].xyz * n.z;
        t = m[0].xyz * t.x + m[1].xyz * t.y + m[2].xyz * t.z;
    }
    n = normalize(n);
    t = normalize(t);
    RWByteAddressBuffer o = buf(pc.output);
    RWByteAddressBuffer pr = buf(pc.prev);
    float3 old = pc.first != 0 ? p : asfloat(o.Load4(v * 32).xyz);
    pr.Store4(v * 16, uint4(asuint(old), asuint(1.0f)));
    o.Store4(v * 32, uint4(asuint(p), oct_encode(n)));
    o.Store4(v * 32 + 16, uint4(oct_encode(t), asuint(uv), t4.w < 0.0 ? 1u : 0u));
}
