/* CPU evaluation of node ops: constant folding (exact IEEE operations
 * only, so folded constants are the same on every host) and editor
 * previews (everything with a CPU twin, including libm and the procedural
 * functions of shaders/kly_material.slang). */
#include "sg_internal.h"

#include <math.h>

#define LANES(d) for (uint32_t i = 0; i < (d); i++)

static float sat(float x) { return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; }
static float lerpf(float a, float b, float t) { return a + (b - a) * t; }

/* ---- procedural twins of kly_material.slang ---- */

static uint32_t hash1(uint32_t x) {
    x = x * 747796405u + 2891336453u;
    uint32_t w = ((x >> ((x >> 28u) + 4u)) ^ x) * 277803737u;
    return (w >> 22u) ^ w;
}
static uint32_t hash2(int32_t x, int32_t y) { return hash1((uint32_t)x ^ hash1((uint32_t)y + 0x9e3779b9u)); }
static uint32_t hash3(int32_t x, int32_t y, int32_t z) {
    return hash1((uint32_t)x ^ hash1((uint32_t)y ^ hash1((uint32_t)z + 0x85ebca6bu)));
}
static float rand2(int32_t x, int32_t y) { return (float)(hash2(x, y) >> 8) / 16777216.0f; }
static float rand3(int32_t x, int32_t y, int32_t z) { return (float)(hash3(x, y, z) >> 8) / 16777216.0f; }
static float fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

static float value_noise(float px, float py) {
    float fx = floorf(px), fy = floorf(py);
    int32_t ix = (int32_t)fx, iy = (int32_t)fy;
    float ux = fade(px - fx), uy = fade(py - fy);
    float a = rand2(ix, iy), b = rand2(ix + 1, iy), c = rand2(ix, iy + 1), d = rand2(ix + 1, iy + 1);
    return lerpf(lerpf(a, b, ux), lerpf(c, d, ux), uy);
}

static float value_noise3(const float *p) {
    float f[3], u[3];
    int32_t i[3];
    for (int k = 0; k < 3; k++) f[k] = floorf(p[k]), i[k] = (int32_t)f[k], u[k] = fade(p[k] - f[k]);
    float r[8];
    for (int k = 0; k < 8; k++) r[k] = rand3(i[0] + (k & 1), i[1] + ((k >> 1) & 1), i[2] + (k >> 2));
    float x0 = lerpf(lerpf(r[0], r[1], u[0]), lerpf(r[2], r[3], u[0]), u[1]);
    float x1 = lerpf(lerpf(r[4], r[5], u[0]), lerpf(r[6], r[7], u[0]), u[1]);
    return lerpf(x0, x1, u[2]);
}

static float grad_dot2(int32_t x, int32_t y, float dx, float dy) {
    float a = rand2(x, y) * 6.2831853f;
    return cosf(a) * dx + sinf(a) * dy;
}

static float gradient_noise(float px, float py) {
    float fx = floorf(px), fy = floorf(py);
    int32_t ix = (int32_t)fx, iy = (int32_t)fy;
    float x = px - fx, y = py - fy, ux = fade(x), uy = fade(y);
    float a = grad_dot2(ix, iy, x, y), b = grad_dot2(ix + 1, iy, x - 1, y);
    float c = grad_dot2(ix, iy + 1, x, y - 1), d = grad_dot2(ix + 1, iy + 1, x - 1, y - 1);
    return lerpf(lerpf(a, b, ux), lerpf(c, d, ux), uy) * 0.7071f + 0.5f;
}

