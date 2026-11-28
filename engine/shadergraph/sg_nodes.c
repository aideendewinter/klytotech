/* The shader graph type: pin types and colours, the node library (a table:
 * pins with defaults, expression templates, eval ops), node props types
 * built from the table at registration, conversions and registration. */
#include "sg_internal.h"

#include "kly/thread.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- types ---- */

static const struct {
    const char *pin, *slang;
    uint32_t dim, color;
} g_types[SG_T_COUNT] = {
    [SG_T_NONE] = { "", "void", 0, 0x808080ffu },
    [SG_T_FLOAT] = { KLY_SG_FLOAT, "float", 1, 0x9fd4ffffu },
    [SG_T_VEC2] = { KLY_SG_VEC2, "float2", 2, 0x8ee69bffu },
    [SG_T_VEC3] = { KLY_SG_VEC3, "float3", 3, 0xf6e266ffu },
    [SG_T_VEC4] = { KLY_SG_VEC4, "float4", 4, 0xf0a0e4ffu },
    [SG_T_COLOR] = { KLY_SG_COLOR, "float4", 4, 0xff9f5affu },
    [SG_T_BOOL] = { KLY_SG_BOOL, "bool", 1, 0xe05a5affu },
    [SG_T_MAT3] = { KLY_SG_MAT3, "float3x3", 0, 0xa0a0ffffu },
    [SG_T_MAT4] = { KLY_SG_MAT4, "float4x4", 0, 0x8080e0ffu },
    [SG_T_TEX] = { KLY_SG_TEXTURE, "uint", 0, 0xd070ffffu },
    [SG_T_SAMPLER] = { KLY_SG_SAMPLER, "uint", 0, 0x70d0a0ffu },
    [SG_T_DYN] = { KLY_SG_VECTOR, "float4", 0, 0xc8c8c8ffu },
};

const char *sg_type_pin_name(uint32_t t) { return t < SG_T_COUNT ? g_types[t].pin : ""; }
const char *sg_type_slang(uint32_t t) { return t < SG_T_COUNT ? g_types[t].slang : "void"; }
uint32_t sg_type_dim(uint32_t t) { return t < SG_T_COUNT ? g_types[t].dim : 0; }
bool sg_type_numeric(uint32_t t) { return t >= SG_T_FLOAT && t <= SG_T_COLOR; }

uint32_t sg_type_from_pin(const char *name) {
    if (!name) return SG_T_NONE;
    for (uint32_t t = 1; t < SG_T_COUNT; t++)
        if (strcmp(g_types[t].pin, name) == 0) return t;
    return SG_T_NONE;
}

/* ---- the node table ---- */

enum { F = SG_T_FLOAT, V2 = SG_T_VEC2, V3 = SG_T_VEC3, V4 = SG_T_VEC4, C = SG_T_COLOR, B = SG_T_BOOL, M3 = SG_T_MAT3,
       M4 = SG_T_MAT4, TX = SG_T_TEX, SM = SG_T_SAMPLER, DY = SG_T_DYN };

#define IN(n, t, ...) { n, t, SG_D_VALUE, { __VA_ARGS__ }, NULL }
#define INS(n, t, d) { n, t, d, { 0 }, NULL }
#define OUT(n, t, tm) { n, t, 0, { 0 }, tm }
#define PENUM(n, e, dv) { n, SG_P_ENUM, e, { dv }, NULL, 0, 0 }
#define PFLOAT(n, dv, lo, hi) { n, SG_P_FLOAT, NULL, { dv }, NULL, lo, hi }
#define PINT(n, dv, lo, hi) { n, SG_P_INT, NULL, { dv }, NULL, lo, hi }
#define PBOOL(n, dv) { n, SG_P_BOOL, NULL, { dv }, NULL, 0, 0 }
#define PSTR(n, dv) { n, SG_P_STRING, NULL, { 0 }, dv, 0, 0 }
#define PVEC(n, k, ...) { n, k, NULL, { __VA_ARGS__ }, NULL, 0, 0 }
#define PASSET(n) { n, SG_P_ASSET, NULL, { 0 }, NULL, 0, 0 }

/* Unary / binary dynamic-vector math. */
#define UN(nm, ti, tm, opc, ...) \
    { .name = "math." nm, .title = ti, .category = "Math", .op = opc, .in = { IN("in", DY, __VA_ARGS__) }, .out = { OUT("out", DY, tm) } }
#define BIN(nm, ti, tm, opc, da, db) \
    { .name = "math." nm, .title = ti, .category = "Math", .op = opc, \
      .in = { IN("a", DY, da, da, da, da), IN("b", DY, db, db, db, db) }, .out = { OUT("out", DY, tm) } }

