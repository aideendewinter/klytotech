// Max-depth pyramid (hierarchical Z), one dispatch per mip. Mip 0 copies the
// depth buffer; each further mip keeps the farthest depth of the texels it
// covers, including an odd remainder row/column, so the occlusion test is
// conservative. Mirrors kly_hiz_build_cpu.
import bindless;

struct HizPush {
    uint src_texture; // mip 0: sampled depth texture
    uint src_image;   // other mips: previous level (storage)
    uint dst_image;
    uint first;       // 1 for mip 0
    uint src_w, src_h, dst_w, dst_h;
};
[[vk::push_constant]] ConstantBuffer<HizPush> pc;

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_hiz(uint3 id: SV_DispatchThreadID) {
    if (id.x >= pc.dst_w || id.y >= pc.dst_h) return;
    float v = 0.0;
    if (pc.first != 0) {
        v = tex(pc.src_texture).Load(int3(int(id.x), int(id.y), 0)).r;
    } else {
        uint x0 = id.x * 2, x1 = id.x == pc.dst_w - 1 ? pc.src_w - 1 : min(id.x * 2 + 1, pc.src_w - 1);
        uint y0 = id.y * 2, y1 = id.y == pc.dst_h - 1 ? pc.src_h - 1 : min(id.y * 2 + 1, pc.src_h - 1);
        for (uint y = y0; y <= y1; y++) {
            for (uint x = x0; x <= x1; x++) v = max(v, img_r32f(pc.src_image)[uint2(x, y)]);
        }
    }
    img_r32f(pc.dst_image)[id.xy] = v;
}