static float gradient_noise3(const float *p) {
    static const float g[12][3] = { { 1, 1, 0 }, { -1, 1, 0 }, { 1, -1, 0 }, { -1, -1, 0 }, { 1, 0, 1 }, { -1, 0, 1 },
                                    { 1, 0, -1 }, { -1, 0, -1 }, { 0, 1, 1 }, { 0, -1, 1 }, { 0, 1, -1 }, { 0, -1, -1 } };
    float f[3], u[3], d[3];
    int32_t i[3];
    for (int k = 0; k < 3; k++) f[k] = floorf(p[k]), i[k] = (int32_t)f[k], d[k] = p[k] - f[k], u[k] = fade(d[k]);
    float r[8];
    for (int k = 0; k < 8; k++) {
        int ox = k & 1, oy = (k >> 1) & 1, oz = k >> 2;
        const float *gv = g[hash3(i[0] + ox, i[1] + oy, i[2] + oz) % 12u];
        r[k] = gv[0] * (d[0] - (float)ox) + gv[1] * (d[1] - (float)oy) + gv[2] * (d[2] - (float)oz);
    }
    float x0 = lerpf(lerpf(r[0], r[1], u[0]), lerpf(r[2], r[3], u[0]), u[1]);
    float x1 = lerpf(lerpf(r[4], r[5], u[0]), lerpf(r[6], r[7], u[0]), u[1]);
    return lerpf(x0, x1, u[2]) * 0.5f + 0.5f;
}

static void voronoi(float px, float py, float jitter, float out[3]) {
    float fx = floorf(px), fy = floorf(py);
    int32_t ix = (int32_t)fx, iy = (int32_t)fy;
    float x = px - fx, y = py - fy;
    float d1 = 8.0f, d2 = 8.0f, id = 0.0f;
    for (int oy = -1; oy <= 1; oy++)
        for (int ox = -1; ox <= 1; ox++) {
            int32_t cx = ix + ox, cy = iy + oy;
            float rx = rand2(cx, cy), ry = (float)(hash1(hash2(cx, cy)) >> 8) / 16777216.0f;
            float dx = (float)ox + rx * jitter - x, dy = (float)oy + ry * jitter - y;
            float d = sqrtf(dx * dx + dy * dy);
            if (d < d1) {
                d2 = d1;
                d1 = d;
                id = rand2(cx + 17, cy + 59);
            } else if (d < d2) {
                d2 = d;
            }
        }
    out[0] = d1;
    out[1] = id;
    out[2] = d2;
}

static float fbm(const float *p, int dims, int octaves, float lac, float gain) {
    float q[3] = { p[0], p[1], dims > 2 ? p[2] : 0.0f };
    float sum = 0.0f, amp = 0.5f, norm = 0.0f;
    for (int o = 0; o < 8 && o < octaves; o++) {
        sum += ((dims > 2 ? gradient_noise3(q) : gradient_noise(q[0], q[1])) - 0.5f) * amp;
        norm += amp;
        for (int k = 0; k < 3; k++) q[k] *= lac;
        amp *= gain;
    }
    return sum / fmaxf(norm, 1e-5f) * 0.5f + 0.5f;
}

static void rgb_to_hsv(const float *c, float *o) {
    float mx = fmaxf(c[0], fmaxf(c[1], c[2])), mn = fminf(c[0], fminf(c[1], c[2])), d = mx - mn;
    float h = 0.0f;
    if (d > 1e-10f) {
        if (mx == c[0]) h = fmodf((c[1] - c[2]) / d, 6.0f);
        else if (mx == c[1]) h = (c[2] - c[0]) / d + 2.0f;
        else h = (c[0] - c[1]) / d + 4.0f;
        h /= 6.0f;
        if (h < 0) h += 1.0f;
    }
    o[0] = h;
    o[1] = mx > 1e-10f ? d / mx : 0.0f;
    o[2] = mx;
}

static void hsv_to_rgb(const float *c, float *o) {
    static const float k[3] = { 1.0f, 2.0f / 3.0f, 1.0f / 3.0f };
    for (int i = 0; i < 3; i++) {
        float x = c[0] + k[i];
        float p = fabsf((x - floorf(x)) * 6.0f - 3.0f);
        o[i] = c[2] * lerpf(1.0f, sat(p - 1.0f), c[1]);
    }
}

static float blend1(float a, float b, int mode) {
    switch (mode) {
    case 1: return a * b;
    case 2: return 1.0f - (1.0f - a) * (1.0f - b);
    case 3: return a < 0.5f ? 2.0f * a * b : 1.0f - 2.0f * (1.0f - a) * (1.0f - b);
    case 4: return a + b;
    case 5: return a - b;
    case 6: return b < 0.5f ? 2.0f * a * b + a * a * (1.0f - 2.0f * b) : sqrtf(fmaxf(a, 0)) * (2.0f * b - 1.0f) + 2.0f * a * (1.0f - b);
    case 7: return fmaxf(a, b);
    case 8: return fminf(a, b);
    case 9: return fabsf(a - b);
    default: return b;
    }
}