static SgNodeDef g_nodes[] = {
    /* ---- inputs ---- */
    { .name = "input.uv", .title = "UV", .category = "Input", .out = { OUT("uv", V2, "$c.uv|$c.uv1") },
      .props = { PINT("set", 0, 0, 1) } },
    { .name = "input.position", .title = "Position", .category = "Input",
      .out = { OUT("position", V3, "$c.pos_os|$c.pos_ws|$c.pos_cs|sg_view_point($c.pos_cs, $m.view)") },
      .props = { PENUM("space", "KlySgSpace", 1) } },
    { .name = "input.normal", .title = "Normal", .category = "Input",
      .out = { OUT("normal", V3, "$c.normal_os|$c.normal_ws|$c.normal_ws|sg_view_dir($c.normal_ws, $m.view)") },
      .props = { PENUM("space", "KlySgSpace", 1) } },
    { .name = "input.tangent", .title = "Tangent", .category = "Input",
      .out = { OUT("tangent", V3, "$c.tangent_ws|$c.tangent_ws|$c.tangent_ws|sg_view_dir($c.tangent_ws, $m.view)"),
               OUT("bitangent", V3,
                   "$c.bitangent_ws|$c.bitangent_ws|$c.bitangent_ws|sg_view_dir($c.bitangent_ws, $m.view)") },
      .props = { PENUM("space", "KlySgSpace", 1) } },
    { .name = "input.view_dir", .title = "View Direction", .category = "Input",
      .out = { OUT("dir", V3, "$c.view_dir|$c.view_dir|$c.view_dir|sg_view_dir($c.view_dir, $m.view)") },
      .props = { PENUM("space", "KlySgSpace", 1) } },
    { .name = "input.vertex_color", .title = "Vertex Color", .category = "Input",
      .out = { OUT("color", C, "$c.color") } },
    { .name = "input.time", .title = "Time", .category = "Input",
      .out = { OUT("time", F, "$m.time"), OUT("sin", F, "sin($m.time)"), OUT("cos", F, "cos($m.time)"),
               OUT("frame", F, "float($m.frame)") } },
    { .name = "input.screen", .title = "Screen Position", .category = "Input", .stage = SG_STAGE_FRAGMENT,
      .out = { OUT("uv", V2, "$c.screen"), OUT("pixel", V2, "$c.frag.xy"), OUT("depth", F, "$c.frag.z") } },
    { .name = "input.camera", .title = "Camera", .category = "Input",
      .out = { OUT("position", V3, "$c.camera_ws"), OUT("forward", V3, "sg_camera_forward($m.view)") } },
    { .name = "input.front_face", .title = "Is Front Face", .category = "Input", .stage = SG_STAGE_FRAGMENT,
      .out = { OUT("front", B, "$c.front") } },

    /* ---- constants ---- */
    { .name = "const.float", .title = "Float", .category = "Constant", .kind = SG_K_CONST, .out = { OUT("out", F, NULL) },
      .props = { PFLOAT("value", 0, 0, 0) } },
    { .name = "const.vec2", .title = "Vector 2", .category = "Constant", .kind = SG_K_CONST, .out = { OUT("out", V2, NULL) },
      .props = { PVEC("value", SG_P_VEC2, 0, 0) } },
    { .name = "const.vec3", .title = "Vector 3", .category = "Constant", .kind = SG_K_CONST, .out = { OUT("out", V3, NULL) },
      .props = { PVEC("value", SG_P_VEC3, 0, 0, 0) } },
    { .name = "const.vec4", .title = "Vector 4", .category = "Constant", .kind = SG_K_CONST, .out = { OUT("out", V4, NULL) },
      .props = { PVEC("value", SG_P_VEC4, 0, 0, 0, 0) } },
    { .name = "const.color", .title = "Color", .category = "Constant", .kind = SG_K_CONST, .out = { OUT("out", C, NULL) },
      .props = { PVEC("value", SG_P_COLOR, 1, 1, 1, 1) } },
    { .name = "const.bool", .title = "Boolean", .category = "Constant", .kind = SG_K_CONST, .out = { OUT("out", B, NULL) },
      .props = { PBOOL("value", 0) } },
    { .name = "const.pi", .title = "Pi", .category = "Constant", .kind = SG_K_CONST, .out = { OUT("out", F, NULL) } },

    /* ---- parameters (exposed material properties) ---- */
    { .name = "param.float", .title = "Float Parameter", .category = "Parameter", .kind = SG_K_PARAM,
      .out = { OUT("out", F, NULL) },
      .props = { PSTR("name", "value"), PSTR("group", ""), PFLOAT("value", 0, 0, 0), PFLOAT("min", 0, 0, 0),
                 PFLOAT("max", 1, 0, 0) } },
    { .name = "param.vector", .title = "Vector Parameter", .category = "Parameter", .kind = SG_K_PARAM,
      .out = { OUT("out", V4, NULL) },
      .props = { PSTR("name", "vector"), PSTR("group", ""), PVEC("value", SG_P_VEC4, 0, 0, 0, 0) } },
    { .name = "param.color", .title = "Color Parameter", .category = "Parameter", .kind = SG_K_PARAM,
      .out = { OUT("out", C, NULL) },
      .props = { PSTR("name", "color"), PSTR("group", ""), PVEC("value", SG_P_COLOR, 1, 1, 1, 1) } },
    { .name = "param.bool", .title = "Boolean Parameter", .category = "Parameter", .kind = SG_K_PARAM,
      .out = { OUT("out", B, NULL) },
      .props = { PSTR("name", "toggle"), PSTR("group", ""), PBOOL("value", 0) } },
    { .name = "param.texture", .title = "Texture Parameter", .category = "Parameter", .kind = SG_K_PARAM,
      .out = { OUT("out", TX, NULL) },
      .props = { PSTR("name", "texture"), PSTR("group", ""), PASSET("texture"), PENUM("fallback", "KlySgTexDefault", 0),
                 PBOOL("linear", 0) } },

    /* ---- math ---- */
    BIN("add", "Add", "($a + $b)", SG_OP_ADD, 0, 0),
    BIN("subtract", "Subtract", "($a - $b)", SG_OP_SUB, 0, 0),
    BIN("multiply", "Multiply", "($a * $b)", SG_OP_MUL, 1, 1),
    BIN("divide", "Divide", "($a / $b)", SG_OP_DIV, 1, 1),
    BIN("min", "Minimum", "min($a, $b)", SG_OP_MIN, 0, 0),
    BIN("max", "Maximum", "max($a, $b)", SG_OP_MAX, 0, 0),
    BIN("pow", "Power", "pow($a, $b)", SG_OP_POW, 1, 2),
    BIN("fmod", "Modulo", "fmod($a, $b)", SG_OP_FMOD, 0, 1),
    BIN("step", "Step", "step($a, $b)", SG_OP_STEP, 0.5f, 0),
    BIN("atan2", "Arctangent 2", "atan2($a, $b)", SG_OP_ATAN2, 0, 1),
    UN("negate", "Negate", "(-$in)", SG_OP_NEG, 0),
    UN("abs", "Absolute", "abs($in)", SG_OP_ABS, 0),
    UN("sign", "Sign", "sign($in)", SG_OP_SIGN, 0),
    UN("floor", "Floor", "floor($in)", SG_OP_FLOOR, 0),
    UN("ceil", "Ceiling", "ceil($in)", SG_OP_CEIL, 0),
    UN("round", "Round", "round($in)", SG_OP_ROUND, 0),
    UN("frac", "Fraction", "frac($in)", SG_OP_FRAC, 0),
    UN("saturate", "Saturate", "saturate($in)", SG_OP_SATURATE, 0),
    UN("one_minus", "One Minus", "(1.0 - $in)", SG_OP_ONE_MINUS, 0),
    UN("reciprocal", "Reciprocal", "(1.0 / $in)", SG_OP_RECIP, 1),
    UN("sqrt", "Square Root", "sqrt($in)", SG_OP_SQRT, 1),
    UN("rsqrt", "Reciprocal Square Root", "rsqrt($in)", SG_OP_RSQRT, 1),
    UN("exp", "Exponential", "exp($in)", SG_OP_EXP, 0),
    UN("exp2", "Exponential 2", "exp2($in)", SG_OP_EXP2, 0),
    UN("log", "Logarithm", "log($in)", SG_OP_LOG, 1),
    UN("log2", "Logarithm 2", "log2($in)", SG_OP_LOG2, 1),
    UN("sin", "Sine", "sin($in)", SG_OP_SIN, 0),
    UN("cos", "Cosine", "cos($in)", SG_OP_COS, 0),
    UN("tan", "Tangent", "tan($in)", SG_OP_TAN, 0),
    UN("asin", "Arcsine", "asin($in)", SG_OP_ASIN, 0),
    UN("acos", "Arccosine", "acos($in)", SG_OP_ACOS, 0),
    UN("atan", "Arctangent", "atan($in)", SG_OP_ATAN, 0),
    { .name = "math.lerp", .title = "Lerp", .category = "Math", .op = SG_OP_LERP,
      .in = { IN("a", DY, 0, 0, 0, 0), IN("b", DY, 1, 1, 1, 1), IN("t", DY, 0.5f, 0.5f, 0.5f, 0.5f) },
      .out = { OUT("out", DY, "lerp($a, $b, $t)") } },
    { .name = "math.inverse_lerp", .title = "Inverse Lerp", .category = "Math", .op = SG_OP_INVLERP,
      .in = { IN("a", DY, 0, 0, 0, 0), IN("b", DY, 1, 1, 1, 1), IN("x", DY, 0.5f, 0.5f, 0.5f, 0.5f) },
      .out = { OUT("out", DY, "(($x - $a) / ($b - $a))") } },
    { .name = "math.clamp", .title = "Clamp", .category = "Math", .op = SG_OP_CLAMP,
      .in = { IN("in", DY, 0, 0, 0, 0), IN("min", DY, 0, 0, 0, 0), IN("max", DY, 1, 1, 1, 1) },
      .out = { OUT("out", DY, "clamp($in, $min, $max)") } },
    { .name = "math.smoothstep", .title = "Smoothstep", .category = "Math", .op = SG_OP_SMOOTHSTEP,
      .in = { IN("edge0", DY, 0, 0, 0, 0), IN("edge1", DY, 1, 1, 1, 1), IN("in", DY, 0.5f, 0.5f, 0.5f, 0.5f) },
      .out = { OUT("out", DY, "smoothstep($edge0, $edge1, $in)") } },
    { .name = "math.remap", .title = "Remap", .category = "Math", .op = SG_OP_REMAP,
      .in = { IN("in", DY, 0.5f, 0.5f, 0.5f, 0.5f), IN("in_min", DY, 0, 0, 0, 0), IN("in_max", DY, 1, 1, 1, 1),
              IN("out_min", DY, 0, 0, 0, 0), IN("out_max", DY, 1, 1, 1, 1) },
      .out = { OUT("out", DY, "($out_min + ($in - $in_min) * ($out_max - $out_min) / ($in_max - $in_min))") } },
    { .name = "math.dot", .title = "Dot Product", .category = "Math", .op = SG_OP_DOT,
      .in = { IN("a", DY, 0, 0, 1, 0), IN("b", DY, 0, 0, 1, 0) }, .out = { OUT("out", F, "dot($a, $b)") } },
    { .name = "math.cross", .title = "Cross Product", .category = "Math", .op = SG_OP_CROSS,
      .in = { IN("a", V3, 1, 0, 0), IN("b", V3, 0, 1, 0) }, .out = { OUT("out", V3, "cross($a, $b)") } },
    { .name = "math.normalize", .title = "Normalize", .category = "Math", .op = SG_OP_NORMALIZE,
      .in = { IN("in", DY, 0, 0, 1, 0) }, .out = { OUT("out", DY, "normalize($in)") } },
    { .name = "math.length", .title = "Length", .category = "Math", .op = SG_OP_LENGTH,
      .in = { IN("in", DY, 0, 0, 0, 0) }, .out = { OUT("out", F, "length($in)") } },
    { .name = "math.distance", .title = "Distance", .category = "Math", .op = SG_OP_DISTANCE,
      .in = { IN("a", DY, 0, 0, 0, 0), IN("b", DY, 0, 0, 0, 0) }, .out = { OUT("out", F, "distance($a, $b)") } },
    { .name = "math.reflect", .title = "Reflect", .category = "Math", .op = SG_OP_REFLECT,
      .in = { IN("in", V3, 0, -1, 0), IN("normal", V3, 0, 1, 0) }, .out = { OUT("out", V3, "reflect($in, $normal)") } },
    { .name = "math.refract", .title = "Refract", .category = "Math",
      .in = { IN("in", V3, 0, -1, 0), IN("normal", V3, 0, 1, 0), IN("eta", F, 0.75f) },
      .out = { OUT("out", V3, "refract($in, $normal, $eta)") } },
    { .name = "math.swizzle", .title = "Swizzle", .category = "Math", .kind = SG_K_SWIZZLE,
      .in = { IN("in", V4, 0, 0, 0, 0) }, .out = { OUT("out", DY, NULL) }, .props = { PSTR("mask", "xyz") } },
    { .name = "math.split", .title = "Split", .category = "Math", .op = SG_OP_SPLIT, .in = { IN("in", V4, 0, 0, 0, 0) },
      .out = { OUT("x", F, "$in.x"), OUT("y", F, "$in.y"), OUT("z", F, "$in.z"), OUT("w", F, "$in.w"),
               OUT("xy", V2, "$in.xy"), OUT("xyz", V3, "$in.xyz") } },
    { .name = "math.combine", .title = "Combine", .category = "Math", .op = SG_OP_COMBINE,
      .in = { IN("x", F, 0), IN("y", F, 0), IN("z", F, 0), IN("w", F, 1) },
      .out = { OUT("xyzw", V4, "float4($x, $y, $z, $w)"), OUT("xyz", V3, "float3($x, $y, $z)"), OUT("xy", V2, "float2($x, $y)") } },
    { .name = "math.ddx", .title = "DDX", .category = "Math", .stage = SG_STAGE_FRAGMENT, .in = { IN("in", DY, 0, 0, 0, 0) },
      .out = { OUT("out", DY, "ddx($in)") } },
    { .name = "math.ddy", .title = "DDY", .category = "Math", .stage = SG_STAGE_FRAGMENT, .in = { IN("in", DY, 0, 0, 0, 0) },
      .out = { OUT("out", DY, "ddy($in)") } },
    { .name = "math.fwidth", .title = "Fwidth", .category = "Math", .stage = SG_STAGE_FRAGMENT,
      .in = { IN("in", DY, 0, 0, 0, 0) }, .out = { OUT("out", DY, "fwidth($in)") } },
    /* matrices */
    { .name = "matrix.multiply_vec4", .title = "Matrix x Vector 4", .category = "Matrix",
      .in = { INS("m", M4, SG_D_NONE), IN("v", V4, 0, 0, 0, 1) }, .out = { OUT("out", V4, "mul($m, $v)") } },
    { .name = "matrix.multiply_vec3", .title = "Matrix x Vector 3", .category = "Matrix",
      .in = { INS("m", M3, SG_D_NONE), IN("v", V3, 0, 0, 0) }, .out = { OUT("out", V3, "mul($m, $v)") } },
    { .name = "matrix.multiply", .title = "Matrix Multiply", .category = "Matrix",
      .in = { INS("a", M4, SG_D_NONE), INS("b", M4, SG_D_NONE) }, .out = { OUT("out", M4, "mul($a, $b)") } },
    { .name = "matrix.transpose", .title = "Transpose", .category = "Matrix", .in = { INS("m", M4, SG_D_NONE) },
      .out = { OUT("out", M4, "transpose($m)") } },
    { .name = "matrix.transpose3", .title = "Transpose 3x3", .category = "Matrix", .in = { INS("m", M3, SG_D_NONE) },
      .out = { OUT("out", M3, "transpose($m)") } },
    { .name = "matrix.build4", .title = "Matrix 4x4 (rows)", .category = "Matrix",
      .in = { IN("r0", V4, 1, 0, 0, 0), IN("r1", V4, 0, 1, 0, 0), IN("r2", V4, 0, 0, 1, 0), IN("r3", V4, 0, 0, 0, 1) },
      .out = { OUT("out", M4, "float4x4($r0, $r1, $r2, $r3)") } },
    { .name = "matrix.build3", .title = "Matrix 3x3 (rows)", .category = "Matrix",
      .in = { IN("r0", V3, 1, 0, 0), IN("r1", V3, 0, 1, 0), IN("r2", V3, 0, 0, 1) },
      .out = { OUT("out", M3, "float3x3($r0, $r1, $r2)") } },
    { .name = "matrix.rotation", .title = "Rotation (axis, angle)", .category = "Matrix",
      .in = { IN("axis", V3, 0, 1, 0), IN("angle", F, 0) }, .out = { OUT("out", M3, "sg_rotation($axis, $angle)") } },
    { .name = "matrix.world_to_view", .title = "World to View", .category = "Matrix",
      .in = { INS("in", V3, SG_D_POS_WS) }, .props = { PBOOL("point", 1) },
      .out = { OUT("out", V3, "sg_view_dir($in, $m.view)|sg_view_point($in - $c.camera_ws, $m.view)") } },
    { .name = "matrix.view_to_world", .title = "View to World", .category = "Matrix",
      .in = { IN("in", V3, 0, 0, -1) }, .props = { PBOOL("point", 0) },
      .out = { OUT("out", V3, "sg_world_dir($in, $m.view)|(sg_world_point($in, $m.view) + $c.camera_ws)") } },

    /* ---- textures ---- */
    { .name = "texture.sample", .title = "Sample Texture 2D", .category = "Texture", .kind = SG_K_SAMPLE,
      .in = { INS("texture", TX, SG_D_NONE), INS("uv", V2, SG_D_UV), INS("sampler", SM, SG_D_NONE) },
      .out = { OUT("rgba", C, "$0"), OUT("rgb", V3, "$0.rgb"), OUT("r", F, "$0.r"), OUT("g", F, "$0.g"),
               OUT("b", F, "$0.b"), OUT("a", F, "$0.a") } },
    { .name = "texture.sample_lod", .title = "Sample Texture 2D LOD", .category = "Texture", .kind = SG_K_SAMPLE,
      .in = { INS("texture", TX, SG_D_NONE), INS("uv", V2, SG_D_UV), INS("sampler", SM, SG_D_NONE), IN("lod", F, 0) },
      .out = { OUT("rgba", C, "$0"), OUT("rgb", V3, "$0.rgb"), OUT("r", F, "$0.r"), OUT("g", F, "$0.g"),
               OUT("b", F, "$0.b"), OUT("a", F, "$0.a") } },
    { .name = "texture.triplanar", .title = "Triplanar", .category = "Texture", .kind = SG_K_SAMPLE,
      .in = { INS("texture", TX, SG_D_NONE), INS("position", V3, SG_D_POS_WS), INS("normal", V3, SG_D_NORMAL_WS),
              INS("sampler", SM, SG_D_NONE), IN("tiling", F, 1), IN("sharpness", F, 4) },
      .out = { OUT("rgba", C, "$0"), OUT("rgb", V3, "$0.rgb"), OUT("r", F, "$0.r"), OUT("a", F, "$0.a") } },
    { .name = "texture.sampler", .title = "Sampler State", .category = "Texture", .kind = SG_K_SAMPLER,
      .out = { OUT("sampler", SM, NULL) },
      .props = { PENUM("filter", "KlySgFilter", 0), PENUM("wrap", "KlySgWrap", 0) } },
    { .name = "texture.normal_unpack", .title = "Normal Unpack", .category = "Texture",
      .in = { IN("texel", C, 0.5f, 0.5f, 1, 1), IN("strength", F, 1) },
      .out = { OUT("normal", V3, "sg_normal_unpack($texel, $strength)") } },
    { .name = "texture.normal_blend", .title = "Normal Blend", .category = "Texture",
      .in = { IN("a", V3, 0, 0, 1), IN("b", V3, 0, 0, 1) },
      .out = { OUT("normal", V3, "normalize(float3($a.xy + $b.xy, $a.z * $b.z))") } },
    { .name = "texture.parallax", .title = "Parallax Offset", .category = "Texture", .stage = SG_STAGE_FRAGMENT,
      .in = { IN("height", F, 0.5f), IN("amplitude", F, 0.05f), INS("uv", V2, SG_D_UV), INS("view_ts", V3, SG_D_VIEW_TS) },
      .out = { OUT("uv", V2, "sg_parallax($uv, $height, $amplitude, $view_ts)") } },

    /* ---- procedural ---- */
    { .name = "noise.value", .title = "Value Noise", .category = "Procedural", .op = SG_OP_VALUE_NOISE,
      .in = { INS("uv", V2, SG_D_UV), IN("scale", F, 8) }, .out = { OUT("out", F, "sg_value_noise($uv * $scale)") } },
    { .name = "noise.value3", .title = "Value Noise 3D", .category = "Procedural", .op = SG_OP_VALUE_NOISE3,
      .in = { INS("position", V3, SG_D_POS_WS), IN("scale", F, 1) },
      .out = { OUT("out", F, "sg_value_noise3($position * $scale)") } },
    { .name = "noise.gradient", .title = "Gradient Noise", .category = "Procedural", .op = SG_OP_GRADIENT_NOISE,
      .in = { INS("uv", V2, SG_D_UV), IN("scale", F, 8) }, .out = { OUT("out", F, "sg_gradient_noise($uv * $scale)") } },
    { .name = "noise.gradient3", .title = "Gradient Noise 3D", .category = "Procedural", .op = SG_OP_GRADIENT_NOISE3,
      .in = { INS("position", V3, SG_D_POS_WS), IN("scale", F, 1) },
      .out = { OUT("out", F, "sg_gradient_noise3($position * $scale)") } },
    { .name = "noise.voronoi", .title = "Voronoi", .category = "Procedural", .op = SG_OP_VORONOI,
      .in = { INS("uv", V2, SG_D_UV), IN("scale", F, 6), IN("jitter", F, 1) },
      .out = { OUT("distance", F, "$0.x"), OUT("cell", F, "$0.y"), OUT("edge", F, "($0.z - $0.x)") } },
    { .name = "noise.fbm", .title = "Fractal Noise", .category = "Procedural", .op = SG_OP_FBM,
      .in = { INS("uv", V2, SG_D_UV), IN("scale", F, 4), IN("lacunarity", F, 2), IN("gain", F, 0.5f) },
      .out = { OUT("out", F, "sg_fbm($uv * $scale, $octaves, $lacunarity, $gain)") }, .props = { PINT("octaves", 4, 1, 8) } },
    { .name = "noise.fbm3", .title = "Fractal Noise 3D", .category = "Procedural", .op = SG_OP_FBM3,
      .in = { INS("position", V3, SG_D_POS_WS), IN("scale", F, 1), IN("lacunarity", F, 2), IN("gain", F, 0.5f) },
      .out = { OUT("out", F, "sg_fbm3($position * $scale, $octaves, $lacunarity, $gain)") },
      .props = { PINT("octaves", 4, 1, 8) } },
    { .name = "pattern.checker", .title = "Checkerboard", .category = "Procedural", .op = SG_OP_CHECKER,
      .in = { INS("uv", V2, SG_D_UV), IN("frequency", V2, 8, 8), IN("color_a", C, 0.2f, 0.2f, 0.2f, 1),
              IN("color_b", C, 0.8f, 0.8f, 0.8f, 1) },
      .out = { OUT("out", C, "lerp($color_a, $color_b, sg_checker($uv, $frequency))") } },
    { .name = "pattern.ramp", .title = "Gradient Ramp", .category = "Procedural", .op = SG_OP_RAMP,
      .in = { IN("t", F, 0.5f), IN("color0", C, 0, 0, 0, 1), IN("color1", C, 0.5f, 0.5f, 0.5f, 1), IN("color2", C, 1, 1, 1, 1),
              IN("color3", C, 1, 1, 1, 1) },
      .out = { OUT("out", C, "sg_ramp4($t, $color0, $color1, $color2, $color3, float4($pos0, $pos1, $pos2, $pos3))") },
      .props = { PFLOAT("pos0", 0, 0, 1), PFLOAT("pos1", 0.5f, 0, 1), PFLOAT("pos2", 1, 0, 1), PFLOAT("pos3", 1, 0, 1) } },

    /* ---- utility ---- */
    { .name = "util.fresnel", .title = "Fresnel", .category = "Utility", .op = SG_OP_FRESNEL,
      .in = { INS("normal", V3, SG_D_NORMAL_WS), INS("view_dir", V3, SG_D_VIEW_DIR), IN("power", F, 5) },
      .out = { OUT("out", F, "sg_fresnel($normal, $view_dir, $power)") } },
    { .name = "util.rim", .title = "Rim", .category = "Utility", .op = SG_OP_RIM,
      .in = { INS("normal", V3, SG_D_NORMAL_WS), INS("view_dir", V3, SG_D_VIEW_DIR), IN("width", F, 0.3f),
              IN("softness", F, 0.1f) },
      .out = { OUT("out", F, "sg_rim($normal, $view_dir, $width, $softness)") } },
    { .name = "util.hue_saturation", .title = "Hue / Saturation", .category = "Utility", .op = SG_OP_HUE_SAT,
      .in = { IN("color", C, 1, 1, 1, 1), IN("hue", F, 0), IN("saturation", F, 1), IN("value", F, 1) },
      .out = { OUT("out", C, "float4(sg_hue_saturation($color.rgb, $hue, $saturation, $value), $color.a)") } },
    { .name = "util.contrast", .title = "Contrast", .category = "Utility", .op = SG_OP_CONTRAST,
      .in = { IN("color", C, 1, 1, 1, 1), IN("contrast", F, 1) },
      .out = { OUT("out", C, "float4(sg_contrast($color.rgb, $contrast), $color.a)") } },
    { .name = "util.blend", .title = "Blend", .category = "Utility", .op = SG_OP_BLEND,
      .in = { IN("base", C, 0.5f, 0.5f, 0.5f, 1), IN("blend", C, 1, 1, 1, 1), IN("opacity", F, 1) },
      .out = { OUT("out", C, "sg_blend($base, $blend, $opacity, $mode)") }, .props = { PENUM("mode", "KlySgBlend", 0) } },
    { .name = "util.posterize", .title = "Posterize", .category = "Utility", .op = SG_OP_POSTERIZE,
      .in = { IN("in", DY, 0.5f, 0.5f, 0.5f, 0.5f), IN("steps", F, 4) }, .out = { OUT("out", DY, "(floor($in * $steps) / $steps)") } },
    { .name = "util.dither", .title = "Dither", .category = "Utility", .stage = SG_STAGE_FRAGMENT,
      .out = { OUT("threshold", F, "sg_bayer($c.frag.xy)") } },
    { .name = "util.luminance", .title = "Luminance", .category = "Utility", .op = SG_OP_LUMINANCE,
      .in = { IN("color", C, 1, 1, 1, 1) }, .out = { OUT("out", F, "luminance($color.rgb)") } },
    { .name = "util.rgb_to_hsv", .title = "RGB to HSV", .category = "Utility", .op = SG_OP_RGB_HSV,
      .in = { IN("rgb", V3, 1, 1, 1) }, .out = { OUT("hsv", V3, "sg_rgb_to_hsv($rgb)") } },
    { .name = "util.hsv_to_rgb", .title = "HSV to RGB", .category = "Utility", .op = SG_OP_HSV_RGB,
      .in = { IN("hsv", V3, 0, 0, 1) }, .out = { OUT("rgb", V3, "sg_hsv_to_rgb($hsv)") } },
    { .name = "util.branch", .title = "Branch", .category = "Utility", .op = SG_OP_BRANCH,
      .in = { IN("condition", B, 0), IN("true", DY, 1, 1, 1, 1), IN("false", DY, 0, 0, 0, 0) },
      .out = { OUT("out", DY, "($condition ? $true : $false)") } },
    { .name = "util.compare", .title = "Compare", .category = "Utility", .op = SG_OP_COMPARE,
      .in = { IN("a", F, 0), IN("b", F, 0) }, .out = { OUT("out", B, "($a < $b)|($a <= $b)|($a > $b)|($a >= $b)|($a == $b)|($a != $b)") },
      .props = { PENUM("op", "KlySgCompare", 0) } },
    { .name = "util.and", .title = "And", .category = "Utility", .op = SG_OP_AND, .in = { IN("a", B, 0), IN("b", B, 0) },
      .out = { OUT("out", B, "($a && $b)") } },
    { .name = "util.or", .title = "Or", .category = "Utility", .op = SG_OP_OR, .in = { IN("a", B, 0), IN("b", B, 0) },
      .out = { OUT("out", B, "($a || $b)") } },
    { .name = "util.not", .title = "Not", .category = "Utility", .op = SG_OP_NOT, .in = { IN("in", B, 0) },
      .out = { OUT("out", B, "(!$in)") } },

    /* ---- outputs (lighting models) ---- */
    { .name = "output.pbr", .title = "PBR Output", .category = "Output", .kind = SG_K_MASTER, .master = SG_M_PBR,
      .in = { IN("base_color", C, 0.8f, 0.8f, 0.8f, 1), IN("metallic", F, 0), IN("roughness", F, 0.5f),
              IN("normal", V3, 0, 0, 1), IN("emissive", C, 0, 0, 0, 1), IN("occlusion", F, 1), IN("alpha", F, 1),
              IN("alpha_cutoff", F, 0.5f), IN("vertex_offset", V3, 0, 0, 0) },
      .props = { PENUM("blend", "KlySgAlpha", 0), PBOOL("double_sided", 0), PENUM("normal_space", "KlySgNormalSpace", 0),
                 PENUM("offset_space", "KlySgOffsetSpace", 0), PBOOL("alpha_dither", 0) } },
    { .name = "output.toon", .title = "Toon Output", .category = "Output", .kind = SG_K_MASTER, .master = SG_M_TOON,
      .in = { IN("base_color", C, 0.8f, 0.8f, 0.8f, 1), IN("roughness", F, 0.7f), IN("normal", V3, 0, 0, 1),
              IN("emissive", C, 0, 0, 0, 1), IN("wrap", F, 0.3f), IN("bands", F, 3), INS("ramp", TX, SG_D_NONE),
              IN("alpha", F, 1), IN("alpha_cutoff", F, 0.5f), IN("vertex_offset", V3, 0, 0, 0) },
      .props = { PENUM("blend", "KlySgAlpha", 0), PBOOL("double_sided", 0), PENUM("normal_space", "KlySgNormalSpace", 0),
                 PENUM("offset_space", "KlySgOffsetSpace", 0), PENUM("ramp_filter", "KlySgFilter", 0), PBOOL("alpha_dither", 0) } },
    { .name = "output.unlit", .title = "Unlit Output", .category = "Output", .kind = SG_K_MASTER, .master = SG_M_UNLIT,
      .in = { IN("color", C, 1, 1, 1, 1), IN("alpha", F, 1), IN("alpha_cutoff", F, 0.5f), IN("vertex_offset", V3, 0, 0, 0) },
      .props = { PENUM("blend", "KlySgAlpha", 0), PBOOL("double_sided", 0), PENUM("offset_space", "KlySgOffsetSpace", 0),
                 PBOOL("alpha_dither", 0) } },

    /* ---- custom code ---- */
    { .name = "custom.slang", .title = "Custom Slang", .category = "Custom", .kind = SG_K_CUSTOM,
      .props = { PSTR("inputs", "float3 a, float b"), PSTR("outputs", "float3 out"), PSTR("code", "out = a * b;") } },

    /* ---- reroute (the editor's graph.reroute is "any"; this one is typed by use) ---- */
};