/* ---- exact points of transcendental functions ----
 * Host libm results are not correctly rounded (and differ between
 * platforms), and GPU transcendentals are approximations, so these ops are
 * only folded where every implementation must agree: the result is exactly
 * representable and mathematically exact (exp(0) = 1, exp2 of an integer,
 * log2 of a power of two, sin(0) = 0, pow with an exact small integer
 * power, ...). Everything else is left to slangc and the GPU. No libm call
 * decides a folded value. */

static bool is_int(float x) { return x == floorf(x) && fabsf(x) < 16777216.0f; }

/* 2^e for an integer e in the normal range, built from bits (no libm). */
static bool pow2f(int e, float *out) {
    if (e < -126 || e > 127) return false;
    uint32_t bits = (uint32_t)(e + 127) << 23;
    memcpy(out, &bits, sizeof *out);
    return true;
}

/* k when x == 2^k exactly (normal numbers). */
static bool log2_exact(float x, float *out) {
    uint32_t bits;
    memcpy(&bits, &x, sizeof bits);
    if (x <= 0.0f || (bits & 0x7fffffu) || (bits >> 23) == 0 || (bits >> 23) >= 255) return false;
    *out = (float)((int)(bits >> 23) - 127);
    return true;
}

static bool special1(uint32_t op, float x, float *o) {
    switch (op) {
    case SG_OP_EXP: if (x == 0.0f) return *o = 1.0f, true; return false;
    case SG_OP_EXP2: return is_int(x) && pow2f((int)x, o);
    case SG_OP_LOG: if (x == 1.0f) return *o = 0.0f, true; return false;
    case SG_OP_LOG2: return log2_exact(x, o);
    case SG_OP_SIN:
    case SG_OP_TAN:
    case SG_OP_ASIN:
    case SG_OP_ATAN: if (x == 0.0f) return *o = x, true; return false; /* keeps the sign of zero */
    case SG_OP_COS: if (x == 0.0f) return *o = 1.0f, true; return false;
    case SG_OP_ACOS: if (x == 1.0f) return *o = 0.0f, true; return false;
    case SG_OP_RSQRT: {
        /* 1/sqrt(4^k) = 2^-k */
        float k;
        if (!log2_exact(x, &k) || ((int)k & 1)) return false;
        return pow2f(-(int)k / 2, o);
    }
    case SG_OP_ROUND: {
        /* halfway cases round differently on some GPUs (SPIR-V Round) */
        float f = floorf(x), r = x - f;
        if (r == 0.5f) return false;
        *o = r < 0.5f ? f : f + 1.0f;
        return true;
    }
    default: return false;
    }
}

/* pow(a, b) for a > 0 and an integer 0 <= b <= 16: b = 0 or 1, or a base
 * that is a power of two (GPUs evaluate pow as exp2(b * log2(a)), which is
 * exact at exactly these points). */
static bool special_pow(float a, float b, float *o) {
    if (!(a > 0.0f) || !is_int(b) || b < 0.0f || b > 16.0f) return false;
    if (b == 0.0f) return *o = 1.0f, true;
    if (b == 1.0f) return *o = a, true;
    float k;
    if (!log2_exact(a, &k)) return false;
    return pow2f((int)k * (int)b, o);
}

bool sg_eval_exact_special(uint32_t op, const SgEvalIn *in, float out[SG_MAX_OUT][4]) {
    uint32_t d = in->dim ? in->dim : 1;
    memset(out, 0, sizeof(float) * SG_MAX_OUT * 4);
    for (uint32_t i = 0; i < d; i++) {
        bool ok = op == SG_OP_POW ? special_pow(in->v[0][i], in->v[1][i], &out[0][i]) : special1(op, in->v[0][i], &out[0][i]);
        if (!ok) return false;
    }
    return true;
}

/* ---- ops ---- */