#define NODE_COUNT KLY_ARRAY_COUNT(g_nodes)

/* Conversions between fixed types, registered as hidden nodes. */
static const uint8_t g_conv_types[] = { F, V2, V3, V4, C, B };
#define CONV_N (KLY_ARRAY_COUNT(g_conv_types))
static SgNodeDef g_conv[CONV_N * CONV_N];
static char g_conv_names[CONV_N * CONV_N][32];
static uint32_t g_conv_count;

static SgLayout g_layouts[NODE_COUNT + CONV_N * CONV_N];
static atomic_int g_built; /* 0 = not yet, 1 = building, 2 = done (cooks register on job threads) */

static void build_tables_once(void);

static void build_tables(void) {
    if (atomic_load_explicit(&g_built, memory_order_acquire) == 2) return;
    int expected = 0;
    if (atomic_compare_exchange_strong(&g_built, &expected, 1)) {
        build_tables_once();
        atomic_store_explicit(&g_built, 2, memory_order_release);
        return;
    }
    while (atomic_load_explicit(&g_built, memory_order_acquire) != 2) kly_thread_yield();
}

static void build_tables_once(void) {
    for (uint32_t a = 0; a < CONV_N; a++)
        for (uint32_t b = 0; b < CONV_N; b++) {
            if (a == b) continue;
            /* colour and vec4 are the same data: no node needed */
            uint8_t ta = g_conv_types[a], tb = g_conv_types[b];
            SgNodeDef *d = &g_conv[g_conv_count];
            snprintf(g_conv_names[g_conv_count], sizeof g_conv_names[0], "convert.%s.%s", sg_type_pin_name(ta),
                     sg_type_pin_name(tb));
            *d = (SgNodeDef){ .name = g_conv_names[g_conv_count], .title = "Convert", .category = "Convert",
                              .kind = SG_K_CONV, .in = { { "in", ta, SG_D_VALUE, { 0 }, NULL } },
                              .out = { { "out", tb, 0, { 0 }, NULL } } };
            g_conv_count++;
        }
    for (uint32_t i = 0; i < NODE_COUNT + g_conv_count; i++) {
        SgNodeDef *d = i < NODE_COUNT ? &g_nodes[i] : &g_conv[i - NODE_COUNT];
        d->nin = d->nout = d->nprops = 0;
        while (d->nin < SG_MAX_IN && d->in[d->nin].name) d->nin++;
        while (d->nout < SG_MAX_OUT && d->out[d->nout].name) d->nout++;
        while (d->nprops < SG_MAX_PROPS && d->props[d->nprops].name) d->nprops++;
        /* layout: valued inputs, then props */
        SgLayout *l = &g_layouts[i];
        uint32_t off = 0;
        for (uint32_t k = 0; k < d->nin; k++) {
            uint32_t t = d->in[k].type;
            bool valued = d->in[k].def == SG_D_VALUE && (sg_type_numeric(t) || t == SG_T_BOOL || t == SG_T_DYN);
            l->in_off[k] = UINT32_MAX;
            if (!valued || d->kind == SG_K_CONV) continue;
            off = (off + 3) & ~3u;
            l->in_off[k] = off;
            off += t == SG_T_BOOL ? 4 : (t == SG_T_DYN ? 4 : sg_type_dim(t)) * 4;
        }
        for (uint32_t k = 0; k < d->nprops; k++) {
            const SgPropDef *p = &d->props[k];
            uint32_t size = 4, align = 4;
            switch (p->kind) {
            case SG_P_VEC2: size = 8; break;
            case SG_P_VEC3: size = 12; break;
            case SG_P_VEC4:
            case SG_P_COLOR: size = 16; break;
            case SG_P_STRING: size = sizeof(char *), align = _Alignof(char *); break;
            case SG_P_ASSET: size = 8, align = 8; break;
            case SG_P_INT:
            case SG_P_ENUM: size = 4; break;
            case SG_P_BOOL: size = 1, align = 1; break;
            default: break;
            }
            off = (off + align - 1) & ~(align - 1);
            l->prop_off[k] = off;
            off += size;
        }
        l->size = (off + 7) & ~7u;
    }
}

uint32_t sg_node_count(void) {
    build_tables();
    return NODE_COUNT + g_conv_count;
}

const SgNodeDef *sg_node_at(uint32_t i) {
    build_tables();
    if (i < NODE_COUNT) return &g_nodes[i];
    return i - NODE_COUNT < g_conv_count ? &g_conv[i - NODE_COUNT] : NULL;
}

static uint32_t node_index(const SgNodeDef *d) {
    if (d >= g_nodes && d < g_nodes + NODE_COUNT) return (uint32_t)(d - g_nodes);
    return NODE_COUNT + (uint32_t)(d - g_conv);
}

const SgNodeDef *sg_node_find(const char *name) {
    build_tables();
    if (!name) return NULL;
    for (uint32_t i = 0; i < NODE_COUNT + g_conv_count; i++) {
        const SgNodeDef *d = sg_node_at(i);
        if (strcmp(d->name, name) == 0) return d;
    }
    return NULL;
}

const SgLayout *sg_node_layout(const SgNodeDef *d) { return &g_layouts[node_index(d)]; }

int sg_node_prop_index(const SgNodeDef *d, const char *name) {
    for (uint32_t k = 0; k < d->nprops; k++)
        if (strcmp(d->props[k].name, name) == 0) return (int)k;
    return -1;
}
int sg_node_in_index(const SgNodeDef *d, const char *name) {
    for (uint32_t k = 0; k < d->nin; k++)
        if (strcmp(d->in[k].name, name) == 0) return (int)k;
    return -1;
}
int sg_node_out_index(const SgNodeDef *d, const char *name) {
    for (uint32_t k = 0; k < d->nout; k++)
        if (strcmp(d->out[k].name, name) == 0) return (int)k;
    return -1;
}