bool sg_eval_op(uint32_t op, const SgEvalIn *in, float out[SG_MAX_OUT][4]) {
    const float(*v)[4] = in->v;
    uint32_t d = in->dim ? in->dim : 1;
    memset(out, 0, sizeof(float) * SG_MAX_OUT * 4);
    float *o = out[0];
    switch (op) {
    case SG_OP_ADD: LANES(d) o[i] = v[0][i] + v[1][i]; break;
    case SG_OP_SUB: LANES(d) o[i] = v[0][i] - v[1][i]; break;
    case SG_OP_MUL: LANES(d) o[i] = v[0][i] * v[1][i]; break;
    case SG_OP_DIV: LANES(d) o[i] = v[0][i] / v[1][i]; break;
    case SG_OP_NEG: LANES(d) o[i] = -v[0][i]; break;
    case SG_OP_ABS: LANES(d) o[i] = fabsf(v[0][i]); break;
    case SG_OP_SIGN: LANES(d) o[i] = v[0][i] > 0 ? 1.0f : v[0][i] < 0 ? -1.0f : 0.0f; break;
    case SG_OP_FLOOR: LANES(d) o[i] = floorf(v[0][i]); break;
    case SG_OP_CEIL: LANES(d) o[i] = ceilf(v[0][i]); break;
    case SG_OP_FRAC: LANES(d) o[i] = v[0][i] - floorf(v[0][i]); break;
    case SG_OP_MIN: LANES(d) o[i] = fminf(v[0][i], v[1][i]); break;
    case SG_OP_MAX: LANES(d) o[i] = fmaxf(v[0][i], v[1][i]); break;
    case SG_OP_CLAMP: LANES(d) o[i] = fminf(fmaxf(v[0][i], v[1][i]), v[2][i]); break;
    case SG_OP_SATURATE: LANES(d) o[i] = sat(v[0][i]); break;
    case SG_OP_LERP: LANES(d) o[i] = lerpf(v[0][i], v[1][i], v[2][i]); break;
    case SG_OP_INVLERP: LANES(d) o[i] = (v[2][i] - v[0][i]) / (v[1][i] - v[0][i]); break;
    case SG_OP_STEP: LANES(d) o[i] = v[1][i] >= v[0][i] ? 1.0f : 0.0f; break;
    case SG_OP_SMOOTHSTEP:
        LANES(d) {
            float t = sat((v[2][i] - v[0][i]) / (v[1][i] - v[0][i]));
            o[i] = t * t * (3.0f - 2.0f * t);
        }
        break;
    case SG_OP_SQRT: LANES(d) o[i] = sqrtf(v[0][i]); break;
    case SG_OP_ONE_MINUS: LANES(d) o[i] = 1.0f - v[0][i]; break;
    case SG_OP_RECIP: LANES(d) o[i] = 1.0f / v[0][i]; break;
    case SG_OP_REMAP:
        LANES(d) o[i] = v[3][i] + (v[0][i] - v[1][i]) * (v[4][i] - v[3][i]) / (v[2][i] - v[1][i]);
        break;
    case SG_OP_DOT: {
        float s = 0;
        LANES(d) s += v[0][i] * v[1][i];
        o[0] = s;
        break;
    }
    case SG_OP_LENGTH: {
        float s = 0;
        LANES(d) s += v[0][i] * v[0][i];
        o[0] = sqrtf(s);
        break;
    }
    case SG_OP_DISTANCE: {
        float s = 0;
        LANES(d) s += (v[0][i] - v[1][i]) * (v[0][i] - v[1][i]);
        o[0] = sqrtf(s);
        break;
    }
    case SG_OP_NORMALIZE: {
        float s = 0;
        LANES(d) s += v[0][i] * v[0][i];
        s = sqrtf(s);
        LANES(d) o[i] = v[0][i] / s;
        break;
    }
    case SG_OP_CROSS:
        o[0] = v[0][1] * v[1][2] - v[0][2] * v[1][1];
        o[1] = v[0][2] * v[1][0] - v[0][0] * v[1][2];
        o[2] = v[0][0] * v[1][1] - v[0][1] * v[1][0];
        break;
    case SG_OP_SPLIT:
        for (int k = 0; k < 4; k++) out[k][0] = v[0][k];
        memcpy(out[4], v[0], sizeof(float) * 2);
        memcpy(out[5], v[0], sizeof(float) * 3);
        break;
    case SG_OP_COMBINE:
        for (int k = 0; k < 4; k++) out[0][k] = v[k][0];
        for (int k = 0; k < 3; k++) out[1][k] = v[k][0];
        for (int k = 0; k < 2; k++) out[2][k] = v[k][0];
        break;
    case SG_OP_POSTERIZE: LANES(d) o[i] = floorf(v[0][i] * v[1][0]) / v[1][0]; break;
    case SG_OP_LUMINANCE: o[0] = v[0][0] * 0.2126f + v[0][1] * 0.7152f + v[0][2] * 0.0722f; break;
    case SG_OP_BRANCH: LANES(d) o[i] = v[0][0] != 0.0f ? v[1][i] : v[2][i]; break;
    case SG_OP_COMPARE: {
        float a = v[0][0], b = v[1][0];
        bool r = false;
        switch (in->mode) {
        case 0: r = a < b; break;
        case 1: r = a <= b; break;
        case 2: r = a > b; break;
        case 3: r = a >= b; break;
        case 4: r = a == b; break;
        default: r = a != b; break;
        }
        o[0] = r ? 1.0f : 0.0f;
        break;
    }
    case SG_OP_AND: o[0] = (v[0][0] != 0 && v[1][0] != 0) ? 1.0f : 0.0f; break;
    case SG_OP_OR: o[0] = (v[0][0] != 0 || v[1][0] != 0) ? 1.0f : 0.0f; break;
    case SG_OP_NOT: o[0] = v[0][0] != 0 ? 0.0f : 1.0f; break;
    case SG_OP_CONTRAST:
        for (int k = 0; k < 3; k++) o[k] = (v[0][k] - 0.5f) * v[1][0] + 0.5f;
        o[3] = v[0][3];
        break;
    /* previews only */
    case SG_OP_ROUND: LANES(d) o[i] = roundf(v[0][i]); break;
    case SG_OP_FMOD: LANES(d) o[i] = fmodf(v[0][i], v[1][i]); break;
    case SG_OP_RSQRT: LANES(d) o[i] = 1.0f / sqrtf(v[0][i]); break;
    case SG_OP_POW: LANES(d) o[i] = powf(v[0][i], v[1][i]); break;
    case SG_OP_EXP: LANES(d) o[i] = expf(v[0][i]); break;
    case SG_OP_EXP2: LANES(d) o[i] = exp2f(v[0][i]); break;
    case SG_OP_LOG: LANES(d) o[i] = logf(v[0][i]); break;
    case SG_OP_LOG2: LANES(d) o[i] = log2f(v[0][i]); break;
    case SG_OP_SIN: LANES(d) o[i] = sinf(v[0][i]); break;
    case SG_OP_COS: LANES(d) o[i] = cosf(v[0][i]); break;
    case SG_OP_TAN: LANES(d) o[i] = tanf(v[0][i]); break;
    case SG_OP_ASIN: LANES(d) o[i] = asinf(v[0][i]); break;
    case SG_OP_ACOS: LANES(d) o[i] = acosf(v[0][i]); break;
    case SG_OP_ATAN: LANES(d) o[i] = atanf(v[0][i]); break;
    case SG_OP_ATAN2: LANES(d) o[i] = atan2f(v[0][i], v[1][i]); break;
    case SG_OP_REFLECT: {
        float dn = v[0][0] * v[1][0] + v[0][1] * v[1][1] + v[0][2] * v[1][2];
        for (int k = 0; k < 3; k++) o[k] = v[0][k] - 2.0f * dn * v[1][k];
        break;
    }
    case SG_OP_VALUE_NOISE: o[0] = value_noise(v[0][0] * v[1][0], v[0][1] * v[1][0]); break;
    case SG_OP_VALUE_NOISE3: {
        float p[3] = { v[0][0] * v[1][0], v[0][1] * v[1][0], v[0][2] * v[1][0] };
        o[0] = value_noise3(p);
        break;
    }
    case SG_OP_GRADIENT_NOISE: o[0] = gradient_noise(v[0][0] * v[1][0], v[0][1] * v[1][0]); break;
    case SG_OP_GRADIENT_NOISE3: {
        float p[3] = { v[0][0] * v[1][0], v[0][1] * v[1][0], v[0][2] * v[1][0] };
        o[0] = gradient_noise3(p);
        break;
    }
    case SG_OP_VORONOI: {
        float r[3];
        voronoi(v[0][0] * v[1][0], v[0][1] * v[1][0], v[2][0], r);
        out[0][0] = r[0];
        out[1][0] = r[1];
        out[2][0] = r[2] - r[0];
        break;
    }
    case SG_OP_FBM:
    case SG_OP_FBM3: {
        float p[3] = { v[0][0] * v[1][0], v[0][1] * v[1][0], v[0][2] * v[1][0] };
        o[0] = fbm(p, op == SG_OP_FBM3 ? 3 : 2, (int)in->p[0], v[2][0], v[3][0]);
        break;
    }
    case SG_OP_CHECKER: {
        int32_t cx = (int32_t)floorf(v[0][0] * v[1][0]), cy = (int32_t)floorf(v[0][1] * v[1][1]);
        float t = (float)((cx + cy) & 1);
        for (int k = 0; k < 4; k++) o[k] = lerpf(v[2][k], v[3][k], t);
        break;
    }
    case SG_OP_RAMP: {
        float t = v[0][0];
        const float *pos = in->p;
        const float *c0 = v[1], *c1 = v[2], *c2 = v[3], *c3 = v[4];
        for (int k = 0; k < 4; k++) {
            if (t <= pos[0]) o[k] = c0[k];
            else if (t <= pos[1]) o[k] = lerpf(c0[k], c1[k], sat((t - pos[0]) / fmaxf(pos[1] - pos[0], 1e-5f)));
            else if (t <= pos[2]) o[k] = lerpf(c1[k], c2[k], sat((t - pos[1]) / fmaxf(pos[2] - pos[1], 1e-5f)));
            else if (t <= pos[3]) o[k] = lerpf(c2[k], c3[k], sat((t - pos[2]) / fmaxf(pos[3] - pos[2], 1e-5f)));
            else o[k] = c3[k];
        }
        break;
    }
    case SG_OP_HUE_SAT: {
        float h[3];
        rgb_to_hsv(v[0], h);
        h[0] = h[0] + v[1][0];
        h[0] -= floorf(h[0]);
        h[1] = sat(h[1] * v[2][0]);
        h[2] *= v[3][0];
        hsv_to_rgb(h, o);
        o[3] = v[0][3];
        break;
    }
    case SG_OP_BLEND:
        for (int k = 0; k < 4; k++) o[k] = lerpf(v[0][k], blend1(v[0][k], v[1][k], (int)in->mode), v[2][0]);
        break;
    case SG_OP_FRESNEL:
    case SG_OP_RIM: {
        float ln = sqrtf(v[0][0] * v[0][0] + v[0][1] * v[0][1] + v[0][2] * v[0][2]);
        float lv = sqrtf(v[1][0] * v[1][0] + v[1][1] * v[1][1] + v[1][2] * v[1][2]);
        float dn = (v[0][0] * v[1][0] + v[0][1] * v[1][1] + v[0][2] * v[1][2]) / fmaxf(ln * lv, 1e-6f);
        float f = 1.0f - sat(dn);
        if (op == SG_OP_FRESNEL) {
            o[0] = powf(f, fmaxf(v[2][0], 1e-3f));
        } else {
            float e0 = 1.0f - v[2][0] - v[3][0], e1 = 1.0f - v[2][0] + v[3][0];
            float t = sat((f - e0) / (e1 - e0));
            o[0] = t * t * (3.0f - 2.0f * t);
        }
        break;
    }
    case SG_OP_RGB_HSV: rgb_to_hsv(v[0], o); break;
    case SG_OP_HSV_RGB: hsv_to_rgb(v[0], o); break;
    default: return false;
    }
    return true;
}