/* ---- prop accessors ---- */

void sg_in_default(const SgNodeDef *d, const void *props, uint32_t in, float out[4]) {
    memcpy(out, d->in[in].v, sizeof d->in[in].v);
    const SgLayout *l = sg_node_layout(d);
    if (!props || l->in_off[in] == UINT32_MAX) return;
    const uint8_t *p = (const uint8_t *)props + l->in_off[in];
    uint32_t t = d->in[in].type;
    if (t == SG_T_BOOL) {
        out[0] = *(const bool *)p ? 1.0f : 0.0f;
        return;
    }
    memcpy(out, p, sizeof(float) * (t == SG_T_DYN ? 4 : sg_type_dim(t)));
}

static const uint8_t *prop_ptr(const SgNodeDef *d, const void *props, const char *name, const SgPropDef **pd) {
    int k = sg_node_prop_index(d, name);
    if (k < 0) return NULL;
    *pd = &d->props[k];
    return props ? (const uint8_t *)props + sg_node_layout(d)->prop_off[k] : NULL;
}

float sg_prop_float(const SgNodeDef *d, const void *props, const char *name, float dflt) {
    const SgPropDef *pd;
    const uint8_t *p = prop_ptr(d, props, name, &pd);
    if (!p) {
        int k = sg_node_prop_index(d, name);
        return k >= 0 ? d->props[k].v[0] : dflt;
    }
    switch (pd->kind) {
    case SG_P_INT:
    case SG_P_ENUM: return (float)*(const int32_t *)p;
    case SG_P_BOOL: return *(const bool *)p ? 1.0f : 0.0f;
    case SG_P_FLOAT:
    case SG_P_VEC2:
    case SG_P_VEC3:
    case SG_P_VEC4:
    case SG_P_COLOR: return *(const float *)p;
    default: return dflt;
    }
}

int64_t sg_prop_int(const SgNodeDef *d, const void *props, const char *name, int64_t dflt) {
    int k = sg_node_prop_index(d, name);
    if (k < 0) return dflt;
    return (int64_t)sg_prop_float(d, props, name, (float)dflt);
}

void sg_prop_vec(const SgNodeDef *d, const void *props, const char *name, float out[4]) {
    int k = sg_node_prop_index(d, name);
    memset(out, 0, sizeof(float) * 4);
    if (k < 0) return;
    const SgPropDef *pd = &d->props[k];
    memcpy(out, pd->v, sizeof pd->v);
    if (!props) return;
    const uint8_t *p = (const uint8_t *)props + sg_node_layout(d)->prop_off[k];
    uint32_t n = pd->kind == SG_P_VEC2 ? 2 : pd->kind == SG_P_VEC3 ? 3 : (pd->kind == SG_P_VEC4 || pd->kind == SG_P_COLOR) ? 4 : 0;
    if (n) memcpy(out, p, sizeof(float) * n);
    else out[0] = sg_prop_float(d, props, name, 0);
}

const char *sg_prop_str(const SgNodeDef *d, const void *props, const char *name) {
    int k = sg_node_prop_index(d, name);
    if (k < 0 || d->props[k].kind != SG_P_STRING) return "";
    if (!props) return d->props[k].s ? d->props[k].s : "";
    const char *s = *(char *const *)((const uint8_t *)props + sg_node_layout(d)->prop_off[k]);
    return s ? s : "";
}

uint64_t sg_prop_asset(const SgNodeDef *d, const void *props, const char *name) {
    int k = sg_node_prop_index(d, name);
    if (k < 0 || d->props[k].kind != SG_P_ASSET || !props) return 0;
    return *(const uint64_t *)((const uint8_t *)props + sg_node_layout(d)->prop_off[k]);
}

/* ---- custom node declarations ---- */

bool sg_ident_ok(const char *s) {
    if (!s || !(isalpha((unsigned char)*s) || *s == '_')) return false;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && *s != '_') return false;
    return true;
}

static uint32_t decl_type(const char *t) {
    static const struct { const char *n; uint32_t t; } names[] = {
        { "float", F }, { "float2", V2 }, { "float3", V3 }, { "float4", V4 }, { "vec2", V2 }, { "vec3", V3 }, { "vec4", V4 },
        { "color", C }, { "bool", B }, { "float3x3", M3 }, { "float4x4", M4 }, { "mat3", M3 }, { "mat4", M4 },
        { "texture2D", TX }, { "sampler", SM },
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(names); i++)
        if (strcmp(names[i].n, t) == 0) return names[i].t;
    return SG_T_NONE;
}

bool sg_parse_decls(const char *s, SgDecl *out, uint32_t cap, uint32_t *count, char *err, size_t errcap) {
    *count = 0;
    if (!s) return true;
    const char *p = s;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == ',') p++;
        if (!*p) break;
        char type[32] = { 0 }, name[32] = { 0 };
        size_t n = 0;
        while (*p && !isspace((unsigned char)*p) && *p != ',' && n < sizeof type - 1) type[n++] = *p++;
        while (*p == ' ' || *p == '\t') p++;
        n = 0;
        while (*p && !isspace((unsigned char)*p) && *p != ',' && n < sizeof name - 1) name[n++] = *p++;
        uint32_t t = decl_type(type);
        if (!t) {
            snprintf(err, errcap, "unknown type '%s'", type);
            return false;
        }
        if (!sg_ident_ok(name)) {
            snprintf(err, errcap, "'%s' is not a valid name", name);
            return false;
        }
        for (uint32_t k = 0; k < *count; k++)
            if (strcmp(out[k].name, name) == 0) {
                snprintf(err, errcap, "'%s' is declared twice", name);
                return false;
            }
        if (*count >= cap) {
            snprintf(err, errcap, "more than %u pins", cap);
            return false;
        }
        snprintf(out[*count].name, sizeof out[0].name, "%s", name);
        out[*count].type = t;
        (*count)++;
    }
    return true;
}

/* ---- numbers ---- */

void sg_format_float(float v, char *buf, size_t cap) {
    if (v != v || v > 3.0e38f || v < -3.0e38f) v = v != v ? 0.0f : (v > 0 ? 3.0e38f : -3.0e38f);
    if (v == 0.0f) v = 0.0f; /* no "-0.0" */
    char tmp[48];
    for (int prec = 1; prec <= 9; prec++) {
        snprintf(tmp, sizeof tmp, "%.*g", prec, (double)v);
        if (strtof(tmp, NULL) == v) break;
    }
    bool frac = strchr(tmp, '.') || strchr(tmp, 'e') || strchr(tmp, 'n') || strchr(tmp, 'i');
    if (!frac) {
        size_t n = strlen(tmp);
        memcpy(tmp + n, ".0", 3);
    }
    if (tmp[0] == '-') snprintf(buf, cap, "(%s)", tmp);
    else snprintf(buf, cap, "%s", tmp);
}

/* ---- reflected props types ---- */

static void props_ctor(void *ptr, uint32_t count, const KlyTypeDesc *type) {
    const char *nm = type->name;
    if (strncmp(nm, "KlySg_", 6) != 0) return;
    const SgNodeDef *d = NULL;
    for (uint32_t i = 0; i < sg_node_count() && !d; i++) {
        const SgNodeDef *c = sg_node_at(i);
        char buf[96];
        snprintf(buf, sizeof buf, "KlySg_%s", c->name);
        for (char *q = buf; *q; q++)
            if (*q == '.') *q = '_';
        if (strcmp(buf, nm) == 0) d = c;
    }
    for (uint32_t n = 0; n < count; n++) {
        uint8_t *base = (uint8_t *)ptr + (size_t)n * type->size;
        memset(base, 0, type->size);
        if (!d) continue;
        const SgLayout *l = sg_node_layout(d);
        for (uint32_t k = 0; k < d->nin; k++) {
            if (l->in_off[k] == UINT32_MAX) continue;
            uint32_t t = d->in[k].type;
            if (t == SG_T_BOOL) *(bool *)(base + l->in_off[k]) = d->in[k].v[0] != 0;
            else memcpy(base + l->in_off[k], d->in[k].v, sizeof(float) * (t == SG_T_DYN ? 4 : sg_type_dim(t)));
        }
        for (uint32_t k = 0; k < d->nprops; k++) {
            const SgPropDef *p = &d->props[k];
            uint8_t *f = base + l->prop_off[k];
            switch (p->kind) {
            case SG_P_FLOAT: *(float *)f = p->v[0]; break;
            case SG_P_INT:
            case SG_P_ENUM: *(int32_t *)f = (int32_t)p->v[0]; break;
            case SG_P_BOOL: *(bool *)f = p->v[0] != 0; break;
            case SG_P_VEC2: memcpy(f, p->v, 8); break;
            case SG_P_VEC3: memcpy(f, p->v, 12); break;
            case SG_P_VEC4:
            case SG_P_COLOR: memcpy(f, p->v, 16); break;
            case SG_P_STRING: *(char **)f = p->s ? kly_strdup(p->s) : NULL; break;
            default: break;
            }
        }
    }
}

static KlyTypeId register_props(KlyTypeRegistry *types, const SgNodeDef *d) {
    const SgLayout *l = sg_node_layout(d);
    KlyFieldDesc fields[SG_MAX_IN + SG_MAX_PROPS];
    uint32_t nf = 0;
    for (uint32_t k = 0; k < d->nin; k++) {
        if (l->in_off[k] == UINT32_MAX) continue;
        uint32_t t = d->in[k].type;
        KlyFieldDesc f = { .name = d->in[k].name, .offset = l->in_off[k] };
        f.type = t == SG_T_FLOAT ? KLY_TYPE_F32 : t == SG_T_VEC2 ? KLY_TYPE_VEC2 : t == SG_T_VEC3 ? KLY_TYPE_VEC3
                 : t == SG_T_BOOL ? KLY_TYPE_BOOL : KLY_TYPE_VEC4;
        f.color = t == SG_T_COLOR;
        fields[nf++] = f;
    }
    for (uint32_t k = 0; k < d->nprops; k++) {
        const SgPropDef *p = &d->props[k];
        KlyFieldDesc f = { .name = p->name, .offset = l->prop_off[k] };
        switch (p->kind) {
        case SG_P_FLOAT: f.type = KLY_TYPE_F32; break;
        case SG_P_INT: f.type = KLY_TYPE_I32; break;
        case SG_P_BOOL: f.type = KLY_TYPE_BOOL; break;
        case SG_P_VEC2: f.type = KLY_TYPE_VEC2; break;
        case SG_P_VEC3: f.type = KLY_TYPE_VEC3; break;
        case SG_P_VEC4: f.type = KLY_TYPE_VEC4; break;
        case SG_P_COLOR: f.type = KLY_TYPE_VEC4, f.color = true; break;
        case SG_P_STRING: f.type = KLY_TYPE_STRING; break;
        case SG_P_ENUM: f.type_name = p->enum_type; break;
        case SG_P_ASSET: f.type = KLY_TYPE_ASSET, f.asset_ref = true; break;
        default: continue;
        }
        if (p->lo != p->hi) {
            f.has_range = true;
            f.range_min = p->lo;
            f.range_max = p->hi;
        }
        fields[nf++] = f;
    }
    if (!nf) return 0;
    char name[96];
    snprintf(name, sizeof name, "KlySg_%s", d->name);
    for (char *q = name; *q; q++)
        if (*q == '.') *q = '_';
    KlyTypeId have = kly_types_find(types, name);
    if (have) return have;
    KlyTypeDesc td = { .name = name, .kind = KLY_KIND_STRUCT, .size = l->size, .align = 8, .fields = fields,
                       .field_count = nf, .hooks = { .ctor = props_ctor } };
    return kly_types_register(types, &td);
}

static void register_enums(KlyTypeRegistry *types) {
    static const KlyEnumConst space[] = { { "object", 0 }, { "world", 1 }, { "camera", 2 }, { "view", 3 } };
    static const KlyEnumConst alpha[] = { { "opaque", 0 }, { "masked", 1 }, { "transparent", 2 } };
    static const KlyEnumConst blend[] = { { "mix", 0 },     { "multiply", 1 },   { "screen", 2 },  { "overlay", 3 },
                                          { "add", 4 },     { "subtract", 5 },   { "soft_light", 6 }, { "lighten", 7 },
                                          { "darken", 8 },  { "difference", 9 } };
    static const KlyEnumConst filter[] = { { "linear", 0 }, { "point", 1 } };
    static const KlyEnumConst wrap[] = { { "repeat", 0 }, { "clamp", 1 }, { "mirror", 2 } };
    static const KlyEnumConst texdef[] = { { "white", 0 }, { "black", 1 }, { "grey", 2 }, { "normal", 3 } };
    static const KlyEnumConst cmp[] = { { "less", 0 }, { "less_equal", 1 }, { "greater", 2 }, { "greater_equal", 3 },
                                        { "equal", 4 }, { "not_equal", 5 } };
    static const KlyEnumConst nspace[] = { { "tangent", 0 }, { "world", 1 } };
    static const KlyEnumConst ospace[] = { { "object", 0 }, { "world", 1 } };
    static const struct { const char *n; const KlyEnumConst *c; uint32_t k; } enums[] = {
        { "KlySgSpace", space, 4 },      { "KlySgAlpha", alpha, 3 },     { "KlySgBlend", blend, 10 },
        { "KlySgFilter", filter, 2 },    { "KlySgWrap", wrap, 3 },       { "KlySgTexDefault", texdef, 4 },
        { "KlySgCompare", cmp, 6 },      { "KlySgNormalSpace", nspace, 2 }, { "KlySgOffsetSpace", ospace, 2 },
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(enums); i++) {
        if (kly_types_find(types, enums[i].n)) continue;
        kly_types_register(types, &(KlyTypeDesc){ .name = enums[i].n, .kind = KLY_KIND_ENUM, .constants = enums[i].c,
                                                  .constant_count = enums[i].k });
    }
}

/* ---- custom node pins ---- */

static void custom_pins(const KlyGraph *g, KlyGraphId node, KlyGraphPinList *out, void *user) {
    KLY_UNUSED(user);
    KlyGraphNode n;
    if (!kly_graph_node(g, node, &n)) return;
    const SgNodeDef *d = sg_node_find("custom.slang");
    SgDecl decl[16];
    uint32_t count;
    char err[96];
    if (sg_parse_decls(sg_prop_str(d, n.props, "inputs"), decl, 16, &count, err, sizeof err))
        for (uint32_t i = 0; i < count; i++)
            kly_vec_push(out, (KlyGraphPin){ .name = kly_intern_c(decl[i].name), .type = sg_type_pin_name(decl[i].type),
                                             .dir = KLY_GRAPH_PIN_IN, .field = UINT32_MAX });
    if (sg_parse_decls(sg_prop_str(d, n.props, "outputs"), decl, 16, &count, err, sizeof err))
        for (uint32_t i = 0; i < count; i++)
            kly_vec_push(out, (KlyGraphPin){ .name = kly_intern_c(decl[i].name), .type = sg_type_pin_name(decl[i].type),
                                             .dir = KLY_GRAPH_PIN_OUT, .field = UINT32_MAX });
}

/* ---- connection rules ---- */

static bool can_connect(const KlyGraphType *t, const char *from, const char *to, void *user) {
    KLY_UNUSED(t);
    KLY_UNUSED(user);
    if (strcmp(from, to) == 0 || strcmp(from, KLY_GRAPH_PIN_ANY) == 0 || strcmp(to, KLY_GRAPH_PIN_ANY) == 0) return true;
    uint32_t a = sg_type_from_pin(from), b = sg_type_from_pin(to);
    /* the dynamic vector meets any numeric type (and bools as 0/1) */
    if (a == SG_T_DYN) return sg_type_numeric(b) || b == SG_T_BOOL;
    if (b == SG_T_DYN) return sg_type_numeric(a) || a == SG_T_BOOL;
    /* colour and vec4 are the same data */
    if ((a == SG_T_COLOR && b == SG_T_VEC4) || (a == SG_T_VEC4 && b == SG_T_COLOR)) return true;
    return false;
}

static bool compile_cb(KlyGraphCompileCtx *ctx) {
    KlyShaderGraphOutput out;
    bool ok = sg_generate(ctx->source, &out, true, NULL);
    kly_vec_foreach(KlyGraphDiag, d, &out.diags) kly_vec_push(ctx->diags, *d);
    if (ok) {
        KlyStrBuf payload = { 0 };
        out.data.source = out.source;
        kly_material_shader_write(&out.data, &payload);
        out.data.source = NULL;
        kly_bin_bytes(ctx->out, payload.data, payload.len);
        kly_sb_free(&payload);
    }
    kly_shader_graph_output_free(&out);
    return ok;
}

KlyGraphType *kly_shader_graph_register(KlyGraphRegistry *reg) {
    const KlyGraphType *have = kly_graph_type_find(reg, KLY_SHADER_GRAPH_TYPE);
    if (have) return (KlyGraphType *)have;
    build_tables();
    KlyTypeRegistry *types = kly_graph_registry_types(reg);
    register_enums(types);
    KlyGraphType *t = kly_graph_type_register(reg, &(KlyGraphTypeDesc){ .name = KLY_SHADER_GRAPH_TYPE, .version = 1,
                                                                        .compile = compile_cb, .can_connect = can_connect });
    if (!t) return NULL;
    for (uint32_t i = 1; i < SG_T_COUNT; i++) kly_graph_type_add_pin_type(t, g_types[i].pin, g_types[i].color);
    bool ok = true;
    for (uint32_t i = 0; i < sg_node_count(); i++) {
        const SgNodeDef *d = sg_node_at(i);
        KlyGraphPin pins[SG_MAX_IN + SG_MAX_OUT];
        uint32_t np = 0;
        for (uint32_t k = 0; k < d->nin; k++)
            pins[np++] = (KlyGraphPin){ .name = d->in[k].name, .type = g_types[d->in[k].type].pin, .dir = KLY_GRAPH_PIN_IN,
                                        .required = d->in[k].def == SG_D_NONE && d->in[k].type != SG_T_TEX &&
                                                    d->in[k].type != SG_T_SAMPLER,
                                        .field = UINT32_MAX };
        for (uint32_t k = 0; k < d->nout; k++)
            pins[np++] = (KlyGraphPin){ .name = d->out[k].name, .type = g_types[d->out[k].type].pin, .dir = KLY_GRAPH_PIN_OUT,
                                        .field = UINT32_MAX };
        KlyTypeId props = register_props(types, d);
        ok = kly_graph_type_add_node(t, &(KlyGraphNodeTypeDesc){
                 .name = d->name, .title = d->title, .category = d->category, .props = props, .pins = pins, .pin_count = np,
                 .dynamic_pins = d->kind == SG_K_CUSTOM ? custom_pins : NULL, .hidden = d->kind == SG_K_CONV }) &&
             ok;
        if (d->kind == SG_K_CONV)
            ok = kly_graph_type_add_conversion(t, g_types[d->in[0].type].pin, g_types[d->out[0].type].pin, d->name) && ok;
    }
    sg_register_rules(t);
    if (!ok) kly_log_error("shader graph: node library registration failed");
    return t;
}
