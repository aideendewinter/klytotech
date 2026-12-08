/* klyto-charbase's MakeHuman importer and the KCB2 base files: number,
 * JSON, target and OBJ parsing, the vertex numbering, macro corner
 * weights, quantisation, the files' round trip and their rejection of
 * corrupt input; on the MakeHuman packages (KLY_TEST_MH and friends, set
 * by `zig build test` from --mh= etc.) the compiled base itself: mirror
 * symmetry, skin weights, joints within their cubes, the arm repose,
 * landmarks, targets, the face variation sliders, the size budget and
 * byte-identical rebuilds. The
 * cases that need the packages pass without checking when they are
 * absent (tools/sanitize.sh, executables run by hand). */
#include "kly_test.h"
#include "character/character_internal.h"
#include "character/build/mh_build.h"
#include "char_base.h"
#include "char_parts_stub.h"
#include "character_gallery.h"
#include "fuzz_mutate.h"
#include "kly/char_anim.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/serial.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stb_image_write.h>

/* stb_image_write (third_party/impl/stb_impl.c): zlib stream, kly_alloc'd. */
unsigned char *stbi_zlib_compress(unsigned char *data, int data_len, int *out_len, int quality);

/* ---- the MakeHuman build, once per process ---- */

static const char *env_dir(const char *name) {
    const char *d = getenv(name);
    return d && d[0] ? d : NULL;
}

static MhBuildDesc mh_desc(void) {
    return (MhBuildDesc){ env_dir("KLY_TEST_MH"), env_dir("KLY_TEST_MH_FACEUNITS"), env_dir("KLY_TEST_MH_SYSTEM") };
}

typedef struct Shared {
    int state; /* 0 not built, 1 built, -1 failed */
    MhBuild build;
    KlyCharBytes core, anat, young;
} Shared;
static Shared g_mh;

static const Shared *shared(void) {
    kly_test_allow_leaks();
    if (g_mh.state == 0) {
        MhBuildDesc d = mh_desc();
        char err[512] = "";
        g_mh.state = -1;
        if (mh_build_run(&d, &g_mh.build, err, sizeof err)) {
            if (char_base2_save(g_mh.build.base, &g_mh.core, &g_mh.anat, &g_mh.young)) g_mh.state = 1;
            else snprintf(err, sizeof err, "char_base2_save failed");
        }
        if (g_mh.state < 0) kly_test_fail(__FILE__, __LINE__, "MakeHuman build failed: %s", err);
    }
    return g_mh.state > 0 ? &g_mh : NULL;
}

/* The MakeHuman build, or NULL (and the case passes) without the packages. */
#define NEED_MH(s)                                                                           \
    const Shared *s = NULL;                                                                  \
    do {                                                                                     \
        if (!env_dir("KLY_TEST_MH")) {                                                       \
            kly_log_info("test_charbase: no MakeHuman package (--mh=): case not checked");   \
            return;                                                                          \
        }                                                                                    \
        s = shared();                                                                        \
        KLY_REQUIRE(s);                                                                      \
    } while (0)

static bool parse(const char *text, MhNum *n, const char **rest) {
    const char *p = text;
    bool ok = mh_parse_num(&p, text + strlen(text), n);
    if (rest) *rest = p;
    return ok;
}

/* ---- numbers ---- */

KLY_TEST(charbase_number_parsing) {
    MhNum n;
    const char *rest;
    KLY_EXPECT(parse("0", &n, NULL) && n.mant == 0 && n.exp10 == 0);
    KLY_EXPECT(parse("-0", &n, NULL) && n.mant == 0);
    float z = mh_num_metres(n);
    KLY_EXPECT(z == 0.0f && !signbit(z)); /* "-0" reads as +0 */
    KLY_EXPECT(parse(".016", &n, NULL) && n.mant == 16 && n.exp10 == -3);
    KLY_EXPECT(mh_num_metres(n) == (float)(16.0 / 1e4));
    KLY_EXPECT(parse("-.016", &n, NULL) && n.mant == -16 && n.exp10 == -3);
    KLY_EXPECT(mh_num_metres(n) == (float)(-16.0 / 1e4));
    KLY_EXPECT(parse("+3", &n, NULL) && n.mant == 3 && n.exp10 == 0);
    KLY_EXPECT(parse("1.5e-3", &n, NULL) && n.mant == 15 && n.exp10 == -4);
    KLY_EXPECT(parse("12E2", &n, NULL) && n.mant == 12 && n.exp10 == 2);
    double d;
    KLY_EXPECT(mh_num_scaled(n, 0, &d) && d == 1200.0);
    KLY_EXPECT(parse("1.", &n, NULL) && n.mant == 1 && n.exp10 == 0);
    KLY_EXPECT(parse("10", &n, NULL) && mh_num_metres(n) == 1.0f);
    KLY_EXPECT(parse("-8.1676", &n, NULL) && mh_num_metres(n) == (float)(-81676.0 / 1e5));
    /* the mantissa limit */
    KLY_EXPECT(parse("9007199254740991", &n, NULL) && n.mant == 9007199254740991ll);
    KLY_EXPECT(!parse("9007199254740992", &n, NULL));
    KLY_EXPECT(!parse("900719925474099.2", &n, NULL));
    KLY_EXPECT(!parse("-9007199254740992", &n, NULL));
    /* malformed */
    static const char *const bad[] = { "", ".", "-", "+", "e5", "1e", "1e+", "-.e1", "1e99999", "x" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) KLY_EXPECT(!parse(bad[i], &n, NULL));
    /* stops at the first character that isn't part of it */
    KLY_EXPECT(parse("3.5abc", &n, &rest) && n.mant == 35 && n.exp10 == -1 && *rest == 'a');
    KLY_EXPECT(parse("7 8", &n, &rest) && n.mant == 7 && *rest == ' ');
    /* spellings of one value give the same bits */
    static const char *const same[] = { "0.30", ".3", "3e-1", "0.300", "30e-2", "+.3" };
    double ref = 0;
    for (size_t i = 0; i < sizeof same / sizeof same[0]; ++i) {
        KLY_EXPECT(parse(same[i], &n, NULL) && mh_num_scaled(n, 0, &d));
        if (i == 0) ref = d;
        KLY_EXPECT(d == ref);
    }
    KLY_EXPECT(ref == 0.3);
    /* out of range */
    KLY_EXPECT(parse("1e30", &n, NULL) && !mh_num_scaled(n, 0, &d));
    KLY_EXPECT(parse("1e-30", &n, NULL) && !mh_num_scaled(n, 0, &d));
    KLY_EXPECT(parse("1e-21", &n, NULL) && mh_num_scaled(n, 1, &d) && d == 1e-22);
}

/* ---- JSON ---- */

KLY_TEST(charbase_json) {
    const char *doc = "\xef\xbb\xbf { \"bones\": { \"a.L\": { \"parent\": null, \"x\": [1, -2.5, 3e2] }, \"b\": {\"parent\": \"a.L\"} },\n"
                      "  \"s\": \"q\\\"\\\\\\/\\n\\u00e9\\ud83d\\ude00\", \"t\": true, \"f\": false, \"e\": [], \"o\": {} }";
    MhJson j;
    KLY_REQUIRE(mh_json_parse(doc, strlen(doc), &j));
    KLY_EXPECT(j.kind == MJ_OBJ && j.n == 6);
    const MhJson *bones = mh_json_get(&j, "bones");
    KLY_REQUIRE(bones && bones->kind == MJ_OBJ && bones->n == 2);
    KLY_EXPECT(strcmp(bones->keys[0], "a.L") == 0 && strcmp(bones->keys[1], "b") == 0); /* file order */
    const MhJson *x = mh_json_get(&bones->items[0], "x");
    KLY_REQUIRE(x && x->kind == MJ_ARR && x->n == 3);
    KLY_EXPECT(x->items[1].kind == MJ_NUM && x->items[1].num.mant == -25 && x->items[1].num.exp10 == -1);
    KLY_EXPECT(x->items[2].num.mant == 3 && x->items[2].num.exp10 == 2);
    KLY_EXPECT(mh_json_get(&bones->items[0], "parent")->kind == MJ_NULL);
    const MhJson *s = mh_json_get(&j, "s");
    KLY_EXPECT(s && s->kind == MJ_STR && strcmp(s->str, "q\"\\/\n\xc3\xa9\xf0\x9f\x98\x80") == 0);
    KLY_EXPECT(mh_json_get(&j, "t")->b && !mh_json_get(&j, "f")->b);
    KLY_EXPECT(mh_json_get(&j, "e")->kind == MJ_ARR && mh_json_get(&j, "o")->kind == MJ_OBJ);
    KLY_EXPECT(!mh_json_get(&j, "missing") && !mh_json_get(x, "a"));
    mh_json_free(&j);
    static const char *const bad[] = {
        "",          "{",         "[1,]",       "{\"a\" 1}",  "{\"a\":}", "\"\\x\"",       "{} x",       "[1 2]",
        "\"\\ud800\"", "\"\\udc00\"", "tru",        "[\"a\n\"]", "{1:2}",    "[-]",           "nul",        "\"abc",
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        KLY_EXPECT(!mh_json_parse(bad[i], strlen(bad[i]), &j));
        KLY_EXPECT(j.kind == MJ_NULL && j.items == NULL); /* nothing left allocated */
    }
    /* nesting is limited */
    char deep[300];
    memset(deep, '[', 150);
    memset(deep + 150, ']', 150);
    KLY_EXPECT(!mh_json_parse(deep, 300, &j));
    KLY_EXPECT(mh_json_parse(deep + 100, 100, &j));
    mh_json_free(&j);
}

/* ---- targets ---- */

/* Wraps a zlib stream's deflate data in a gzip member (no CRC: the reader
 * checks the length). */
static uint8_t *gzip(const char *text, size_t *out_len) {
    int zn = 0;
    unsigned char *z = stbi_zlib_compress((unsigned char *)text, (int)strlen(text), &zn, 8);
    if (!z || zn < 6) return NULL;
    size_t n = 10 + (size_t)(zn - 6) + 8 + 6;
    uint8_t *g = kly_calloc(n, 1);
    static const uint8_t hdr[10] = { 0x1f, 0x8b, 8, 8, 0, 0, 0, 0, 0, 3 }; /* FNAME */
    memcpy(g, hdr, 10);
    memcpy(g + 10, "a.tgt", 6);
    memcpy(g + 16, z + 2, (size_t)(zn - 6));
    uint32_t len = (uint32_t)strlen(text);
    uint8_t *t = g + 16 + (zn - 6);
    t[4] = (uint8_t)len, t[5] = (uint8_t)(len >> 8), t[6] = (uint8_t)(len >> 16), t[7] = (uint8_t)(len >> 24);
    kly_free(z);
    *out_len = n;
    return g;
}

KLY_TEST(charbase_targets_parse) {
    const char *text = "# a comment\n#\n3 .1 -.2 0\r\n\n0 1 2 3\n  7\t-0.5 1e-1 -0\n";
    MhTarget t;
    KLY_REQUIRE(mh_target_parse(text, strlen(text), 8, &t));
    KLY_EXPECT(t.n == 3 && t.idx[0] == 3 && t.idx[1] == 0 && t.idx[2] == 7);
    KLY_EXPECT(t.d[0].x == (float)(1.0 / 100.0) && t.d[0].y == (float)(-2.0 / 100.0) && t.d[0].z == 0.0f);
    KLY_EXPECT(t.d[1].x == 0.1f && t.d[1].y == 0.2f && t.d[1].z == (float)(3.0 / 10.0));
    KLY_EXPECT(t.d[2].x == -0.05f && t.d[2].y == (float)(1.0 / 100.0));
    mh_target_free(&t);
    static const char *const bad[] = { "8 0 0 0\n", "1 0 0 0\n1 0 0 0\n", "1 0 0\n", "1 0 0 0 0\n", "-1 0 0 0\n",
                                       "1 a 0 0\n", "x 0 0 0\n",          "1 0 0 0x\n", "10000000000 0 0 0\n" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        KLY_EXPECT(!mh_target_parse(bad[i], strlen(bad[i]), 8, &t));
        KLY_EXPECT(t.n == 0 && !t.idx);
    }
    KLY_EXPECT(mh_target_parse("", 0, 8, &t) && t.n == 0);
    mh_target_free(&t);
    /* gzip: the same as the plain text, through a file */
    size_t gn = 0;
    uint8_t *gz = gzip(text, &gn);
    KLY_REQUIRE(gz);
    size_t un = 0;
    char *plain = mh_gunzip(gz, gn, &un);
    KLY_EXPECT(plain && un == strlen(text) && memcmp(plain, text, un) == 0);
    kly_free(plain);
    char path[600];
    snprintf(path, sizeof path, "%s/charbase_test.target.gz", kly_test_tmpdir());
    KLY_REQUIRE(kly_fs_write(path, gz, gn));
    uint64_t h1 = 7, h2 = 7;
    KLY_EXPECT(mh_target_read(path, 8, &t, &h1) && t.n == 3 && t.idx[2] == 7 && t.d[2].x == -0.05f);
    mh_target_free(&t);
    KLY_EXPECT(h1 != 7);
    /* a damaged member is rejected */
    gz[gn - 1] ^= 1; /* the length */
    KLY_EXPECT(!mh_gunzip(gz, gn, &un));
    gz[gn - 1] ^= 1;
    gz[2] = 7; /* not deflate */
    KLY_EXPECT(!mh_gunzip(gz, gn, &un));
    KLY_EXPECT(!mh_gunzip(gz, 12, &un));
    kly_free(gz);
    KLY_EXPECT(!mh_target_read("/nonexistent/charbase.target", 8, &t, &h2) && h2 == 7);
}

/* ---- OBJ and the numbering ---- */

KLY_TEST(charbase_obj_reindex) {
    const char *obj = "# test\n"
                      "v 0 0 0\n"      /* 1 joint cube */
                      "v 1 -1.5 0\n"   /* 2 body */
                      "v -1 0.25 0\n"  /* 3 body */
                      "v 1 2 0\n"      /* 4 helper */
                      "v 0 0 1\n"      /* 5 body */
                      "v 2 0 0\n"      /* 6 joint cube */
                      "v 0 3 0.5\n"    /* 7 body */
                      "v 0 4 0\n"      /* 8 helper */
                      "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
                      "g joint-a\nf 1 6 1\n"
                      "g helper-x\nf 4 8 4\n"
                      "g body\nusemtl skin\ns off\nf 2/1 3/2 5/3 7/4\n";
    MhObj o;
    char err[128];
    KLY_REQUIRE(mh_obj_parse(obj, strlen(obj), "body", &o, err, sizeof err));
    KLY_EXPECT(o.nv == 8 && o.nvt == 4 && o.ngroups == 3 && mh_obj_face_count(&o) == 3);
    KLY_EXPECT(mh_obj_group(&o, "body") == 2 && mh_obj_group(&o, "nope") == -1);
    KLY_EXPECT(o.fvt.data[o.fstart.data[2]] == 0 && o.fvt.data[0] == UINT32_MAX);
    /* grounded on the body's lowest vertex (y -1.5) exactly, in metres */
    KLY_EXPECT(o.pos[1].y == 0.0f && o.pos[1].x == 0.1f);
    KLY_EXPECT(o.pos[2].y == (float)(175.0 / 1000.0) && o.pos[2].x == -0.1f);
    KLY_EXPECT(o.pos[0].y == (float)(150.0 / 1000.0));
    int32_t map[8];
    uint32_t nv = 0, nh = 0;
    KLY_REQUIRE(mh_reindex(&o, map, &nv, &nh));
    KLY_EXPECT(nv == 4 && nh == 2);
    static const int32_t want[8] = { -1, 0, 1, 4, 2, -1, 3, 5 };
    for (int i = 0; i < 8; ++i) KLY_EXPECT(map[i] == want[i]);
    mh_obj_free(&o);
    /* a vertex in no face, a group of another kind, bad references */
    const char *orphan = "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 5 5 5\ng body\nf 1 2 3\n";
    KLY_REQUIRE(mh_obj_parse(orphan, strlen(orphan), "body", &o, err, sizeof err));
    KLY_EXPECT(!mh_reindex(&o, map, &nv, &nh));
    mh_obj_free(&o);
    const char *other = "v 0 0 0\nv 1 0 0\nv 0 1 0\ng body\nf 1 2 3\ng skirt\nf 3 2 1\nv 9 9 9\ng thing\nf 4 4 4\n";
    KLY_REQUIRE(mh_obj_parse(other, strlen(other), "body", &o, err, sizeof err));
    KLY_EXPECT(!mh_reindex(&o, map, &nv, &nh));
    mh_obj_free(&o);
    static const char *const bad[] = { "v 0 0\n", "v 0 0 0\nf 1 1 1\n", "v 0 0 0\ng b\nf 1 2 1\n", "v 0 0 0\ng b\nf 1 1\n",
                                       "v 0 0 0\ng b\nf 1/9 1 1\n", "v 0 0 0\ng b\nf 0 1 1\n", "vt 0\n", "" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        KLY_EXPECT(!mh_obj_parse(bad[i], strlen(bad[i]), "b", &o, err, sizeof err));
        KLY_EXPECT(o.pos == NULL && o.fv.data == NULL);
    }
}

/* ---- macro corners ---- */

KLY_TEST(charbase_macro_corner_weights) {
    for (int a = 0; a < MACRO_AXES; ++a) {
        uint32_t n = char_macro_corner_count(a);
        KLY_EXPECT(n >= 2 && n <= 4);
        for (int i = 0; i <= 64; ++i) {
            float f[4], s = 0;
            char_macro_factors(a, (float)i / 64.0f, f);
            for (int k = 0; k < 4; ++k) {
                KLY_EXPECT(f[k] >= 0 && f[k] <= 1);
                if ((uint32_t)k >= n) KLY_EXPECT(f[k] == 0);
                s += f[k];
            }
            KLY_EXPECT(fabsf(s - 1.0f) < 1e-6f);
        }
    }
    float f[4];
    /* the corners themselves */
    static const float age_at[4] = { 0.0f, 0.1875f, 0.5f, 1.0f };
    for (int c = 0; c < 4; ++c) {
        char_macro_factors(MACRO_AGE, age_at[c], f);
        KLY_EXPECT(f[c] == 1.0f);
    }
    char_macro_factors(MACRO_AGE, 0.34375f, f); /* halfway from child to young */
    KLY_EXPECT(f[MACRO_AGE_CHILD] == 0.5f && f[MACRO_AGE_YOUNG] == 0.5f);
    char_macro_factors(MACRO_GENDER, 0.25f, f);
    KLY_EXPECT(f[MACRO_GENDER_FEMALE] == 0.75f && f[MACRO_GENDER_MALE] == 0.25f);
    for (int a = MACRO_MUSCLE; a < MACRO_AXES; ++a) {
        char_macro_factors(a, 0.0f, f);
        KLY_EXPECT(f[MACRO_LEVEL_MIN] == 1.0f);
        char_macro_factors(a, 0.5f, f);
        KLY_EXPECT(f[MACRO_LEVEL_AVG] == 1.0f);
        char_macro_factors(a, 0.75f, f);
        KLY_EXPECT(f[MACRO_LEVEL_AVG] == 0.5f && f[MACRO_LEVEL_MAX] == 0.5f);
        char_macro_factors(a, 2.0f, f); /* clamped */
        KLY_EXPECT(f[MACRO_LEVEL_MAX] == 1.0f);
    }
    /* the corner grid's weights sum to one anywhere; axes a target
     * doesn't vary along don't count */
    float F[MACRO_AXES][4];
    static const float at[MACRO_AXES] = { 0.3f, 0.41f, 0.62f, 0.17f, 0.9f, 0.5f };
    for (int a = 0; a < MACRO_AXES; ++a) char_macro_factors(a, at[a], F[a]);
    CharTarget t;
    memset(&t, 0, sizeof t);
    double sum = 0;
    for (int g = 0; g < 2; ++g)
        for (int ag = 0; ag < 4; ++ag)
            for (int m = 0; m < 3; ++m)
                for (int w = 0; w < 3; ++w) {
                    uint8_t mac[MACRO_AXES] = { (uint8_t)g, (uint8_t)ag, (uint8_t)m, (uint8_t)w, MACRO_ANY, MACRO_ANY };
                    memcpy(t.macro, mac, sizeof mac);
                    sum += char_macro_weight(&t, F);
                }
    KLY_EXPECT(fabs(sum - 1.0) < 1e-5);
    uint8_t ga[MACRO_AXES] = { MACRO_GENDER_MALE, MACRO_AGE_YOUNG, MACRO_ANY, MACRO_ANY, MACRO_ANY, MACRO_ANY };
    memcpy(t.macro, ga, sizeof ga);
    KLY_EXPECT(char_macro_weight(&t, F) == F[MACRO_GENDER][MACRO_GENDER_MALE] * F[MACRO_AGE][MACRO_AGE_YOUNG]);
}

/* ---- quantisation ---- */

KLY_TEST(charbase_quantisation) {
    KlyVec3 d[3] = { { 0.1f, 0, 0 }, { 0, -0.05f, 0 }, { 0, 0, 0.0001f } };
    int k = char_quant_k(d, 3);
    KLY_EXPECT(k == 18); /* 0.1 * 2^18 = 26214.4; 2^19 would overflow */
    KLY_EXPECT(char_quant(0.1f, k) == 26214 && char_quant(-0.05f, k) == -13107);
    KLY_EXPECT(char_quant_k(d, 0) == 0);
    KlyVec3 tiny = { 1e-30f, 0, 0 };
    KLY_EXPECT(char_quant_k(&tiny, 1) == CHAR_QUANT_K_MAX);
    /* the largest exponent that fits, and an error of at most half a quantum */
    uint64_t s = 99;
    for (int it = 0; it < 200; ++it) {
        KlyVec3 v[4];
        for (int i = 0; i < 4; ++i) {
            s = s * 6364136223846793005ull + 1442695040888963407ull;
            float sc = ldexpf(1.0f, (int)((s >> 33) % 20) - 15);
            v[i] = kly_v3(sc * ((float)((s >> 40) & 0xffff) / 65535.0f - 0.5f), sc * 0.25f, -sc * 0.125f);
        }
        k = char_quant_k(v, 4);
        float m = 0, q = ldexpf(1.0f, -k);
        for (int i = 0; i < 4; ++i) {
            m = fmaxf(m, fmaxf(fabsf(v[i].x), fmaxf(fabsf(v[i].y), fabsf(v[i].z))));
            float c[3] = { v[i].x, v[i].y, v[i].z };
            for (int a = 0; a < 3; ++a) KLY_EXPECT(fabsf((float)char_quant(c[a], k) * q - c[a]) <= 0.5f * q);
        }
        KLY_EXPECT(rintf(ldexpf(m, k)) <= 32767.0f);
        if (k < CHAR_QUANT_K_MAX) KLY_EXPECT(rintf(ldexpf(m, k + 1)) > 32767.0f);
    }
}

/* ---- the KCB2 files on a small hand-made base ---- */

static void add_target(CharBase *b, const char *name, int kind, int param, const uint8_t *macro, const uint32_t *idx,
                       const KlyVec3 *d, uint32_t n) {
    uint32_t total = b->nt + b->nt_anatomy + b->nt_young;
    b->targets = kly_realloc(b->targets, sizeof(CharTarget) * (total + 1));
    CharTarget *t = &b->targets[total];
    memset(t, 0, sizeof *t);
    snprintf(t->name, sizeof t->name, "%s", name);
    t->param = (int16_t)param;
    t->side = param >= 0 ? 1 : 0;
    t->kind = (uint8_t)kind;
    t->at = param >= 0 ? 1.0f : 0.0f;
    for (int a = 0; a < MACRO_AXES; ++a) t->macro[a] = macro ? macro[a] : MACRO_ANY;
    t->deye = 0.001f;
    t->dj[J_HEAD] = kly_v3(0, 0.01f, 0);
    t->dl[L_CHIN] = kly_v3(0, -0.002f, 0.001f);
    if (kind == TK_CORRECTIVE) {
        t->drv_n = 2;
        t->drv[0] = 3, t->drv[1] = 17;
        t->drv_lo[0] = 0, t->drv_peak[0] = 0.5f, t->drv_hi[0] = 1;
        t->drv_lo[1] = 0, t->drv_peak[1] = 0, t->drv_hi[1] = 1;
    }
    if (kind == TK_EXPRESSION) t->jaw_rot = 0.2f, t->jaw_t = kly_v3(0, -0.001f, 0.002f);
    t->first = b->t_idx.len;
    for (uint32_t i = 0; i < n; ++i) {
        kly_vec_push(&b->t_idx, idx[i]);
        kly_vec_push(&b->t_d, d[i]);
    }
    t->count = n;
    if (TK_IS_ANATOMY(kind)) b->nt_anatomy++;
    else if (b->has_young) b->nt_young++;
    else b->nt++;
}

/* A cube (8 body vertices, mirrored in x) with two hidden helpers and a
 * few targets of every kind. */
static CharBase *small_base(void) {
    CharBase *b = KLY_NEW(CharBase);
    b->nv = 8, b->nh = 2, b->nf = 6;
    b->v0 = kly_alloc(sizeof(KlyVec3) * 10);
    for (int i = 0; i < 8; ++i)
        b->v0[i] = kly_v3(i & 1 ? 0.1f : -0.1f, i & 2 ? 0.2f : 0.0f, i & 4 ? 0.1f : -0.1f);
    b->v0[8] = kly_v3(0.05f, 0.1f, 0.12f);
    b->v0[9] = kly_v3(-0.05f, 0.1f, 0.12f);
    static const uint32_t q[24] = { 0, 2, 3, 1, 4, 5, 7, 6, 0, 1, 5, 4, 2, 6, 7, 3, 0, 4, 6, 2, 1, 3, 7, 5 };
    b->quads = kly_alloc(sizeof q);
    memcpy(b->quads, q, sizeof q);
    b->ftag = kly_calloc(6, sizeof(FaceTag));
    for (int f = 0; f < 6; ++f) b->ftag[f].part = (uint8_t)(f % G_COUNT), b->ftag[f].flags = (uint16_t)(f & 1 ? FL_SIDE_R : 0);
    b->mirror = kly_alloc(sizeof(uint32_t) * 8);
    for (uint32_t i = 0; i < 8; ++i) b->mirror[i] = i ^ 1;
    b->nr = 24;
    b->r_geo = kly_alloc(sizeof(uint32_t) * 24);
    b->r_uv = kly_alloc(sizeof(KlyVec2) * 24);
    b->corner_r = kly_alloc(sizeof(uint32_t) * 24);
    for (uint32_t i = 0; i < 24; ++i) {
        b->r_geo[i] = q[i];
        b->r_uv[i] = kly_v2((float)(i % 4) / 4.0f, (float)(i / 4) / 6.0f);
        b->corner_r[i] = i;
    }
    b->f_chart = kly_calloc(6, 1);
    b->f_chart[5] = 1;
    b->chart_count = 2;
    b->chart_rect = kly_alloc(sizeof(ChartRect) * 2);
    b->chart_rect[0] = (ChartRect){ 0, 0, 0.5f, 1 };
    b->chart_rect[1] = (ChartRect){ 0.5f, 0, 1, 1 };
    for (int j = 0; j < J_COUNT; ++j) b->j0[j] = kly_v3(0.001f * (float)j, 0.1f, 0), b->jt0[j] = kly_v3(0.001f * (float)j, 0.2f, 0);
    for (int l = 0; l < L_COUNT; ++l) b->l0[l] = kly_v3(0, 0.01f * (float)l, 0.1f);
    b->eye_r0 = 0.012f;
    b->sj = kly_calloc(10, sizeof(*b->sj));
    b->sw = kly_calloc(10, sizeof(*b->sw));
    for (int v = 0; v < 10; ++v) {
        b->sj[v][0] = J_HIPS, b->sw[v][0] = 0.75f;
        b->sj[v][1] = (uint16_t)(v & 1 ? J_UPLEG_L : J_UPLEG_R), b->sw[v][1] = 0.25f;
    }
    b->source_hash = 0x1234;
    /* a ring: round the first face (its far side) */
    static const uint32_t ring[4] = { 0, 2, 3, 1 };
    for (int k = 0; k < 4; ++k) kly_vec_push(&b->rings[RING_NECK].loop, ring[k]);
    kly_vec_push(&b->rings[RING_NECK].far, 0u);
    static const uint32_t i1[4] = { 1, 2, 3, 9 };
    static const KlyVec3 d1[4] = { { 0.01f, 0, 0 }, { 0, 0.02f, 0 }, { 0, 0, -0.03f }, { 1e-9f, 0, 0 } }; /* the last quantises to zero */
    static const uint32_t i2[3] = { 0, 5, 8 };
    static const KlyVec3 d2[3] = { { 0.001f, 0.002f, 0.003f }, { -0.004f, 0, 0 }, { 0, 0, 0.005f } };
    uint8_t m1[MACRO_AXES] = { 1, 2, 0, MACRO_ANY, MACRO_ANY, MACRO_ANY };
    uint8_t m2[MACRO_AXES] = { 0, 2, 1, 1, 2, 0 };
    uint8_t m3[MACRO_AXES] = { 1, 0, 2, 2, MACRO_ANY, MACRO_ANY };
    add_target(b, "shape+", TK_SHAPE, SP_nose_width, NULL, i1, d1, 4);
    add_target(b, "macro-a", TK_MACRO, -1, m1, i2, d2, 3);
    add_target(b, "expr", TK_EXPRESSION, -1, NULL, i2, d2, 3);
    add_target(b, "corr", TK_CORRECTIVE, -1, NULL, i1, d1, 3);
    add_target(b, "empty", TK_SHAPE, SP_chin_width, NULL, NULL, NULL, 0);
    add_target(b, "breast-a", TK_ANATOMY_MACRO, SP_chest_size, m2, i2, d2, 3);
    b->has_young = true;
    add_target(b, "macro-baby", TK_MACRO, -1, m3, i1, d1, 2);
    b->has_young = false;
    return b;
}

static void bytes_free(KlyCharBytes *c, KlyCharBytes *a, KlyCharBytes *y) {
    kly_vec_free(c);
    kly_vec_free(a);
    kly_vec_free(y);
}

static bool same_bytes(const KlyCharBytes *a, const KlyCharBytes *b) {
    return a->len == b->len && memcmp(a->data, b->data, a->len) == 0;
}

/* Loads all three files and saves them again: the same bytes. */
static void check_round_trip(const KlyCharBytes *core, const KlyCharBytes *anat, const KlyCharBytes *young, bool young_first) {
    CharBase *b = char_base2_load(core->data, core->len);
    KLY_REQUIRE(b);
    if (young_first) KLY_EXPECT(char_base2_load_extra(b, young->data, young->len));
    KLY_EXPECT(char_base2_load_extra(b, anat->data, anat->len));
    if (!young_first) KLY_EXPECT(char_base2_load_extra(b, young->data, young->len));
    KLY_EXPECT(b->has_anatomy && b->has_young);
    /* a second copy is refused */
    KLY_EXPECT(!char_base2_load_extra(b, anat->data, anat->len) && !char_base2_load_extra(b, young->data, young->len));
    KlyCharBytes c2 = { 0 }, a2 = { 0 }, y2 = { 0 };
    KLY_EXPECT(char_base2_save(b, &c2, &a2, &y2));
    KLY_EXPECT(same_bytes(core, &c2) && same_bytes(anat, &a2) && same_bytes(young, &y2));
    bytes_free(&c2, &a2, &y2);
    kly_char_base_free((KlyCharBase *)b);
}

/* Truncations, single-byte changes in the headers and fuzzed bytes:
 * every load fails cleanly or gives a valid base (and leaks nothing). */
static void check_corruption(const KlyCharBytes *core, const KlyCharBytes *anat, const KlyCharBytes *young, int fuzz_rounds) {
    for (uint32_t i = 0; i < 97; ++i) {
        size_t cut = (size_t)((uint64_t)core->len * i / 97);
        KLY_EXPECT(char_base2_load(core->data, cut) == NULL);
    }
    KLY_EXPECT(char_base2_load(NULL, 0) == NULL);
    uint8_t *buf = kly_alloc(core->len + 16);
    for (int at = 0; at < 16; ++at) {
        memcpy(buf, core->data, core->len);
        buf[at] ^= 0x40; /* magic, version, (source hash: not checked) */
        CharBase *b = char_base2_load(buf, core->len);
        KLY_EXPECT((b != NULL) == (at >= 8));
        if (b) kly_char_base_free((KlyCharBase *)b);
    }
    /* a TOPO count, an index past the vertices, a NaN position */
    memcpy(buf, core->data, core->len);
    buf[24] ^= 0xff;
    KLY_EXPECT(char_base2_load(buf, core->len) == NULL);
    memcpy(buf, core->data, core->len);
    uint32_t nv, nh, nf;
    memcpy(&nv, core->data + 24, 4), memcpy(&nh, core->data + 28, 4), memcpy(&nf, core->data + 32, 4);
    size_t quad0 = 36 + (size_t)(nv + nh) * 12;
    uint32_t big = nv;
    memcpy(buf + quad0, &big, 4);
    KLY_EXPECT(char_base2_load(buf, core->len) == NULL);
    memcpy(buf, core->data, core->len);
    uint32_t nan = 0x7fc00000u;
    memcpy(buf + 36, &nan, 4);
    KLY_EXPECT(char_base2_load(buf, core->len) == NULL);
    /* an unknown chunk is skipped; a known one out of order is not */
    memcpy(buf, core->data, 16);
    static const uint8_t extra[8] = { 'X', 'T', 'R', 'A', 0, 0, 0, 0 };
    memcpy(buf + 16, extra, 8);
    memcpy(buf + 24, core->data + 16, core->len - 16);
    CharBase *b = char_base2_load(buf, core->len + 8);
    KLY_EXPECT(b != NULL);
    /* (those are other bytes: the extra files belong to the original) */
    KLY_EXPECT(!b || !char_base2_load_extra(b, young->data, young->len));
    if (b) kly_char_base_free((KlyCharBase *)b);
    /* the extra files: their core's hash, truncations */
    b = char_base2_load(core->data, core->len);
    KLY_EXPECT(b != NULL);
    if (b) {
        KlyCharBytes a = { 0 };
        kly_vec_resize(&a, anat->len);
        memcpy(a.data, anat->data, anat->len);
        a.data[9] ^= 1; /* the core hash */
        KLY_EXPECT(!char_base2_load_extra(b, a.data, a.len));
        a.data[9] ^= 1;
        for (uint32_t i = 0; i < 31; ++i) KLY_EXPECT(!char_base2_load_extra(b, a.data, (size_t)((uint64_t)a.len * i / 31)));
        KLY_EXPECT(!b->has_anatomy && b->nt_anatomy == 0);
        kly_vec_free(&a);
        KLY_EXPECT(char_base2_load_extra(b, young->data, young->len));
        kly_char_base_free((KlyCharBase *)b);
    }
    memcpy(buf, core->data, 16);
    memcpy(buf + 16, core->data + 16, core->len - 16);
    /* swap the first two chunks */
    uint32_t s0;
    memcpy(&s0, core->data + 20, 4);
    size_t c1 = 16 + 8 + s0;
    uint32_t s1;
    memcpy(&s1, core->data + c1 + 4, 4);
    memcpy(buf + 16, core->data + c1, 8 + s1);
    memcpy(buf + 16 + 8 + s1, core->data + 16, 8 + s0);
    KLY_EXPECT(char_base2_load(buf, core->len) == NULL);
    kly_free(buf);
    /* fuzzed: never a crash or a leak */
    FuzzRng r = fuzz_rng(0xc4a5e);
    for (int it = 0; it < fuzz_rounds; ++it) {
        KlyStrBuf out = { 0 };
        const KlyCharBytes *src = it % 3 == 0 ? core : it % 3 == 1 ? anat : young;
        fuzz_mutate(&r, (const char *)src->data, src->len, &out);
        if (src == core) {
            CharBase *f = char_base2_load(out.data, out.len);
            if (f) kly_char_base_free((KlyCharBase *)f);
        } else {
            CharBase *f = char_base2_load(core->data, core->len);
            KLY_REQUIRE(f);
            (void)char_base2_load_extra(f, out.data, out.len);
            kly_char_base_free((KlyCharBase *)f);
        }
        kly_sb_free(&out);
    }
}

KLY_TEST(charbase_kcb2_round_trip_small) {
    CharBase *b = small_base();
    KlyCharBytes core = { 0 }, anat = { 0 }, young = { 0 };
    KLY_REQUIRE(char_base2_save(b, &core, &anat, &young));
    CharBase *l = char_base2_load(core.data, core.len);
    KLY_REQUIRE(l);
    KLY_EXPECT(l->nv == 8 && l->nh == 2 && l->nf == 6 && l->nr == 24 && l->nt == 5 && l->chart_count == 2);
    KLY_EXPECT(memcmp(l->v0, b->v0, sizeof(KlyVec3) * 10) == 0 && memcmp(l->quads, b->quads, 24 * 4) == 0);
    KLY_EXPECT(memcmp(l->sj, b->sj, sizeof(*b->sj) * 10) == 0 && memcmp(l->sw, b->sw, sizeof(*b->sw) * 10) == 0);
    KLY_EXPECT(memcmp(l->j0, b->j0, sizeof b->j0) == 0 && memcmp(l->l0, b->l0, sizeof b->l0) == 0 && l->eye_r0 == b->eye_r0);
    KLY_EXPECT(l->source_hash == 0x1234 && l->ftag[1].flags == FL_SIDE_R && l->f_chart[5] == 1);
    KLY_EXPECT(l->vf_start && l->vf_start[8] == 24 && l->rest0.joint[J_HEAD].x == b->j0[J_HEAD].x);
    KLY_EXPECT(l->rings[RING_NECK].loop.len == 4 && l->rings[RING_NECK].loop.data[1] == 2 && l->rings[RING_NECK].far.len == 1);
    KLY_EXPECT(l->rings[RING_WAIST].loop.len == 0 && l->loops[CUT_ARM_L_ROOT].len == 0);
    /* targets: fields as written, deltas within half a quantum, the
     * vertex whose delta quantises to zero dropped */
    const CharTarget *t = &l->targets[0];
    KLY_EXPECT(strcmp(t->name, "shape+") == 0 && t->param == SP_nose_width && t->side == 1 && t->kind == TK_SHAPE);
    KLY_EXPECT(t->count == 3 && l->t_idx.data[t->first + 2] == 3);
    KLY_EXPECT(fabsf(l->t_d.data[t->first + 1].y - 0.02f) <= ldexpf(1.0f, -char_quant_k(&b->t_d.data[0], 4) - 1));
    KLY_EXPECT(t->dj[J_HEAD].y == 0.01f && t->dl[L_CHIN].z == 0.001f && t->deye == 0.001f);
    t = &l->targets[1];
    KLY_EXPECT(t->kind == TK_MACRO && t->macro[0] == 1 && t->macro[2] == 0 && t->macro[3] == MACRO_ANY && t->param == -1);
    KLY_EXPECT(l->targets[2].jaw_rot == 0.2f && l->targets[2].jaw_t.z == 0.002f);
    t = &l->targets[3];
    KLY_EXPECT(t->kind == TK_CORRECTIVE && t->drv_n == 2 && t->drv[1] == 17 && t->drv_peak[0] == 0.5f);
    KLY_EXPECT(l->targets[4].count == 0);
    /* the extras, in either order, keep core | anatomy | young */
    KLY_EXPECT(char_base2_load_extra(l, young.data, young.len) && l->nt_young == 1);
    KLY_EXPECT(char_base2_load_extra(l, anat.data, anat.len) && l->nt_anatomy == 1);
    KLY_EXPECT(strcmp(l->targets[5].name, "breast-a") == 0 && strcmp(l->targets[6].name, "macro-baby") == 0);
    KLY_EXPECT(l->targets[5].macro[MACRO_FIRMNESS] == 0 && l->targets[6].count == 2);
    kly_char_base_free((KlyCharBase *)l);
    check_round_trip(&core, &anat, &young, false);
    check_round_trip(&core, &anat, &young, true);
    /* the same base, the same bytes */
    KlyCharBytes c2 = { 0 }, a2 = { 0 }, y2 = { 0 };
    KLY_EXPECT(char_base2_save(b, &c2, &a2, &y2) && same_bytes(&core, &c2) && same_bytes(&anat, &a2) && same_bytes(&young, &y2));
    bytes_free(&c2, &a2, &y2);
    /* a base the format can't hold is refused */
    b->t_d.data[0].x = 1e9f;
    KLY_EXPECT(!char_base2_save(b, &c2, NULL, NULL));
    bytes_free(&c2, &a2, &y2);
    kly_char_base_free((KlyCharBase *)b);
    bytes_free(&core, &anat, &young);
}

KLY_TEST(charbase_kcb2_rejects_corruption_small) {
    CharBase *b = small_base();
    KlyCharBytes core = { 0 }, anat = { 0 }, young = { 0 };
    KLY_REQUIRE(char_base2_save(b, &core, &anat, &young));
    check_corruption(&core, &anat, &young, 3000);
    /* a wrong mirror, unsorted weights, a weight sum off one, a bad chart */
    CharBase *x = small_base();
    x->mirror[0] = 2;
    KlyCharBytes c2 = { 0 };
    KLY_EXPECT(char_base2_save(x, &c2, NULL, NULL) && char_base2_load(c2.data, c2.len) == NULL);
    x->mirror[0] = 1;
    x->sw[3][0] = 0.25f, x->sw[3][1] = 0.75f;
    KLY_EXPECT(char_base2_save(x, &c2, NULL, NULL) && char_base2_load(c2.data, c2.len) == NULL);
    x->sw[3][0] = 0.7f, x->sw[3][1] = 0.2f;
    KLY_EXPECT(char_base2_save(x, &c2, NULL, NULL) && char_base2_load(c2.data, c2.len) == NULL);
    x->sw[3][0] = 0.75f, x->sw[3][1] = 0.25f;
    x->f_chart[0] = 2;
    KLY_EXPECT(char_base2_save(x, &c2, NULL, NULL) && char_base2_load(c2.data, c2.len) == NULL);
    x->f_chart[0] = 0;
    x->targets[1].macro[MACRO_AGE] = 4;
    KLY_EXPECT(char_base2_save(x, &c2, NULL, NULL) && char_base2_load(c2.data, c2.len) == NULL);
    x->targets[1].macro[MACRO_AGE] = 2;
    x->targets[0].macro[MACRO_AGE] = 2; /* a shape target can't be a corner */
    KLY_EXPECT(char_base2_save(x, &c2, NULL, NULL) && char_base2_load(c2.data, c2.len) == NULL);
    x->targets[0].macro[MACRO_AGE] = MACRO_ANY;
    x->targets[0].kind = TK_ANATOMY_SHAPE; /* an anatomy kind in the core */
    KLY_EXPECT(char_base2_save(x, &c2, NULL, NULL) && char_base2_load(c2.data, c2.len) == NULL);
    x->targets[0].kind = TK_SHAPE;
    KLY_EXPECT(char_base2_save(x, &c2, NULL, NULL));
    CharBase *ok = char_base2_load(c2.data, c2.len);
    KLY_EXPECT(ok != NULL);
    if (ok) kly_char_base_free((KlyCharBase *)ok);
    kly_vec_free(&c2);
    kly_char_base_free((KlyCharBase *)x);
    kly_char_base_free((KlyCharBase *)b);
    bytes_free(&core, &anat, &young);
}

/* The MakeHuman vertex map (MHMAP): written when the base has one, read
 * back the same, covered by the core's hash; a map naming a vertex twice
 * or past the helpers is refused; a base without one reads without. */
KLY_TEST(charbase_kcb2_mhmap_small) {
    CharBase *b = small_base();
    KlyCharBytes plain = { 0 }, core = { 0 };
    KLY_REQUIRE(char_base2_save(b, &plain, NULL, NULL));
    CharBase *l = char_base2_load(plain.data, plain.len);
    KLY_REQUIRE(l);
    KLY_EXPECT(l->mh_map == NULL && l->mh_no == 0);
    uint64_t plain_hash = l->hash;
    kly_char_base_free((KlyCharBase *)l);
    static const int32_t map[13] = { 0, 1, -1, 2, 3, 4, 5, -1, 6, 7, 8, 9, -1 };
    b->mh_no = 13;
    b->mh_map = kly_alloc(sizeof map);
    memcpy(b->mh_map, map, sizeof map);
    KLY_REQUIRE(char_base2_save(b, &core, NULL, NULL));
    l = char_base2_load(core.data, core.len);
    KLY_REQUIRE(l);
    KLY_EXPECT(l->mh_no == 13 && l->mh_map && memcmp(l->mh_map, map, sizeof map) == 0);
    KLY_EXPECT(l->hash != plain_hash);
    /* saved again: the same bytes */
    KlyCharBytes again = { 0 };
    KLY_EXPECT(char_base2_save(l, &again, NULL, NULL) && same_bytes(&core, &again));
    kly_vec_free(&again);
    kly_char_base_free((KlyCharBase *)l);
    /* refused: a vertex named twice, one past the helpers, one below -1 */
    static const int32_t bad[3] = { 2, 10, -2 };
    for (int k = 0; k < 3; ++k) {
        b->mh_map[4] = bad[k];
        KlyCharBytes x = { 0 };
        KLY_EXPECT(char_base2_save(b, &x, NULL, NULL) && char_base2_load(x.data, x.len) == NULL);
        kly_vec_free(&x);
    }
    kly_char_base_free((KlyCharBase *)b);
    kly_vec_free(&plain);
    kly_vec_free(&core);
}

/* ---- the MakeHuman base ---- */

KLY_TEST(charbase_mh_reindex) {
    NEED_MH(s);
    const MhBuild *mb = &s->build;
    const CharBase *b = mb->base;
    KLY_EXPECT(b->nv == 13380 && b->nh == 4778 && b->nf == 13378);
    int32_t body = mh_obj_group(&mb->obj, "body");
    uint32_t joints = 0;
    for (uint32_t v = 0; v < mb->obj.nv; ++v) {
        const char *g = mb->obj.gname[mb->obj.vgroup[v]];
        if (mb->obj.vgroup[v] == body) KLY_EXPECT(mb->map[v] >= 0 && (uint32_t)mb->map[v] < b->nv);
        else if (strncmp(g, "helper-", 7) == 0) KLY_EXPECT(mb->map[v] >= (int32_t)b->nv && mb->map[v] < (int32_t)(b->nv + b->nh));
        else {
            KLY_EXPECT(mb->map[v] == -1 && strncmp(g, "joint-", 6) == 0);
            joints++;
        }
    }
    KLY_EXPECT(joints == 1000);
    /* ascending within each part, and the base's positions the re-posed ones */
    int32_t last = -1;
    for (uint32_t v = 0; v < mb->obj.nv; ++v)
        if (mb->map[v] >= 0 && mb->map[v] < (int32_t)b->nv) {
            KLY_EXPECT(mb->map[v] > last);
            last = mb->map[v];
        }
    for (uint32_t v = 0; v < mb->obj.nv; ++v)
        if (mb->map[v] >= 0) KLY_EXPECT(memcmp(&b->v0[mb->map[v]], &mb->opos[v], sizeof(KlyVec3)) == 0);
    /* on the ground, about 1.67 m tall, facing +Z (the toes in front of the heels) */
    float ymin = 1e9f, ymax = -1e9f;
    for (uint32_t v = 0; v < b->nv; ++v) ymin = fminf(ymin, b->v0[v].y), ymax = fmaxf(ymax, b->v0[v].y);
    KLY_EXPECT(ymin == 0.0f && ymax > 1.6f && ymax < 1.75f);
    KLY_EXPECT(b->l0[L_TOETIP_L].z > b->l0[L_HEEL_L].z + 0.15f && b->l0[L_NOSE_TIP].z > b->l0[L_HEAD_BACK].z);
    KLY_EXPECT(b->j0[J_ARM_L].x > 0.1f); /* +X is the left */
}

KLY_TEST(charbase_mh_mirror) {
    NEED_MH(s);
    const MhBuild *mb = &s->build;
    const CharBase *b = mb->base;
    uint32_t self = 0;
    for (uint32_t v = 0; v < b->nv; ++v) {
        uint32_t m = b->mirror[v];
        KLY_REQUIRE(m < b->nv);
        KLY_EXPECT(b->mirror[m] == v);
        KLY_EXPECT(b->v0[m].x == -b->v0[v].x && b->v0[m].y == b->v0[v].y && b->v0[m].z == b->v0[v].z);
        if (m == v) {
            KLY_EXPECT(b->v0[v].x == 0);
            self++;
        }
    }
    KLY_EXPECT(self > 100);
    /* the helpers mirror too (through the original numbering) */
    for (uint32_t v = 0; v < mb->obj.nv; ++v) {
        if (mb->map[v] < (int32_t)b->nv) continue;
        uint32_t m = mb->omirror[v];
        KLY_REQUIRE(m != UINT32_MAX && mb->map[m] >= (int32_t)b->nv);
        KlyVec3 p = mb->opos[v], q = mb->opos[m];
        KLY_EXPECT(q.x == -p.x && q.y == p.y && q.z == p.z);
    }
    /* the skeleton and the landmarks */
    for (int j = 0; j < J_COUNT; ++j) {
        int m = char_joint_mirror(j);
        KLY_EXPECT(b->j0[m].x == -b->j0[j].x && b->j0[m].y == b->j0[j].y && b->j0[m].z == b->j0[j].z);
        KLY_EXPECT(b->jt0[m].x == -b->jt0[j].x && b->jt0[m].y == b->jt0[j].y && b->jt0[m].z == b->jt0[j].z);
    }
    static const int lm[][2] = { { L_EAR_L, L_EAR_R }, { L_MOUTH_L, L_MOUTH_R }, { L_JAW_L, L_JAW_R }, { L_HEEL_L, L_HEEL_R },
                                 { L_NIPPLE_L, L_NIPPLE_R }, { L_TOETIP_L, L_TOETIP_R }, { L_FINGERTIP_L, L_FINGERTIP_R } };
    for (size_t i = 0; i < sizeof lm / sizeof lm[0]; ++i) {
        KlyVec3 l = b->l0[lm[i][0]], r = b->l0[lm[i][1]];
        KLY_EXPECT(l.x > 0 && r.x == -l.x && r.y == l.y && r.z == l.z);
    }
    static const int mid[] = { L_HEAD_TOP, L_HEAD_CENTER, L_HEAD_BACK, L_CHIN, L_MOUTH, L_NOSE_TIP, L_NOSE_BRIDGE, L_BROW, L_PUBIS };
    for (size_t i = 0; i < sizeof mid / sizeof mid[0]; ++i) KLY_EXPECT(b->l0[mid[i]].x == 0);
}

KLY_TEST(charbase_mh_weights) {
    NEED_MH(s);
    const CharBase *b = s->build.base;
    const MhBuild *mb = &s->build;
    uint32_t nvh = b->nv + b->nh;
    uint32_t *mir = kly_alloc(sizeof(uint32_t) * nvh);
    for (uint32_t v = 0; v < mb->obj.nv; ++v)
        if (mb->map[v] >= 0) mir[mb->map[v]] = (uint32_t)mb->map[mb->omirror[v]];
    uint32_t used[J_COUNT] = { 0 };
    for (uint32_t v = 0; v < nvh; ++v) {
        float sum = 0;
        for (int k = 0; k < 4; ++k) {
            KLY_EXPECT(b->sj[v][k] < J_COUNT && b->sw[v][k] >= 0 && b->sw[v][k] <= 1);
            if (k) KLY_EXPECT(b->sw[v][k] <= b->sw[v][k - 1]);
            if (b->sw[v][k] > 0) used[b->sj[v][k]]++;
            sum += b->sw[v][k];
        }
        KLY_EXPECT(fabsf(sum - 1.0f) < 1e-5f);
        uint32_t m = mir[v];
        if (m != v) {
            for (int k = 0; k < 4; ++k)
                KLY_EXPECT(b->sw[m][k] == b->sw[v][k] && (b->sw[v][k] == 0 || b->sj[m][k] == (uint16_t)char_joint_mirror(b->sj[v][k])));
        } else {
            /* a mid-plane vertex: its set is its own mirror image */
            for (int k = 0; k < 4; ++k) {
                if (b->sw[v][k] == 0) continue;
                bool found = false;
                for (int q = 0; q < 4; ++q)
                    if (b->sj[v][q] == (uint16_t)char_joint_mirror(b->sj[v][k]) && b->sw[v][q] == b->sw[v][k]) found = true;
                KLY_EXPECT(found);
            }
        }
    }
    kly_free(mir);
    /* every joint takes some skin but the root and the forearms (whose
     * weight the twist bones take whole) */
    static const int none[] = { J_ROOT, J_FOREARM_L, J_FOREARM_R };
    for (int j = 0; j < J_COUNT; ++j) {
        bool skip = false;
        for (size_t i = 0; i < sizeof none / sizeof none[0]; ++i) skip |= none[i] == j;
        if (!skip && !used[j]) kly_test_fail(__FILE__, __LINE__, "joint %s weights no vertex", char_joint_names[j]);
    }
    /* the twist bones share the limbs: no forearm weight is left on the
     * forearm itself */
    KLY_EXPECT(used[J_FOREARM_L] == 0 && used[J_FOREARM_TWIST_L] > 0 && used[J_ELBOW_TWIST_L] > 0);
    /* faces: groups by their weights, each side of the body tagged (the
     * chest is part of G_TORSO on this base) */
    uint32_t groups[G_COUNT] = { 0 };
    for (uint32_t f = 0; f < b->nf; ++f) {
        KLY_EXPECT(b->ftag[f].part < G_COUNT);
        groups[b->ftag[f].part]++;
    }
    static const int want[] = { G_TORSO, G_NECK, G_HEAD, G_ARM_L, G_HAND_L, G_THUMB_L, G_INDEX_L, G_PINKY_L, G_LEG_R, G_FOOT_R };
    for (size_t i = 0; i < sizeof want / sizeof want[0]; ++i) KLY_EXPECT(groups[want[i]] > 0);
}

static void cube_box(const MhBuild *mb, const char *list, bool right, KlyVec3 *lo, KlyVec3 *hi) {
    *lo = kly_v3(1e9f, 1e9f, 1e9f), *hi = kly_v3(-1e9f, -1e9f, -1e9f);
    char buf[160];
    snprintf(buf, sizeof buf, "%s", list);
    for (char *tok = strtok(buf, "|"); tok; tok = strtok(NULL, "|")) {
        char g[80];
        snprintf(g, sizeof g, "joint-%s", tok);
        if (right) g[6] = 'r';
        int32_t gi = mh_obj_group(&mb->obj, g);
        KLY_EXPECT(gi >= 0);
        for (uint32_t v = 0; v < mb->obj.nv; ++v) {
            if (mb->obj.vgroup[v] != gi) continue;
            KlyVec3 p = mb->opos[v];
            *lo = kly_v3(fminf(lo->x, p.x), fminf(lo->y, p.y), fminf(lo->z, p.z));
            *hi = kly_v3(fmaxf(hi->x, p.x), fmaxf(hi->y, p.y), fmaxf(hi->z, p.z));
        }
    }
}

KLY_TEST(charbase_mh_joints_in_cubes) {
    NEED_MH(s);
    const MhBuild *mb = &s->build;
    const CharBase *b = mb->base;
    const float eps = 1e-6f;
    for (uint32_t i = 0; i < mh_joint_def_count; ++i) {
        const MhJointDef *d = &mh_joint_defs[i];
        if (!d->head[0]) {
            KLY_EXPECT(b->j0[d->j].x == 0 && b->j0[d->j].y == 0 && b->j0[d->j].z == 0);
            continue;
        }
        int m = char_joint_mirror(d->j);
        for (int side = 0; side < (m != d->j ? 2 : 1); ++side) {
            KlyVec3 lo, hi, p = b->j0[side ? m : d->j];
            cube_box(mb, d->head, side == 1, &lo, &hi);
            bool in = p.x >= lo.x - eps && p.x <= hi.x + eps && p.y >= lo.y - eps && p.y <= hi.y + eps && p.z >= lo.z - eps &&
                      p.z <= hi.z + eps;
            if (!in) kly_test_fail(__FILE__, __LINE__, "joint %s outside its cubes", char_joint_names[side ? m : d->j]);
            /* the cubes are small: a joint is a point, not a region */
            KLY_EXPECT(hi.y - lo.y < 0.05f);
        }
    }
    /* the arms re-posed to 45 degrees below horizontal (from about 50) */
    KLY_EXPECT(mb->arm_angle > 48.0f * KLY_DEG2RAD && mb->arm_angle < 53.0f * KLY_DEG2RAD);
    KlyVec3 a = kly_v3_sub(b->j0[J_FOREARM_L], b->j0[J_ARM_L]);
    float ang = atan2f(-a.y, a.x);
    KLY_EXPECT(fabsf(ang - 45.0f * KLY_DEG2RAD) < 0.05f * KLY_DEG2RAD);
    /* the forearm and hand turned with it: the elbow, wrist and fingertip
     * all below and outside the shoulder, in order */
    KLY_EXPECT(b->j0[J_HAND_L].x > b->j0[J_FOREARM_L].x && b->j0[J_HAND_L].y < b->j0[J_FOREARM_L].y);
    KLY_EXPECT(b->l0[L_FINGERTIP_L].y < b->j0[J_HAND_L].y);
    /* up the spine, the head above, the legs below */
    static const int up[] = { J_HIPS, J_SPINE, J_SPINE1, J_SPINE2, J_NECK, J_HEAD };
    for (size_t i = 1; i < sizeof up / sizeof up[0]; ++i) KLY_EXPECT(b->j0[up[i]].y > b->j0[up[i - 1]].y + 0.02f);
    KLY_EXPECT(b->j0[J_UPLEG_L].y > b->j0[J_LEG_L].y && b->j0[J_LEG_L].y > b->j0[J_FOOT_L].y && b->j0[J_FOOT_L].y > b->j0[J_TOE_L].y);
    /* twist bones on their limbs, at the procedural skeleton's fractions */
    KLY_EXPECT(memcmp(&b->j0[J_ARM_TWIST_L], &b->j0[J_ARM_L], sizeof(KlyVec3)) == 0);
    KLY_EXPECT(memcmp(&b->j0[J_ELBOW_TWIST_L], &b->j0[J_FOREARM_L], sizeof(KlyVec3)) == 0);
    KlyVec3 h = kly_v3_lerp(b->j0[J_UPLEG_L], b->j0[J_LEG_L], 0.5f);
    KLY_EXPECT(memcmp(&b->jt0[J_UPLEG_TWIST_L], &h, sizeof h) == 0);
    /* an eyeball of about 1.5 cm */
    KLY_EXPECT(b->eye_r0 > 0.012f && b->eye_r0 < 0.018f);
    /* landmarks where they belong */
    KLY_EXPECT(b->l0[L_HEAD_TOP].y > b->l0[L_BROW].y && b->l0[L_BROW].y > b->l0[L_NOSE_TIP].y);
    KLY_EXPECT(b->l0[L_NOSE_TIP].y > b->l0[L_MOUTH].y && b->l0[L_MOUTH].y > b->l0[L_CHIN].y);
    KLY_EXPECT(b->l0[L_NOSE_TIP].z > b->l0[L_NOSE_BRIDGE].z && b->l0[L_HEAD_CENTER].z < b->l0[L_BROW].z);
    KLY_EXPECT(b->l0[L_HEEL_L].y < 0.05f && b->l0[L_TOETIP_L].y < 0.05f && b->l0[L_PUBIS].y < b->j0[J_HIPS].y);
    KLY_EXPECT(b->l0[L_MOUTH_L].x > 0.015f && b->l0[L_MOUTH_L].x < 0.04f && fabsf(b->l0[L_MOUTH_L].y - b->l0[L_MOUTH].y) < 0.005f);
    KLY_EXPECT(b->l0[L_EAR_L].x > 0.06f && b->l0[L_JAW_L].y < b->l0[L_EAR_L].y);
}

/* Each loaded delta within half its target's quantum of the builder's. */
static void check_deltas(const CharBase *src, const CharBase *l, uint32_t first, uint32_t n) {
    for (uint32_t ti = first; ti < first + n; ++ti) {
        const CharTarget *a = &src->targets[ti], *b = &l->targets[ti];
        KLY_EXPECT(strcmp(a->name, b->name) == 0 && a->kind == b->kind && a->param == b->param && memcmp(a->macro, b->macro, 6) == 0);
        KLY_EXPECT(memcmp(a->dj, b->dj, sizeof a->dj) == 0 && memcmp(a->dl, b->dl, sizeof a->dl) == 0 && a->deye == b->deye);
        float half = ldexpf(1.0f, -char_quant_k(&src->t_d.data[a->first], a->count) - 1) * 1.0001f;
        uint32_t j = 0;
        for (uint32_t i = 0; i < a->count; ++i) {
            uint32_t v = src->t_idx.data[a->first + i];
            KlyVec3 d = src->t_d.data[a->first + i], got = kly_v3(0, 0, 0);
            while (j < b->count && l->t_idx.data[b->first + j] < v) j++;
            if (j < b->count && l->t_idx.data[b->first + j] == v) got = l->t_d.data[b->first + j];
            if (fabsf(got.x - d.x) > half || fabsf(got.y - d.y) > half || fabsf(got.z - d.z) > half) {
                kly_test_fail(__FILE__, __LINE__, "target %s: vertex %u off by more than half a quantum", a->name, v);
                return;
            }
        }
    }
}

KLY_TEST_SLOW(charbase_mh_round_trip) {
    NEED_MH(s);
    check_round_trip(&s->core, &s->anat, &s->young, false);
    CharBase *l = char_base2_load(s->core.data, s->core.len);
    KLY_REQUIRE(l);
    KLY_REQUIRE(char_base2_load_extra(l, s->anat.data, s->anat.len) && char_base2_load_extra(l, s->young.data, s->young.len));
    const CharBase *b = s->build.base;
    uint32_t nvh = b->nv + b->nh;
    KLY_EXPECT(l->nv == b->nv && l->nh == b->nh && l->nf == b->nf && l->nr == b->nr);
    KLY_EXPECT(l->nt == b->nt && l->nt_anatomy == b->nt_anatomy && l->nt_young == b->nt_young);
    KLY_EXPECT(memcmp(l->v0, b->v0, sizeof(KlyVec3) * nvh) == 0 && memcmp(l->quads, b->quads, 16 * (size_t)b->nf) == 0);
    KLY_EXPECT(memcmp(l->sw, b->sw, sizeof(*b->sw) * nvh) == 0 && memcmp(l->sj, b->sj, sizeof(*b->sj) * nvh) == 0);
    KLY_EXPECT(memcmp(l->j0, b->j0, sizeof b->j0) == 0 && memcmp(l->jt0, b->jt0, sizeof b->jt0) == 0);
    KLY_EXPECT(memcmp(l->mirror, b->mirror, 4 * (size_t)b->nv) == 0 && memcmp(l->r_uv, b->r_uv, sizeof(KlyVec2) * b->nr) == 0);
    KLY_EXPECT(l->source_hash == b->source_hash);
    check_deltas(b, l, 0, b->nt + b->nt_anatomy + b->nt_young);
    kly_char_base_free((KlyCharBase *)l);
}

KLY_TEST_SLOW(charbase_mh_rejects_corruption) {
    NEED_MH(s);
    check_corruption(&s->core, &s->anat, &s->young, 150);
}

KLY_TEST(charbase_mh_size_budget) {
    NEED_MH(s);
    kly_log_info("KCB2 sizes: core %u, anatomy %u, young %u bytes", s->core.len, s->anat.len, s->young.len);
    KLY_EXPECT(s->core.len <= 16u << 20);
    KLY_EXPECT(s->anat.len <= 3u << 20);
    KLY_EXPECT(s->young.len <= 4u << 20);
}

KLY_TEST(charbase_mh_targets) {
    NEED_MH(s);
    const CharBase *b = s->build.base;
    uint32_t n = b->nt + b->nt_anatomy + b->nt_young;
    uint32_t macro = 0, folded = 0, shape = 0, breast = 0, baby = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const CharTarget *t = &b->targets[i];
        bool core = i < b->nt, anat = !core && i < b->nt + b->nt_anatomy, young = !core && !anat;
        for (int j = 0; j < J_COUNT; ++j) KLY_EXPECT(isfinite(t->dj[j].x) && isfinite(t->dj[j].y) && isfinite(t->dj[j].z));
        if (t->kind == TK_MACRO) {
            /* "macro-<gender>-<age>[-m<muscle>-w<weight>]": the folded
             * corners vary with gender and age alone */
            KLY_EXPECT(strncmp(t->name, "macro-", 6) == 0 && t->param == -1 && !anat);
            KLY_EXPECT(t->macro[MACRO_GENDER] < 2 && t->macro[MACRO_AGE] < 4);
            KLY_EXPECT((t->macro[MACRO_AGE] == MACRO_AGE_BABY) == young);
            KLY_EXPECT(t->macro[MACRO_CUP] == MACRO_ANY && t->macro[MACRO_FIRMNESS] == MACRO_ANY);
            bool f = t->macro[MACRO_MUSCLE] == MACRO_ANY;
            KLY_EXPECT(f == (t->macro[MACRO_WEIGHT] == MACRO_ANY));
            if (young) baby++;
            else if (f) folded++;
            else macro++;
        } else if (t->kind == TK_ANATOMY_MACRO) {
            KLY_EXPECT(anat && strncmp(t->name, "breast-", 7) == 0 && t->macro[MACRO_GENDER] == MACRO_GENDER_FEMALE);
            for (int a = 0; a < MACRO_AXES; ++a) KLY_EXPECT(t->macro[a] < char_macro_corner_count(a));
            KLY_EXPECT(!(t->macro[MACRO_CUP] == MACRO_LEVEL_AVG && t->macro[MACRO_FIRMNESS] == MACRO_LEVEL_AVG));
            breast++;
        } else if (t->kind == TK_EXPRESSION) {
            KLY_EXPECT(core && t->param == -1 && kly_char_expression_find(t->name) >= 0); /* charbase_mh_face_units */
        } else if (t->kind == TK_CORRECTIVE) {
            KLY_EXPECT(core && t->param == -1 && t->drv_n >= 1 && t->drv_n <= 2); /* charbase_mh_expression_correctives */
        } else {
            KLY_EXPECT(t->kind == TK_SHAPE && core && t->param >= 0 && t->param < SP_COUNT);
            char want[48];
            snprintf(want, sizeof want, "%s%c", char_shape_param_id(t->param), t->side > 0 ? '+' : '-');
            KLY_EXPECT(strcmp(t->name, want) == 0);
            float lo, hi;
            char_shape_param_range(t->param, &lo, &hi);
            KLY_EXPECT(t->at == (t->side > 0 ? hi : lo));
            KLY_EXPECT(t->count > 0);
            shape++;
        }
    }
    KLY_EXPECT(macro == 54 && folded == 6 && baby == 20 && breast == 216);
    KLY_EXPECT(shape > 70);
    /* the macro sliders and height are not shape targets */
    static const int none[] = { SP_presentation, SP_height, SP_age, SP_muscle, SP_fat };
    for (uint32_t i = 0; i < n; ++i)
        for (size_t k = 0; k < sizeof none / sizeof none[0]; ++k) KLY_EXPECT(b->targets[i].param != none[k] || b->targets[i].kind == TK_ANATOMY_MACRO);
    /* a symmetric pair of targets moves the body symmetrically: the eyes'
     * spacing moves the eyeball joints apart */
    for (uint32_t i = 0; i < b->nt; ++i) {
        const CharTarget *t = &b->targets[i];
        if (t->param != SP_eye_spacing || t->side != 1) continue;
        KLY_EXPECT(t->dj[J_EYE_L].x > 0.0005f && t->dj[J_EYE_R].x < -0.0005f);
        KLY_EXPECT(fabsf(t->dj[J_EYE_L].x + t->dj[J_EYE_R].x) < 1e-4f);
    }
    /* the leg length moves the knees (joints follow their cubes) */
    for (uint32_t i = 0; i < b->nt; ++i) {
        const CharTarget *t = &b->targets[i];
        if (t->param == SP_leg_length && t->side == 1) KLY_EXPECT(fabsf(t->dj[J_LEG_L].y - t->dj[J_FOOT_L].y) > 0.002f);
    }
}

static void copy_bytes(KlyCharBytes *dst, const KlyCharBytes *src) {
    kly_vec_resize(dst, src->len);
    memcpy(dst->data, src->data, src->len);
}

/* The base built twice gives the same bytes: in this process (the
 * shared build's, with the bend fit table fitted as klyto-charbase fits
 * it, against a second build's), and klyto-charbase's from the build. */
KLY_TEST_SLOW(charbase_mh_deterministic) {
    NEED_MH(s);
    char err[512] = "";
    KlyCharBytes fc = { 0 }, fa = { 0 }, fy = { 0 };
    copy_bytes(&fc, &s->core);
    copy_bytes(&fa, &s->anat);
    copy_bytes(&fy, &s->young);
    KLY_REQUIRE(mh_build_fit(&fc, &fa, &fy, err, sizeof err));
    /* a second build in this process */
    MhBuildDesc d = mh_desc();
    KlyCharBytes core = { 0 }, anat = { 0 }, young = { 0 };
    KLY_REQUIRE(mh_build_files(&d, &core, &anat, &young, err, sizeof err));
    KLY_EXPECT(same_bytes(&core, &fc) && same_bytes(&anat, &fa) && same_bytes(&young, &fy));
    bytes_free(&core, &anat, &young);
    /* and klyto-charbase's, from the build (another process and build mode) */
    const char *dir = env_dir("KLY_TEST_CHAR_BASE");
    const KlyCharBytes *mine[3] = { &fc, &fa, &fy };
    for (int i = 0; dir && i < 3; ++i) {
        char path[700];
        snprintf(path, sizeof path, "%s/%s", dir, kly_char_base_file_names[i]);
        size_t n = 0;
        char *data = kly_fs_read(path, &n);
        KLY_EXPECT(data != NULL);
        if (!data) continue;
        if (n != mine[i]->len || memcmp(data, mine[i]->data, n) != 0)
            kly_test_fail(__FILE__, __LINE__, "%s differs from this process's build", kly_char_base_file_names[i]);
        kly_free(data);
    }
    bytes_free(&fc, &fa, &fy);
}

/* ---- the face variation sliders (face_pca.c) ---- */

/* Target t's deltas densely over the body and helper vertices. */
static KlyVec3 *dense_target(const CharBase *b, const CharTarget *t) {
    KlyVec3 *d = kly_calloc((size_t)b->nv + b->nh + 1, sizeof(KlyVec3));
    for (uint32_t i = 0; i < t->count; ++i) d[b->t_idx.data[t->first + i]] = b->t_d.data[t->first + i];
    return d;
}

static const CharTarget *find_shape(const CharBase *b, int sp, int side) {
    for (uint32_t i = 0; i < b->nt; ++i)
        if (b->targets[i].kind == TK_SHAPE && b->targets[i].param == sp && b->targets[i].side == side) return &b->targets[i];
    return NULL;
}

typedef struct EdgeQuad {
    uint64_t edge;
    uint32_t face;
} EdgeQuad;

static int cmp_edge_quad(const void *a, const void *b) {
    const EdgeQuad *x = a, *y = b;
    if (x->edge != y->edge) return x->edge < y->edge ? -1 : 1;
    return x->face < y->face ? -1 : x->face > y->face;
}

/* Adjacent quads wholly in the head (above 6 cm under the chin): pairs of
 * face indices sharing an edge. */
static U32Vec head_quad_pairs(const CharBase *b) {
    KlyVec(EdgeQuad) e = { 0 };
    float low = b->l0[L_CHIN].y - 0.06f;
    for (uint32_t f = 0; f < b->nf; ++f) {
        const uint32_t *q = &b->quads[4 * (size_t)f];
        bool in = true;
        for (int c = 0; c < 4; ++c) in = in && b->v0[q[c]].y > low;
        if (!in) continue;
        for (int c = 0; c < 4; ++c) {
            uint32_t u = q[c], v = q[(c + 1) & 3];
            if (u == v) continue;
            EdgeQuad x = { ((uint64_t)(u < v ? u : v) << 32) | (u < v ? v : u), f };
            kly_vec_push(&e, x);
        }
    }
    if (e.len) qsort(e.data, e.len, sizeof(EdgeQuad), cmp_edge_quad);
    U32Vec pairs = { 0 };
    for (uint32_t i = 0; i < e.len;) {
        uint32_t j = i;
        while (j < e.len && e.data[j].edge == e.data[i].edge) ++j;
        if (j - i == 2) {
            kly_vec_push(&pairs, e.data[i].face);
            kly_vec_push(&pairs, e.data[i + 1].face);
        }
        i = j;
    }
    kly_vec_free(&e);
    return pairs;
}

/* Quad f's unit normal at v0 + d (d may be NULL): Newell's sum. */
static void quad_normal(const CharBase *b, uint32_t f, const KlyVec3 *d, double n[3]) {
    const uint32_t *q = &b->quads[4 * (size_t)f];
    n[0] = n[1] = n[2] = 0;
    for (int c = 0; c < 4; ++c) {
        uint32_t u = q[c], v = q[(c + 1) & 3];
        double pu[3] = { b->v0[u].x, b->v0[u].y, b->v0[u].z }, pv[3] = { b->v0[v].x, b->v0[v].y, b->v0[v].z };
        if (d) pu[0] += d[u].x, pu[1] += d[u].y, pu[2] += d[u].z, pv[0] += d[v].x, pv[1] += d[v].y, pv[2] += d[v].z;
        n[0] += (pu[1] - pv[1]) * (pu[2] + pv[2]);
        n[1] += (pu[2] - pv[2]) * (pu[0] + pv[0]);
        n[2] += (pu[0] - pv[0]) * (pu[1] + pv[1]);
    }
    double l = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (l > 0) n[0] /= l, n[1] /= l, n[2] /= l;
}

/* The largest change of adjacent head quads' normals' dot product under d. */
static double head_bend(const CharBase *b, const U32Vec *pairs, const KlyVec3 *d) {
    double worst = 0;
    for (uint32_t i = 0; i + 1 < pairs->len; i += 2) {
        double a0[3], b0[3], a1[3], b1[3];
        quad_normal(b, pairs->data[i], NULL, a0);
        quad_normal(b, pairs->data[i + 1], NULL, b0);
        quad_normal(b, pairs->data[i], d, a1);
        quad_normal(b, pairs->data[i + 1], d, b1);
        double c = fabs((a1[0] * b1[0] + a1[1] * b1[1] + a1[2] * b1[2]) - (a0[0] * b0[0] + a0[1] * b0[1] + a0[2] * b0[2]));
        if (c > worst) worst = c;
    }
    return worst;
}

static int cmp_dbl(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

/* The three face variation sliders: both ends present, opposite, mirror
 * symmetric, no more bending than the nose sliders' ends do (their lower
 * median), and +1 moves each one's geometric reference the named way
 * (midface_projection the subnasale forward, face_breadth the cheek and
 * jaw out, feature_width the nose wing out). */
KLY_TEST(charbase_mh_face_variation) {
    NEED_MH(s);
    const CharBase *b = s->build.base;
    KLY_EXPECT(mh_face_pc_count() == 3);
    KLY_EXPECT(mh_face_pc_param(0) == SP_midface_projection && mh_face_pc_param(1) == SP_face_breadth &&
               mh_face_pc_param(2) == SP_feature_width);
    U32Vec pairs = head_quad_pairs(b);
    KLY_EXPECT(pairs.len > 1000);
    /* the nose slider ends' bend */
    static const int nose[] = { SP_nose_width, SP_nose_length, SP_nose_bridge, SP_nose_tip };
    double nb[8];
    int nn = 0;
    for (int k = 0; k < 4; ++k)
        for (int side = 1; side >= -1; side -= 2) {
            const CharTarget *t = find_shape(b, nose[k], side);
            KLY_EXPECT(t != NULL);
            if (!t) continue;
            KlyVec3 *d = dense_target(b, t);
            nb[nn++] = head_bend(b, &pairs, d);
            kly_free(d);
        }
    KLY_REQUIRE(nn == 8);
    qsort(nb, (size_t)nn, sizeof(double), cmp_dbl);
    double bound = nb[(nn - 1) / 2];
    KLY_EXPECT(bound > 0);
    for (uint32_t i = 0; i < mh_face_pc_count(); ++i) {
        int sp = mh_face_pc_param(i);
        const CharTarget *tp = find_shape(b, sp, 1), *tm = find_shape(b, sp, -1);
        KLY_EXPECT(tp && tm);
        if (!tp || !tm) continue;
        KLY_EXPECT(kly_char_param_info((uint32_t)sp)->flags & KLY_CHAR_PARAM_SKELETAL);
        KlyVec3 *dp = dense_target(b, tp), *dm = dense_target(b, tm);
        /* opposite ends, mirror symmetric */
        float worst_opp = 0, worst_mir = 0, big = 0;
        for (uint32_t v = 0; v < b->nv; ++v) {
            KlyVec3 a = dp[v], m = dp[b->mirror[v]];
            worst_opp = fmaxf(worst_opp, kly_v3_len(kly_v3_add(a, dm[v])));
            worst_mir = fmaxf(worst_mir, kly_v3_len(kly_v3_sub(a, kly_v3(-m.x, m.y, m.z))));
            big = fmaxf(big, kly_v3_len(a));
        }
        KLY_EXPECT(big > 0.001f && big < 0.02f);
        KLY_EXPECT(worst_opp <= 1e-6f);
        KLY_EXPECT(worst_mir <= 1e-6f);
        /* smooth: no more bending than the nose sliders */
        double bd = head_bend(b, &pairs, dp);
        if (!(bd <= bound)) kly_test_fail(__FILE__, __LINE__, "%s bends the head by %.4f (nose: %.4f)", char_shape_param_id(sp), bd, bound);
        /* the fixed sign */
        double sum[2] = { 0, 0 };
        uint32_t n = 0;
        for (uint32_t v = 0; v < b->nv; ++v) {
            int ax = mh_face_pc_ref(i, b->l0, b->v0[v]);
            if (ax < 0) continue;
            const float *pp = &dp[v].x, *pm = &dm[v].x;
            sum[0] += pp[ax], sum[1] += pm[ax];
            n++;
        }
        KLY_EXPECT(n >= 20);
        if (n) {
            double mp = sum[0] / n, mm = sum[1] / n;
            if (!(mp >= 1e-4 && mm <= -1e-4))
                kly_test_fail(__FILE__, __LINE__, "%s: +1 moves its reference %.5f m, -1 %.5f m", char_shape_param_id(sp), mp, mm);
        }
        kly_free(dp);
        kly_free(dm);
    }
    kly_vec_free(&pairs);
}

/* Whether ascending v holds x. */
static bool has_sorted(const U32Vec *v, uint32_t x) {
    uint32_t lo = 0, hi = v->len;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (v->data[mid] < x) lo = mid + 1;
        else hi = mid;
    }
    return lo < v->len && v->data[lo] == x;
}

/* Every ring is a closed, simple loop of quad edges, its far side its
 * smaller side (whose faces hold the loop's edges in their own order); a
 * right ring is its left one mirrored vertex by vertex (reversed), a
 * mid-plane ring its own mirror, and the far sides mirror too. No two
 * rings cross (their far sides nest or are apart), the cut rings are the
 * cut loops, and the file keeps them. */
KLY_TEST(charbase_mh_rings) {
    NEED_MH(s);
    const CharBase *b = s->build.base;
    MhTopo t;
    KLY_REQUIRE(mh_topo_init(&t, b));
    uint8_t *in = kly_alloc(b->nf), *seen = kly_calloc(b->nv, 1);
    for (int r = 0; r < RING_COUNT; ++r) {
        const CharRing *g = &b->rings[r], *h = &b->rings[char_ring_mirror(r)];
        uint32_t n = g->loop.len;
        KLY_REQUIRE(n >= 8 && h->loop.len == n);
        for (uint32_t k = 0; k < n; ++k) {
            uint32_t v = g->loop.data[k];
            KLY_REQUIRE(v < b->nv);
            KLY_EXPECT(!seen[v]); /* simple */
            seen[v] = 1;
            /* closed, along quad edges, the far side on its left */
            uint32_t w = g->loop.data[(k + 1) % n], f = mh_topo_across(&t, UINT32_MAX, v, w);
            KLY_REQUIRE(f != UINT32_MAX);
            uint32_t f2 = mh_topo_across(&t, f, v, w);
            KLY_REQUIRE(f2 != UINT32_MAX);
            const uint32_t *q = &b->quads[4 * f];
            int at = q[0] == v ? 0 : q[1] == v ? 1 : q[2] == v ? 2 : 3;
            bool forward = q[(at + 1) & 3] == w;
            uint32_t ff = forward ? f : f2;
            KLY_EXPECT(g->far.len && has_sorted(&g->far, ff));
        }
        for (uint32_t k = 0; k < n; ++k) seen[g->loop.data[k]] = 0;
        KLY_REQUIRE(mh_topo_inside(&t, g->loop.data, n, in));
        uint32_t c = 0;
        for (uint32_t f = 0; f < b->nf; ++f) c += in[f];
        KLY_EXPECT(c == g->far.len && c > 0 && 2 * c < b->nf);
        for (uint32_t i = 0; i < g->far.len; ++i) {
            KLY_EXPECT(in[g->far.data[i]]);
            KLY_EXPECT(has_sorted(&h->far, t.fmir[g->far.data[i]]));
        }
        /* mirrored: h[k] = mirror(g[-k]), from h's vertex that mirrors g[0] */
        uint32_t o = 0;
        while (o < n && h->loop.data[o] != b->mirror[g->loop.data[0]]) o++;
        KLY_REQUIRE(o < n);
        if (r != char_ring_mirror(r)) KLY_EXPECT(o == 0);
        for (uint32_t k = 0; k < n; ++k)
            if (h->loop.data[(o + k) % n] != b->mirror[g->loop.data[(n - k) % n]])
                kly_test_fail(__FILE__, __LINE__, "ring %s is not mirrored at %u", char_ring_names[r], k);
    }
    for (int r = 0; r < RING_COUNT; ++r)
        for (int q = r + 1; q < RING_COUNT; ++q) {
            const U32Vec *a = &b->rings[r].far, *c = &b->rings[q].far;
            uint32_t both = 0;
            for (uint32_t i = 0; i < a->len; ++i) both += has_sorted(c, a->data[i]) ? 1 : 0;
            if (both && both != a->len && both != c->len)
                kly_test_fail(__FILE__, __LINE__, "rings %s and %s cross", char_ring_names[r], char_ring_names[q]);
        }
    for (int c = 0; c < CUT_COUNT; ++c) {
        KLY_EXPECT(b->loops[c].len == b->rings[c].loop.len && b->cut_band[c] == 1 + c % 3);
        KLY_EXPECT(memcmp(b->loops[c].data, b->rings[c].loop.data, 4 * b->loops[c].len) == 0);
    }
    CharBase *l = char_base2_load(s->core.data, s->core.len);
    KLY_REQUIRE(l);
    for (int r = 0; r < RING_COUNT; ++r) {
        const CharRing *g = &b->rings[r], *h = &l->rings[r];
        KLY_EXPECT(h->loop.len == g->loop.len && memcmp(h->loop.data, g->loop.data, 4 * g->loop.len) == 0);
        KLY_EXPECT(h->far.len == g->far.len && memcmp(h->far.data, g->far.data, 4 * g->far.len) == 0);
    }
    for (int c = 0; c < CUT_COUNT; ++c) KLY_EXPECT(l->loops[c].len == b->loops[c].len && l->cut_band[c] == b->cut_band[c]);
    kly_char_base_free((KlyCharBase *)l);
    kly_free(in);
    kly_free(seen);
    mh_topo_free(&t);
}

/* The face tags: mirrored exactly; every flag the code reads on some
 * faces; the limbs, ears, head and neck within their rings; the analytic
 * faces in the groups the field maps them to; the lids round the socket
 * and the lips round the mouth's inside, both upper and lower. */
/* Replace parts' holes: the value is negative on every ring vertex and
 * over the faces the rings remove, positive on the skin away from them;
 * trousers cut along it keep nothing on the hole's side, their new edge
 * lies on the zero line (the hole's edge a smooth curve, not the faces'
 * steps), and the cut is the same twice. */
KLY_TEST(charbase_mh_holes) {
    NEED_MH(s);
    /* loaded as the runtime loads it (the build's base has no field,
     * which the garments' shells need) */
    CharBase *b = char_base2_load(s->core.data, s->core.len);
    KLY_REQUIRE(b);
    const uint32_t rings[3] = { RING_KNEE_L, RING_KNEE_R, RING_SACRUM };
    uint8_t *rm = kly_calloc(b->nf, 1);
    for (int r = 0; r < 3; ++r)
        for (uint32_t k = 0; k < b->rings[rings[r]].far.len; ++k) rm[b->rings[rings[r]].far.data[k]] = 1;
    CharHoles *h = char_holes_create(b, rings, 3, rm, NULL);
    const float *phi = char_holes_phi(h);
    uint8_t *gone = kly_calloc(b->nv, 1);
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int c = 0; rm[f] && c < 4; ++c) gone[b->quads[4 * f + c]] = 2;
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int c = 0; !rm[f] && c < 4; ++c)
            if (gone[b->quads[4 * f + c]]) gone[b->quads[4 * f + c]] = 1;
    uint32_t bad_ring = 0, bad_in = 0, bad_out = 0, far_out = 0;
    for (int r = 0; r < 3; ++r)
        for (uint32_t k = 0; k < b->rings[rings[r]].loop.len; ++k) bad_ring += !(phi[b->rings[rings[r]].loop.data[k]] < -0.0015f);
    for (uint32_t v = 0; v < b->nv; ++v) {
        if (gone[v] == 2) {
            bad_in += !(phi[v] < 0);
            continue;
        }
        if (gone[v]) continue;
        float d = 1e9f;
        for (int r = 0; r < 3; ++r)
            for (uint32_t k = 0; k < b->rings[rings[r]].loop.len; ++k) d = fminf(d, kly_v3_dist(b->v0[v], b->v0[b->rings[rings[r]].loop.data[k]]));
        if (d < 0.04f) continue;
        far_out++;
        bad_out += !(phi[v] > 0);
    }
    kly_log_info("holes: %u ring vertices not inside, %u removed vertices not negative, %u of %u far skin vertices not positive", bad_ring,
                 bad_in, bad_out, far_out);
    KLY_EXPECT(bad_ring == 0 && bad_in == 0 && bad_out == 0 && far_out > 0);
    CharAttach a, c[2];
    KLY_REQUIRE(attach_garment(b, KLY_CHAR_GARMENT_PANTS, 0, &a));
    for (int run = 0; run < 2; ++run) KLY_REQUIRE(attach_cut(b, &a, h, 0xffffffffu, &c[run]));
    KLY_EXPECT(c[0].p.len == c[1].p.len && c[0].tri.len == c[1].tri.len);
    KLY_EXPECT(!memcmp(c[0].p.data, c[1].p.data, sizeof(KlyVec3) * c[0].p.len) && !memcmp(c[0].tri.data, c[1].tri.data, sizeof(uint32_t) * c[0].tri.len));
    KLY_EXPECT(c[0].tri_face.len * 3 == c[0].tri.len && c[0].uv.len == c[0].p.len && c[0].bind.len == c[0].p.len && c[0].weld.len == c[0].p.len);
    KLY_EXPECT(c[0].tri.len < a.tri.len && c[0].p.len > a.p.len);
    /* nothing kept on the hole's side; the new vertices on its edge, bound
     * to the body's triangles; every open edge either on the cut or one of
     * the trousers' own hems */
    uint32_t nv = c[0].p.len, under = 0, off_cut = 0, unbound = 0, stray = 0;
    float *val = kly_alloc(sizeof(float) * nv);
    for (uint32_t i = 0; i < nv; ++i) val[i] = char_holes_at(b, h, &c[0].bind.data[i], c[0].p.data[i]);
    for (uint32_t i = 0; i < c[0].tri.len; ++i) under += val[c[0].tri.data[i]] < -0.0015f;
    for (uint32_t i = a.p.len; i < nv; ++i) {
        off_cut += fabsf(val[i]) > 0.0015f;
        unbound += c[0].bind.data[i].kind != BIND_TRIANGLE;
    }
    for (uint32_t t = 0; t < c[0].tri.len; t += 3)
        for (int k = 0; k < 3; ++k) {
            uint32_t p = c[0].weld.data[c[0].tri.data[t + k]], q = c[0].weld.data[c[0].tri.data[t + (k + 1) % 3]];
            /* an open edge: no triangle has it the other way round */
            bool shared = false;
            for (uint32_t u = 0; u < c[0].tri.len && !shared; u += 3)
                for (int j = 0; j < 3 && !shared; ++j)
                    shared = c[0].weld.data[c[0].tri.data[u + j]] == q && c[0].weld.data[c[0].tri.data[u + (j + 1) % 3]] == p;
            if (shared || !(fabsf(val[p]) > 0.0015f && val[p] < 0.01f) || !(fabsf(val[q]) > 0.0015f)) continue;
            /* (a hem of the trousers' own, open before the cut, is fine,
             * and so is one the cut crosses: its end on the line) */
            bool hem = p < a.p.len && q < a.p.len;
            for (uint32_t u = 0; u < a.tri.len && hem; u += 3)
                for (int j = 0; j < 3 && hem; ++j)
                    hem = !(a.weld.data[a.tri.data[u + j]] == q && a.weld.data[a.tri.data[u + (j + 1) % 3]] == p);
            stray += !hem;
        }
    kly_log_info("holes: trousers %u -> %u vertices, %u -> %u triangles; %u corners under the holes, %u cut vertices off the line, %u unbound, "
                 "%u open edges near the holes off the line",
                 a.p.len, nv, a.tri.len / 3, c[0].tri.len / 3, under, off_cut, unbound, stray);
    KLY_EXPECT(under == 0 && off_cut == 0 && unbound == 0 && stray == 0);
    kly_free(val);
    for (int run = 0; run < 2; ++run) attach_free(&c[run]);
    attach_free(&a);
    char_holes_free(h);
    kly_free(gone);
    kly_free(rm);
    kly_char_base_free((KlyCharBase *)b);
}

KLY_TEST(charbase_mh_face_tags) {
    NEED_MH(s);
    const CharBase *b = s->build.base;
    MhTopo t;
    KLY_REQUIRE(mh_topo_init(&t, b));
    uint32_t nflag[16] = { 0 }, ngroup[G_COUNT] = { 0 };
    for (uint32_t f = 0; f < b->nf; ++f) {
        const FaceTag *a = &b->ftag[f], *m = &b->ftag[t.fmir[f]];
        ngroup[a->part]++;
        for (int k = 0; k < 16; ++k) nflag[k] += (a->flags >> k) & 1u;
        /* mirrored */
        KLY_EXPECT((a->flags & ~FL_SIDE_R) == (m->flags & ~FL_SIDE_R) && a->band == m->band);
        int gm = a->part;
        if (gm == G_EAR_L || gm == G_EAR_R) gm = gm == G_EAR_L ? G_EAR_R : G_EAR_L;
        else if (gm >= G_ARM_L && gm <= G_PINKY_L) gm += G_ARM_R - G_ARM_L;
        else if (gm >= G_ARM_R && gm <= G_PINKY_R) gm -= G_ARM_R - G_ARM_L;
        else if (gm >= G_LEG_L && gm <= G_FOOT_R) gm ^= 2;
        KLY_EXPECT(m->part == gm);
        KLY_EXPECT(t.fmir[f] != f || !(a->flags & FL_SIDE_R));
        /* the analytic faces' groups */
        if (a->flags & FL_EYE_SOCKET) KLY_EXPECT(a->part == G_EYE);
        if (a->flags & FL_MOUTH_IN) KLY_EXPECT(a->part == G_MOUTH);
        if (a->flags & FL_NOSTRIL) KLY_EXPECT(a->part == G_NOSE);
        if (a->part == G_EYE) KLY_EXPECT(a->flags & FL_EYE_SOCKET);
        if (a->part == G_MOUTH) KLY_EXPECT(a->flags & FL_MOUTH_IN);
        if (a->flags & (FL_LID_UPPER | FL_LID_LOWER | FL_LIP_UPPER | FL_LIP_LOWER | FL_VERMILION))
            KLY_EXPECT(a->part == G_HEAD || a->part == G_NOSE || a->part == G_MOUTH);
        KLY_EXPECT(!(a->flags & FL_LID_UPPER) || !(a->flags & FL_LID_LOWER));
        KLY_EXPECT(!(a->flags & FL_LIP_UPPER) || !(a->flags & FL_LIP_LOWER));
    }
    for (int k = 0; k < 14; ++k)
        if (!nflag[k]) kly_test_fail(__FILE__, __LINE__, "no face has flag bit %d", k);
    for (int g = 0; g < G_COUNT; ++g)
        if (!ngroup[g] && g != G_CHEST) kly_test_fail(__FILE__, __LINE__, "no face in group %d", g);
    KLY_EXPECT(ngroup[G_CHEST] == 0);
    /* groups within their rings */
    static const struct { int ring, first, last; } within[] = {
        { RING_SHOULDER_L, G_ARM_L, G_PINKY_L }, { RING_WRIST_L, G_HAND_L, G_PINKY_L }, { RING_HIP_L, G_LEG_L, G_FOOT_L },
        { RING_ANKLE_L, G_FOOT_L, G_FOOT_L },    { RING_EAR_L, G_EAR_L, G_EAR_L },       { RING_NECK, G_NECK, G_EYE },
    };
    for (size_t i = 0; i < sizeof within / sizeof within[0]; ++i) {
        const U32Vec *far = &b->rings[within[i].ring].far;
        uint32_t c = 0;
        for (uint32_t f = 0; f < b->nf; ++f) {
            int g = b->ftag[f].part;
            bool member = within[i].ring == RING_NECK ? g != G_TORSO && !(g >= G_ARM_L && g <= G_FOOT_R) && g != G_CHEST
                                                      : g >= within[i].first && g <= within[i].last;
            c += member;
            if (member != has_sorted(far, f))
                kly_test_fail(__FILE__, __LINE__, "face %u (group %d) and ring %s", f, g, char_ring_names[within[i].ring]);
        }
        KLY_EXPECT(c == far->len);
    }
    mh_topo_free(&t);
}

KLY_TEST(charbase_mh_missing_package) {
    MhBuildDesc d = { "/nonexistent/makehuman", NULL, NULL };
    MhBuild b;
    char err[256] = "";
    KLY_EXPECT(!mh_build_run(&d, &b, err, sizeof err) && err[0] && b.base == NULL);
    MhBuildDesc none = { NULL, NULL, NULL };
    KLY_EXPECT(!mh_build_run(&none, &b, err, sizeof err) && err[0]);
}

/* ---- centres of rotation (COR) and the UV charts ---- */

static float seg_dist(KlyVec3 p, KlyVec3 a, KlyVec3 b) {
    KlyVec3 ab = kly_v3_sub(b, a);
    float t = kly_v3_dot(kly_v3_sub(p, a), ab) / fmaxf(kly_v3_len2(ab), 1e-12f);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return kly_v3_dist(p, kly_v3_add(a, kly_v3_scale(ab, t)));
}

KLY_TEST(charbase_mh_centers) {
    NEED_MH(s);
    const CharBase *b = s->build.base;
    uint32_t nvh = b->nv + b->nh;
    KLY_REQUIRE(b->c0);
    uint32_t blended = 0;
    for (uint32_t v = 0; v < nvh; ++v) {
        KlyVec3 c = b->c0[v];
        KLY_EXPECT(isfinite(c.x) && isfinite(c.y) && isfinite(c.z));
        if (!(b->sw[v][1] > 0)) KLY_EXPECT(c.x == b->v0[v].x && c.y == b->v0[v].y && c.z == b->v0[v].z);
        else blended++;
    }
    KLY_EXPECT(blended > b->nv / 4);
    /* exactly mirrored, as the mesh is */
    for (uint32_t v = 0; v < b->nv; ++v) {
        KlyVec3 c = b->c0[v], m = b->c0[b->mirror[v]];
        KLY_EXPECT(m.x == -c.x && m.y == c.y && m.z == c.z);
    }
    /* a blended limb vertex turns about a centre near its bone's axis: on
     * the arms and legs (every influence one of the limb's joints), the
     * centre sits much nearer the bone chain than the vertex */
    static const int arm[] = { J_ARM_L, J_FOREARM_L, J_ARM_TWIST_L, J_FOREARM_TWIST_L, J_ELBOW_TWIST_L };
    static const int leg[] = { J_UPLEG_L, J_LEG_L, J_UPLEG_TWIST_L };
    uint32_t checked = 0, near = 0;
    for (uint32_t v = 0; v < b->nv; ++v) {
        if (!(b->sw[v][1] > 0)) continue;
        for (int limb = 0; limb < 4; ++limb) {
            bool is_arm = limb < 2, right = limb & 1;
            const int *set = is_arm ? arm : leg;
            int n = is_arm ? 5 : 3, off = right ? (is_arm ? J_SIDE_OFFSET : J_LEG_OFFSET) : 0;
            bool all = true;
            for (int k = 0; k < 4 && all; ++k) {
                if (!(b->sw[v][k] > 0)) continue;
                bool in = false;
                for (int i = 0; i < n; ++i) {
                    int jj = right ? char_joint_mirror(set[i]) : set[i];
                    in = in || b->sj[v][k] == jj;
                }
                all = in;
            }
            if (!all) continue;
            int a = is_arm ? J_ARM_L + off : J_UPLEG_L + off, m = a + 1, e = a + 2; /* the chain's three heads */
            KlyVec3 pa = b->j0[a], pm = b->j0[m], pe = b->j0[e];
            float dv = fminf(seg_dist(b->v0[v], pa, pm), seg_dist(b->v0[v], pm, pe));
            float dc = fminf(seg_dist(b->c0[v], pa, pm), seg_dist(b->c0[v], pm, pe));
            checked++;
            near += dc < 0.5f * dv;
        }
    }
    kly_log_info("COR: %u limb vertices, %u with the centre within half the vertex's distance to the bone", checked, near);
    KLY_EXPECT(checked > 200);
    KLY_EXPECT(near >= checked * 9 / 10);
    /* the chunk's round trip */
    CharBase *l = char_base2_load(s->core.data, s->core.len);
    KLY_REQUIRE(l && l->c0);
    KLY_EXPECT(memcmp(l->c0, b->c0, sizeof(KlyVec3) * nvh) == 0);
    kly_char_base_free((KlyCharBase *)l);
}

/* A bake's centres follow its joints: a limb shifted with its joints (a
 * rigid move) keeps every centre where the shifted rest centre is, scaled
 * with the stature; vertices on one joint and those after the body's turn
 * about their own position. */
KLY_TEST(charbase_mh_bake_centers_rigid_limb) {
    NEED_MH(s);
    const CharBase *b = s->build.base;
    KLY_REQUIRE(b->c0);
    /* the left forearm and hand, and everything below them, shifted */
    bool moved[J_COUNT] = { false };
    for (int j = J_FOREARM_L; j <= J_PINKY3_L; ++j) moved[j] = true;
    moved[J_FOREARM_TWIST_L] = moved[J_ELBOW_TWIST_L] = true;
    KlyVec3 d = kly_v3(0.031f, -0.017f, 0.0125f);
    KlyVec3 ju[J_COUNT];
    for (int j = 0; j < J_COUNT; ++j) ju[j] = moved[j] ? kly_v3_add(b->j0[j], d) : b->j0[j];
    float S = 1.25f;
    uint32_t extra = 7, n = b->nr + extra;
    KlyVec3 *pos = kly_alloc(sizeof(KlyVec3) * n), *out = kly_alloc(sizeof(KlyVec3) * n);
    for (uint32_t r = 0; r < b->nr; ++r) {
        uint32_t v = b->r_geo[r];
        bool in = true;
        for (int k = 0; k < 4; ++k)
            if (b->sw[v][k] > 0 && !moved[b->sj[v][k]]) in = false;
        pos[r] = kly_v3_scale(in ? kly_v3_add(b->v0[v], d) : b->v0[v], S);
    }
    for (uint32_t i = 0; i < extra; ++i) pos[b->nr + i] = kly_v3((float)i, 1.0f, -2.0f);
    KLY_REQUIRE(char_bake_centers(b, ju, S, pos, n, out));
    uint32_t inside = 0;
    for (uint32_t r = 0; r < b->nr; ++r) {
        uint32_t v = b->r_geo[r];
        bool in = true, none = true;
        for (int k = 0; k < 4; ++k)
            if (b->sw[v][k] > 0) {
                if (!moved[b->sj[v][k]]) in = false;
                else none = false;
            }
        if (!(b->sw[v][1] > 0)) {
            KLY_EXPECT(memcmp(&out[r], &pos[r], sizeof(KlyVec3)) == 0);
            continue;
        }
        KlyVec3 want = kly_v3_scale(in ? kly_v3_add(b->c0[v], d) : b->c0[v], S);
        if (in || none) {
            KLY_EXPECT(kly_v3_near(out[r], want, 2e-6f));
            /* the vertex keeps its offset from its centre (scaled) */
            KLY_EXPECT(kly_v3_near(kly_v3_sub(pos[r], out[r]), kly_v3_scale(kly_v3_sub(b->v0[v], b->c0[v]), S), 4e-6f));
            inside += in;
        }
    }
    KLY_EXPECT(inside > 100);
    for (uint32_t i = 0; i < extra; ++i) KLY_EXPECT(memcmp(&out[b->nr + i], &pos[b->nr + i], sizeof(KlyVec3)) == 0);
    /* a base without centres has none */
    CharBase plain = *b;
    plain.c0 = NULL;
    KLY_EXPECT(!char_bake_centers(&plain, ju, S, pos, n, out));
    kly_free(pos);
    kly_free(out);
}

static bool rect_empty(ChartRect r) { return !(r.u1 > r.u0 && r.v1 > r.v0); }

KLY_TEST(charbase_mh_uv_charts) {
    NEED_MH(s);
    const CharBase *b = s->build.base;
    KLY_REQUIRE(b->chart_count >= MH_CH_COUNT && b->chart_rect);
    /* every UV in range, under the strip */
    for (uint32_t r = 0; r < b->nr; ++r)
        KLY_EXPECT(b->r_uv[r].x >= 0 && b->r_uv[r].x < MH_UV_LIMIT && b->r_uv[r].y >= 0 && b->r_uv[r].y < MH_UV_LIMIT);
    /* the named charts are there, the caps strip right of the islands */
    static const int need[] = { CH_TORSO, CH_HEAD, CH_INNER, CH_HAND_L_TOP, CH_HAND_R_TOP, CH_FOOT_L_TOP, CH_FOOT_R_TOP,
                                MH_CH_SOCKET_L, MH_CH_SOCKET_R, CH_CAPS };
    for (size_t i = 0; i < sizeof need / sizeof need[0]; ++i) KLY_EXPECT(!rect_empty(b->chart_rect[need[i]]));
    ChartRect caps = b->chart_rect[CH_CAPS];
    KLY_EXPECT(caps.u0 >= MH_UV_LIMIT && caps.u1 <= 1 && caps.v0 >= 0 && caps.v1 <= 1);
    ChartRect cr = char_caps_rect(b);
    KLY_EXPECT(memcmp(&cr, &caps, sizeof cr) == 0);
    /* no two charts overlap (a gap between them) */
    for (uint32_t a = 0; a < b->chart_count; ++a)
        for (uint32_t c = a + 1; c < b->chart_count; ++c) {
            ChartRect p = b->chart_rect[a], q = b->chart_rect[c];
            if (rect_empty(p) || rect_empty(q)) continue;
            bool apart = p.u1 + 0.004f <= q.u0 || q.u1 + 0.004f <= p.u0 || p.v1 + 0.004f <= q.v0 || q.v1 + 0.004f <= p.v0;
            if (!apart) kly_test_fail(__FILE__, __LINE__, "charts %u and %u overlap", a, c);
        }
    /* each face inside its chart; the hands and feet on their side */
    uint32_t *faces = kly_calloc(b->chart_count, sizeof(uint32_t));
    for (uint32_t f = 0; f < b->nf; ++f) {
        uint8_t ch = b->f_chart[f];
        KLY_REQUIRE(ch < b->chart_count && ch != CH_CAPS);
        faces[ch]++;
        ChartRect rc = b->chart_rect[ch];
        float sx = 0;
        for (int k = 0; k < 4; ++k) {
            KlyVec2 uv = b->r_uv[b->corner_r[4 * f + k]];
            KLY_EXPECT(uv.x >= rc.u0 - 1e-6f && uv.x <= rc.u1 + 1e-6f && uv.y >= rc.v0 - 1e-6f && uv.y <= rc.v1 + 1e-6f);
            sx += b->v0[b->quads[4 * f + k]].x;
        }
        if (ch == CH_HAND_L_TOP || ch == CH_FOOT_L_TOP || ch == MH_CH_SOCKET_L) KLY_EXPECT(sx > 0);
        if (ch == CH_HAND_R_TOP || ch == CH_FOOT_R_TOP || ch == MH_CH_SOCKET_R) KLY_EXPECT(sx < 0);
    }
    for (size_t i = 0; i + 1 < sizeof need / sizeof need[0]; ++i) KLY_EXPECT(faces[need[i]] > 0);
    KLY_EXPECT(faces[CH_TORSO] > faces[CH_HEAD] && faces[CH_HEAD] > faces[CH_HAND_L_TOP]);
    /* mirrored islands stay mirrored: the right one's UVs the left one's
     * reflected across its chart (u), at the same size */
    uint32_t *rstart = kly_calloc(b->nv + 1, sizeof(uint32_t)), *rlist = kly_alloc(sizeof(uint32_t) * b->nr);
    for (uint32_t r = 0; r < b->nr; ++r) rstart[b->r_geo[r] + 1]++;
    for (uint32_t v = 0; v < b->nv; ++v) rstart[v + 1] += rstart[v];
    uint32_t *fill = kly_calloc(b->nv, sizeof(uint32_t));
    for (uint32_t r = 0; r < b->nr; ++r) rlist[rstart[b->r_geo[r]] + fill[b->r_geo[r]]++] = r;
    uint8_t *rchart = kly_alloc(b->nr);
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k) rchart[b->corner_r[4 * f + k]] = b->f_chart[f];
    static const int pairs[][2] = { { CH_HAND_L_TOP, CH_HAND_R_TOP }, { CH_FOOT_L_TOP, CH_FOOT_R_TOP }, { MH_CH_SOCKET_L, MH_CH_SOCKET_R } };
    for (size_t pi = 0; pi < 3; ++pi) {
        ChartRect L = b->chart_rect[pairs[pi][0]], R = b->chart_rect[pairs[pi][1]];
        KLY_EXPECT(fabsf((L.u1 - L.u0) - (R.u1 - R.u0)) < 1e-5f && fabsf((L.v1 - L.v0) - (R.v1 - R.v0)) < 1e-5f);
        uint32_t seen = 0, bad = 0;
        for (uint32_t r = 0; r < b->nr; ++r) {
            if (rchart[r] != pairs[pi][0]) continue;
            uint32_t m = b->mirror[b->r_geo[r]];
            KlyVec2 uv = b->r_uv[r];
            bool found = false;
            for (uint32_t i = rstart[m]; i < rstart[m + 1] && !found; ++i) {
                uint32_t q = rlist[i];
                if (rchart[q] != pairs[pi][1]) continue;
                KlyVec2 w = b->r_uv[q];
                found = fabsf((w.x - R.u0) - (L.u1 - uv.x)) < 2e-5f && fabsf((w.y - R.v0) - (uv.y - L.v0)) < 2e-5f;
            }
            seen++;
            bad += !found;
        }
        KLY_EXPECT(seen > 0 && bad == 0);
    }
    kly_free(rchart);
    kly_free(fill);
    kly_free(rlist);
    kly_free(rstart);
    kly_free(faces);
}
/* ---- face units and system meshes (M2) ---- */

/* A BIND_MHCLO binding by hand: weights on three vertices plus an offset
 * scaled per axis by a reference distance's stretch. */
KLY_TEST(charbase_mhclo_binding) {
    KlyVec3 p[8] = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { -0.5f, 0, 0 }, { 0.5f, 0, 0 }, { 0, 0.25f, 0 }, { 0, 0.75f, 0 } };
    CharBind bd = { .kind = BIND_MHCLO, .a = 1, .b = 2, .c = 3, .u = 0.25f, .v = 0.5f, .w = 0.25f, .off = { 0.1f, -0.2f, 0.3f } };
    /* x: |p4 - p5| = 1 over 0.5 (stretched twice); y: |p6 - p7| = 0.5 over
     * 0.5; z: no reference (d0 0, unscaled) */
    CharBindScale sc = { { 4, 6, 0 }, { 5, 7, 0 }, { 0.5f, 0.5f, 0 } };
    uint32_t v[9];
    attach_mhclo_verts(&bd, &sc, v);
    KLY_EXPECT(v[0] == 1 && v[1] == 2 && v[2] == 3 && v[3] == 4 && v[4] == 5 && v[5] == 6 && v[6] == 7);
    KlyVec3 r = attach_mhclo_eval(&bd, &sc, p);
    KLY_EXPECT(r.x == 0.25f + 0.2f && r.y == 0.5f - 0.2f && r.z == 0.25f + 0.3f);
    /* a single vertex: exactly that vertex */
    CharBind one = { .kind = BIND_MHCLO, .a = 6, .b = 6, .c = 6, .u = 1 };
    KlyVec3 o = attach_mhclo_eval(&one, &sc, p);
    KLY_EXPECT(o.x == p[6].x && o.y == p[6].y && o.z == p[6].z);
    /* following a morph: a translation moves it along; a uniform scaling
     * about the origin scales the offset with the reference distances */
    KlyVec3 q[8], T = kly_v3(0.25f, -0.5f, 2.0f);
    for (int i = 0; i < 8; ++i) q[i] = kly_v3_add(p[i], T);
    KlyVec3 rt = attach_mhclo_eval(&bd, &sc, q);
    KLY_EXPECT(kly_v3_dist(rt, kly_v3_add(r, T)) < 1e-6f);
    for (int i = 0; i < 8; ++i) q[i] = kly_v3_scale(p[i], 2.0f);
    KlyVec3 rs = attach_mhclo_eval(&bd, &sc, q);
    KLY_EXPECT(fabsf(rs.x - 2.0f * r.x) < 1e-6f && fabsf(rs.y - 2.0f * r.y) < 1e-6f);
    KLY_EXPECT(fabsf(rs.z - (2.0f * 0.25f + 0.3f)) < 1e-6f); /* z unscaled */
    /* no scale: the offset as stored */
    KlyVec3 rn = attach_mhclo_eval(&bd, NULL, p);
    KLY_EXPECT(rn.x == 0.25f + 0.1f && rn.z == 0.25f + 0.3f);
}

/* A system mesh on the small base: its SYSM chunk round-trips, its rest
 * positions are the bindings on v0, and broken meshes are refused. */
KLY_TEST(charbase_sysm_round_trip_small) {
    CharBase *b = small_base();
    b->sys = kly_calloc(SYS_COUNT, sizeof(CharSysMesh));
    CharSysMesh *m = &b->sys[SYS_TONGUE];
    m->part_kind = PART_TONGUE, m->material = MAT_TONGUE, m->joint = J_JAW;
    m->scale = (CharBindScale){ { 0, 0, 0 }, { 1, 2, 4 }, { 0.2f, 0.2f, 0.2f } }; /* each axis stretched by 1 */
    m->nv = 3, m->ntri = 1;
    m->bind = kly_calloc(3, sizeof(CharBind));
    m->uv = kly_calloc(3, sizeof(KlyVec2));
    m->tri = kly_alloc(sizeof(uint32_t) * 3);
    for (uint32_t i = 0; i < 3; ++i) {
        m->bind[i] = (CharBind){ .kind = BIND_MHCLO, .a = 8, .b = 9, .c = i, .u = 0.5f, .v = 0.25f, .w = 0.25f, .off = { 0.001f * (float)i, 0.002f, 0 } };
        m->uv[i] = kly_v2(0.1f * (float)i, 0.5f);
        m->tri[i] = i;
    }
    /* its texture (STEX: kept as bytes; only the PNG signature is read) */
    static const uint8_t png[12] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 1, 2, 3, 4 };
    m->png = kly_alloc(sizeof png);
    memcpy(m->png, png, sizeof png);
    m->png_len = sizeof png;
    char_sys_rest(b);
    KLY_EXPECT(m->rest && kly_v3_dist(m->rest[0], kly_v3_add(kly_v3_add(kly_v3_scale(b->v0[8], 0.5f), kly_v3_scale(b->v0[9], 0.25f)),
                                                            kly_v3_add(kly_v3_scale(b->v0[0], 0.25f), kly_v3(0, 0.002f, 0)))) < 1e-7f);
    KlyCharBytes core = { 0 }, anat = { 0 }, young = { 0 };
    KLY_REQUIRE(char_base2_save(b, &core, &anat, &young));
    CharBase *l = char_base2_load(core.data, core.len);
    KLY_REQUIRE(l);
    KLY_REQUIRE(l->sys);
    const CharSysMesh *n = &l->sys[SYS_TONGUE];
    KLY_EXPECT(n->nv == 3 && n->ntri == 1 && n->part_kind == PART_TONGUE && n->material == MAT_TONGUE && n->joint == J_JAW);
    KLY_EXPECT(memcmp(&n->scale, &m->scale, sizeof m->scale) == 0 && memcmp(n->bind, m->bind, sizeof(CharBind) * 3) == 0);
    KLY_EXPECT(memcmp(n->uv, m->uv, sizeof(KlyVec2) * 3) == 0 && memcmp(n->tri, m->tri, 12) == 0);
    KLY_EXPECT(n->png_len == sizeof png && memcmp(n->png, png, sizeof png) == 0);
    /* exact at rest: the loaded rest positions are the builder's bits */
    KLY_EXPECT(memcmp(n->rest, m->rest, sizeof(KlyVec3) * 3) == 0);
    for (int i = 0; i < SYS_COUNT; ++i) KLY_EXPECT(i == SYS_TONGUE || l->sys[i].nv == 0);
    kly_char_base_free((KlyCharBase *)l);
    check_round_trip(&core, &anat, &young, false);
    check_corruption(&core, &anat, &young, 500);
    bytes_free(&core, &anat, &young);
    /* a binding past the vertices is refused */
    m->bind[1].c = 10;
    KLY_REQUIRE(char_base2_save(b, &core, &anat, &young));
    KLY_EXPECT(char_base2_load(core.data, core.len) == NULL);
    bytes_free(&core, &anat, &young);
    kly_char_base_free((KlyCharBase *)b);
}

/* The base's vertices (KCB2 numbering) of base.obj group `name`, ascending. */
static void group_verts(const MhBuild *mb, const char *name, U32Vec *out) {
    int32_t g = mh_obj_group(&mb->obj, name);
    for (uint32_t v = 0; v < mb->obj.nv && g >= 0; ++v)
        if (mb->obj.vgroup[v] == g && mb->map[v] >= 0) kly_vec_push(out, (uint32_t)mb->map[v]);
    for (uint32_t i = 1; i < out->len; ++i)
        for (uint32_t k = i; k > 0 && out->data[k - 1] > out->data[k]; --k) {
            uint32_t x = out->data[k];
            out->data[k] = out->data[k - 1];
            out->data[k - 1] = x;
        }
}

static const CharTarget *find_target(const CharBase *b, const char *name) {
    for (uint32_t i = 0; i < b->nt; ++i)
        if (strcmp(b->targets[i].name, name) == 0) return &b->targets[i];
    return NULL;
}

/* The target's delta at vertex v (zero where it has none). */
static KlyVec3 target_delta(const CharBase *b, const CharTarget *t, uint32_t v) {
    for (uint32_t i = 0; i < t->count; ++i)
        if (b->t_idx.data[t->first + i] == v) return b->t_d.data[t->first + i];
    return kly_v3(0, 0, 0);
}

/* The jaw's fitted motion applied to rest position p. */
static KlyVec3 jaw_moved(const CharBase *b, const CharTarget *t, KlyVec3 p) {
    KlyVec3 h = b->j0[J_JAW];
    return kly_v3_add(kly_v3_add(h, cm_rotate(kly_v3_sub(p, h), kly_v3(1, 0, 0), t->jaw_rot)), t->jaw_t);
}

KLY_TEST(charbase_mh_face_units) {
    NEED_MH(s);
    if (!env_dir("KLY_TEST_MH_FACEUNITS")) return;
    const CharBase *b = s->build.base;
    /* every expression, by its engine name, in the core set */
    for (int e = 0; e < KLY_CHAR_EXPRESSION_COUNT; ++e) {
        const CharTarget *t = find_target(b, char_expression_names[e]);
        KLY_EXPECT(t != NULL);
        if (!t) continue;
        KLY_EXPECT(t->kind == TK_EXPRESSION && t->count > 0 && t->deye == 0);
        for (int j = 0; j < J_COUNT; ++j) KLY_EXPECT(t->dj[j].x == 0 && t->dj[j].y == 0 && t->dj[j].z == 0);
        bool jaw = e == EXPR_JAW_OPEN || e == EXPR_JAW_FORWARD || e == EXPR_JAW_LEFT || e == EXPR_JAW_RIGHT;
        if (!jaw) KLY_EXPECT(t->jaw_rot == 0 && t->jaw_t.x == 0 && t->jaw_t.y == 0 && t->jaw_t.z == 0);
    }
    /* the jaw opens: a positive turn about the hinge, and the lower teeth's
     * helper (moved by the target itself) follows the fitted motion within
     * a millimetre over its travel of centimetres */
    const CharTarget *open = find_target(b, "jawOpen");
    KLY_REQUIRE(open);
    KLY_EXPECT(open->jaw_rot > 0.2f && open->jaw_rot < 0.6f);
    U32Vec teeth = { 0 }, tongue = { 0 };
    group_verts(&s->build, "helper-lower-teeth", &teeth);
    group_verts(&s->build, "helper-tongue", &tongue);
    KLY_REQUIRE(teeth.len > 10 && tongue.len > 10);
    float travel = 0, worst = 0;
    for (uint32_t i = 0; i < teeth.len; ++i) {
        uint32_t v = teeth.data[i];
        KlyVec3 d = target_delta(b, open, v), p = b->v0[v];
        travel = fmaxf(travel, kly_v3_len(d));
        worst = fmaxf(worst, kly_v3_dist(kly_v3_add(p, d), jaw_moved(b, open, p)));
        KLY_EXPECT(v >= b->nv); /* a helper */
    }
    KLY_EXPECT(travel > 0.02f && worst < 0.001f);
    /* the side and forward moves */
    const CharTarget *fw = find_target(b, "jawForward"), *jl = find_target(b, "jawLeft"), *jr = find_target(b, "jawRight");
    KLY_REQUIRE(fw && jl && jr);
    KLY_EXPECT(fw->jaw_t.z > 0.004f && fabsf(fw->jaw_rot) < 0.05f);
    KLY_EXPECT(jl->jaw_t.x > 0.004f && jr->jaw_t.x < -0.004f && fabsf(jl->jaw_t.x + jr->jaw_t.x) < 1e-4f);
    /* the tongue's helper moves out with tongueOut */
    const CharTarget *to = find_target(b, "tongueOut");
    KLY_REQUIRE(to);
    float out = 0;
    for (uint32_t i = 0; i < tongue.len; ++i) out = fmaxf(out, target_delta(b, to, tongue.data[i]).z);
    KLY_EXPECT(out > 0.01f);
    /* the jaw's fit survives the file */
    CharBase *l = char_base2_load(s->core.data, s->core.len);
    KLY_REQUIRE(l);
    const CharTarget *lo = find_target(l, "jawOpen");
    KLY_EXPECT(lo && lo->jaw_rot == open->jaw_rot && memcmp(&lo->jaw_t, &open->jaw_t, sizeof lo->jaw_t) == 0);
    kly_char_base_free((KlyCharBase *)l);
    kly_vec_free(&teeth);
    kly_vec_free(&tongue);
}

KLY_TEST(charbase_mh_system) {
    NEED_MH(s);
    if (!env_dir("KLY_TEST_MH_SYSTEM")) return;
    const CharBase *b = s->build.base;
    uint32_t nvh = b->nv + b->nh;
    KLY_REQUIRE(b->sys);
    static const struct {
        int id, kind, material, joint;
    } want[SYS_COUNT] = { { SYS_EYE_L, PART_RIGID, MAT_EYES, J_EYE_L },         { SYS_EYE_R, PART_RIGID, MAT_EYES, J_EYE_R },
                          { SYS_TEETH_UPPER, PART_RIGID, MAT_TEETH, J_HEAD },  { SYS_TEETH_LOWER, PART_JAW, MAT_TEETH, J_JAW },
                          { SYS_TONGUE, PART_TONGUE, MAT_TONGUE, J_JAW },     { SYS_EYELASHES, PART_BOUND, MAT_LASHES, J_HEAD } };
    for (int i = 0; i < SYS_COUNT; ++i) {
        const CharSysMesh *m = &b->sys[want[i].id];
        KLY_EXPECT(m->nv > 50 && m->ntri > 50 && m->rest);
        KLY_EXPECT(m->part_kind == want[i].kind && m->material == want[i].material && m->joint == want[i].joint);
        /* the eyelashes keep their texture */
        KLY_EXPECT((want[i].id == SYS_EYELASHES) == (m->png_len > 1000));
        for (uint32_t v = 0; v < m->nv; ++v) {
            const CharBind *bd = &m->bind[v];
            KLY_EXPECT(bd->kind == BIND_MHCLO && bd->a < nvh && bd->b < nvh && bd->c < nvh);
            KLY_EXPECT(fabsf(bd->u + bd->v + bd->w - 1.0f) < 1e-4f);
        }
        /* exact at rest: the rest positions are the bindings on v0 */
        bool same = true;
        for (uint32_t v = 0; v < m->nv; ++v) {
            KlyVec3 r = attach_mhclo_eval(&m->bind[v], &m->scale, b->v0);
            same = same && memcmp(&r, &m->rest[v], sizeof r) == 0;
        }
        KLY_EXPECT(same);
    }
    /* the eyes centred in their sockets: on the eye joint (the helper
     * eyeball's centre) across, their front about one eyeball radius ahead
     * of it, nothing farther than a radius and a quarter */
    for (int side = 0; side < 2; ++side) {
        const CharSysMesh *m = &b->sys[SYS_EYE_L + side];
        KlyVec3 j = b->j0[side ? J_EYE_R : J_EYE_L], lo = kly_v3(1e9f, 1e9f, 1e9f), hi = kly_v3(-1e9f, -1e9f, -1e9f);
        float far = 0;
        for (uint32_t v = 0; v < m->nv; ++v) {
            KlyVec3 p = m->rest[v];
            lo = kly_v3(fminf(lo.x, p.x), fminf(lo.y, p.y), fminf(lo.z, p.z));
            hi = kly_v3(fmaxf(hi.x, p.x), fmaxf(hi.y, p.y), fmaxf(hi.z, p.z));
            far = fmaxf(far, kly_v3_dist(p, j));
        }
        KLY_EXPECT(fabsf(0.5f * (lo.x + hi.x) - j.x) < 0.0005f && fabsf(0.5f * (lo.y + hi.y) - j.y) < 0.0005f);
        KLY_EXPECT(hi.z - j.z > 0.8f * b->eye_r0 && hi.z - j.z < 1.3f * b->eye_r0);
        KLY_EXPECT(far < 1.25f * b->eye_r0);
        KLY_EXPECT(side ? j.x < 0 : j.x > 0);
        U32Vec h = { 0 };
        group_verts(&s->build, side ? "helper-r-eye" : "helper-l-eye", &h);
        KlyVec3 c = kly_v3(0, 0, 0);
        for (uint32_t i = 0; i < h.len; ++i) c = kly_v3_add(c, b->v0[h.data[i]]);
        if (h.len) c = kly_v3_scale(c, 1.0f / (float)h.len);
        KLY_EXPECT(h.len > 0 && kly_v3_dist(c, j) < 0.0002f);
        kly_vec_free(&h);
        for (uint32_t v = 0; v < m->nv; ++v) KLY_EXPECT(m->uv[v].x >= (side ? 0.5f : 0.0f) && m->uv[v].x <= (side ? 1.0f : 0.5f));
    }
    /* the upper teeth above the lower */
    float yu = 0, yl = 0;
    for (uint32_t v = 0; v < b->sys[SYS_TEETH_UPPER].nv; ++v) yu += b->sys[SYS_TEETH_UPPER].rest[v].y;
    for (uint32_t v = 0; v < b->sys[SYS_TEETH_LOWER].nv; ++v) yl += b->sys[SYS_TEETH_LOWER].rest[v].y;
    KLY_EXPECT(yu / (float)b->sys[SYS_TEETH_UPPER].nv > yl / (float)b->sys[SYS_TEETH_LOWER].nv);
    /* following a morph: on the body moved by jawOpen, the tongue (bound
     * vertex for vertex to its helper) lands exactly on the moved helper;
     * and everything follows a translation of the whole body. (The teeth's
     * offsets, up to 4 cm, don't turn with the jaw: the bake moves the
     * lower teeth rigidly with the jaw's fit instead.) */
    const CharTarget *open = find_target(b, "jawOpen");
    if (open) {
        KlyVec3 *p = kly_alloc(sizeof(KlyVec3) * nvh);
        memcpy(p, b->v0, sizeof(KlyVec3) * nvh);
        for (uint32_t i = 0; i < open->count; ++i) {
            uint32_t v = b->t_idx.data[open->first + i];
            p[v] = kly_v3_add(p[v], b->t_d.data[open->first + i]);
        }
        const CharSysMesh *m = &b->sys[SYS_TONGUE];
        bool exact = true;
        float moved = 0;
        for (uint32_t v = 0; v < m->nv; ++v) {
            const CharBind *bd = &m->bind[v];
            KlyVec3 q = attach_mhclo_eval(bd, &m->scale, p);
            if (bd->a == bd->b && bd->a == bd->c && bd->u == 1.0f) exact = exact && q.x == p[bd->a].x && q.y == p[bd->a].y && q.z == p[bd->a].z;
            moved = fmaxf(moved, kly_v3_dist(q, m->rest[v]));
        }
        KLY_EXPECT(exact && moved > 0.005f);
        KlyVec3 T = kly_v3(0.01f, -0.02f, 0.03f);
        for (uint32_t v = 0; v < nvh; ++v) p[v] = kly_v3_add(b->v0[v], T);
        for (int i = 0; i < SYS_COUNT; ++i) {
            const CharSysMesh *n = &b->sys[i];
            for (uint32_t v = 0; v < n->nv; ++v)
                if (kly_v3_dist(attach_mhclo_eval(&n->bind[v], &n->scale, p), kly_v3_add(n->rest[v], T)) > 1e-5f) {
                    kly_test_fail(__FILE__, __LINE__, "system mesh %d vertex %u: does not follow a translation", i, v);
                    break;
                }
        }
        kly_free(p);
    }
    /* the meshes survive the file, their rest positions bit for bit */
    CharBase *l = char_base2_load(s->core.data, s->core.len);
    KLY_REQUIRE(l);
    KLY_REQUIRE(l->sys);
    for (int i = 0; i < SYS_COUNT; ++i) {
        const CharSysMesh *a = &b->sys[i], *c = &l->sys[i];
        KLY_EXPECT(a->nv == c->nv && a->ntri == c->ntri && memcmp(a->bind, c->bind, sizeof(CharBind) * a->nv) == 0);
        KLY_EXPECT(memcmp(a->rest, c->rest, sizeof(KlyVec3) * a->nv) == 0 && memcmp(a->tri, c->tri, 12 * (size_t)a->ntri) == 0);
    }
    kly_char_base_free((KlyCharBase *)l);
}

/* ---- authored wear (M3) ---- */

/* A small item on the small base: its file round-trips, seam copies weld,
 * and broken files are refused. */
KLY_TEST(charbase_wear_file_small) {
    CharWear w = { 0 };
    snprintf(w.desc.id, sizeof w.desc.id, "test_shirt");
    snprintf(w.desc.label, sizeof w.desc.label, "Test shirt");
    snprintf(w.desc.author, sizeof w.desc.author, "someone");
    snprintf(w.desc.licence, sizeof w.desc.licence, "CC0");
    snprintf(w.desc.diffuse, sizeof w.desc.diffuse, "test_shirt_diffuse.png");
    w.desc.kind = KLY_CHAR_WEAR_CLOTHING, w.desc.layer = 50, w.desc.core_hash = 0x77;
    w.scale = (CharBindScale){ { 0, 0, 0 }, { 1, 2, 4 }, { 0.2f, 0.2f, 0.2f } };
    CharBind bind[4];
    KlyVec2 uv[4];
    for (uint32_t i = 0; i < 4; ++i) {
        bind[i] = (CharBind){ .kind = BIND_MHCLO, .a = i % 3, .b = 8, .c = 9, .u = 0.5f, .v = 0.25f, .w = 0.25f, .off = { 0, 0, 0.01f } };
        uv[i] = kly_v2(0.25f * (float)i, 0.5f);
    }
    bind[3] = bind[0]; /* a seam copy of vertex 0 */
    uint32_t tri[6] = { 0, 1, 2, 3, 2, 1 }, hide[3] = { 1, 2, 4 };
    w.nv = 4, w.ntri = 2, w.nhide = 3, w.bind = bind, w.uv = uv, w.tri = tri, w.hide = hide;
    KlyStrBuf bytes = { 0 };
    char_wear_write(&w, &bytes);
    const char *why = NULL;
    CharWear *l = char_wear_load(bytes.data, bytes.len, 0x77, 10, 6, &why);
    KLY_REQUIRE(l);
    KLY_EXPECT(!strcmp(l->desc.id, "test_shirt") && !strcmp(l->desc.label, "Test shirt") && l->desc.layer == 50);
    KLY_EXPECT(!strcmp(l->desc.diffuse, "test_shirt_diffuse.png") && l->desc.normal[0] == 0 && l->desc.kind == KLY_CHAR_WEAR_CLOTHING);
    KLY_EXPECT(l->nv == 4 && l->ntri == 2 && l->nhide == 3 && memcmp(l->bind, bind, sizeof bind) == 0);
    KLY_EXPECT(memcmp(l->uv, uv, sizeof uv) == 0 && memcmp(l->tri, tri, sizeof tri) == 0 && memcmp(l->hide, hide, sizeof hide) == 0);
    KLY_EXPECT(memcmp(&l->scale, &w.scale, sizeof w.scale) == 0);
    KLY_EXPECT(l->weld[0] == 0 && l->weld[1] == 1 && l->weld[2] == 2 && l->weld[3] == 0);
    /* the same item, the same bytes */
    KlyStrBuf again = { 0 };
    char_wear_write(l, &again);
    KLY_EXPECT(again.len == bytes.len && memcmp(again.data, bytes.data, bytes.len) == 0);
    kly_sb_free(&again);
    char_wear_free(l);
    /* another core, vertices or faces it doesn't have, truncations */
    KLY_EXPECT(char_wear_load(bytes.data, bytes.len, 0x78, 10, 6, &why) == NULL && why);
    KLY_EXPECT(char_wear_load(bytes.data, bytes.len, 0x77, 9, 6, NULL) == NULL);
    KLY_EXPECT(char_wear_load(bytes.data, bytes.len, 0x77, 10, 4, NULL) == NULL);
    for (uint32_t i = 0; i < 61; ++i) {
        size_t cut = bytes.len * i / 61;
        CharWear *t = char_wear_load(bytes.data, cut, 0x77, 10, 6, NULL);
        KLY_EXPECT(t == NULL);
        char_wear_free(t);
    }
    /* fuzzed bytes: refused or valid, never out of range */
    uint8_t *buf = kly_alloc(bytes.len);
    uint64_t rng = 0x5eed;
    for (int round = 0; round < 2000; ++round) {
        memcpy(buf, bytes.data, bytes.len);
        for (int k = 0; k < 3; ++k) {
            rng = rng * 6364136223846793005ull + 1442695040888963407ull;
            buf[(rng >> 33) % bytes.len] ^= (uint8_t)(1u << ((rng >> 20) & 7));
        }
        CharWear *t = char_wear_load(buf, bytes.len, 0, 10, 6, NULL);
        if (t) {
            for (uint32_t i = 0; i < t->nv; ++i) KLY_EXPECT(t->bind[i].a < 10 && t->bind[i].b < 10 && t->bind[i].c < 10 && t->weld[i] <= i);
            for (uint32_t i = 0; i < 3 * t->ntri; ++i) KLY_EXPECT(t->tri[i] < t->nv);
            for (uint32_t i = 0; i < t->nhide; ++i) KLY_EXPECT(t->hide[i] < 6);
        }
        char_wear_free(t);
    }
    kly_free(buf);
    kly_sb_free(&bytes);
}

/* The wear list's items converted by klyto-charbase (the build's character
 * folder) and here: the same bytes, loadable on the core base, within the
 * size budget, listed by the library. */
#define WEAR_BUDGET (30u << 20)

static const char g_wear_test_list[] = "# two items of tools/charbase/wear.list\n"
                                       "female_sportsuit01  clothing  clothes/female_sportsuit01/female_sportsuit01\n"
                                       "short03 hair hair/short03/short03\n";

KLY_TEST_SLOW(charbase_mh_wear) {
    NEED_MH(s);
    const char *sys = env_dir("KLY_TEST_MH_SYSTEM");
    if (!sys) return;
    const CharBase *b = s->build.base;
    CharBase *core = char_base2_load(s->core.data, s->core.len);
    KLY_REQUIRE(core);
    uint64_t hash = core->hash;
    MhWearOut w;
    char err[512] = "";
    bool ok = mh_wear_convert(s->build.base, hash, sys, g_wear_test_list, sizeof g_wear_test_list - 1, &w, err, sizeof err);
    if (!ok) kly_test_fail(__FILE__, __LINE__, "wear conversion: %s", err);
    KLY_REQUIRE(ok);
    /* the files: each item's .kwear and its textures (PNG) */
    CharWear *suit = NULL, *hair = NULL;
    for (uint32_t i = 0; i < w.files.len; ++i) {
        const MhWearFile *f = &w.files.data[i];
        size_t n = strlen(f->name);
        if (n > 4 && !strcmp(f->name + n - 4, ".png")) {
            KLY_EXPECT(f->bytes.len > 8 && !memcmp(f->bytes.data, "\x89PNG", 4));
            continue;
        }
        CharWear *x = char_wear_load(f->bytes.data, f->bytes.len, hash, b->nv + b->nh, b->nf, NULL);
        KLY_EXPECT(x != NULL);
        if (!x) continue;
        if (!strcmp(x->desc.id, "female_sportsuit01")) suit = x;
        else if (!strcmp(x->desc.id, "short03")) hair = x;
        else char_wear_free(x);
    }
    KLY_REQUIRE(suit && hair);
    KLY_EXPECT(suit->desc.kind == KLY_CHAR_WEAR_CLOTHING && hair->desc.kind == KLY_CHAR_WEAR_HAIR);
    KLY_EXPECT(suit->desc.layer == 50 && suit->desc.diffuse[0] && suit->desc.normal[0] && hair->desc.diffuse[0]);
    KLY_EXPECT(suit->desc.author[0] && !strncmp(suit->desc.licence, "CC0", 3) && strstr(suit->desc.label, "Sport"));
    KLY_EXPECT(suit->nv > 1000 && suit->ntri > 1000 && suit->nhide > 1000 && suit->nhide < b->nf);
    KLY_EXPECT(strstr(kly_sb_cstr(&w.licences), "female_sportsuit01") && strstr(kly_sb_cstr(&w.licences), "Copyright"));
    /* following the body's skinning: the hair rides the head and, at the
     * nape where it is bound to the neck's skin, the neck (short03: 97% of
     * its vertices over 0.9 on the two, the head the largest share on 94%) */
    uint32_t head = 0, head_most = 0;
    for (uint32_t v = 0; v < hair->nv; ++v) {
        CharSkinW sk;
        char_wear_skin(b, &hair->bind[v], &sk);
        float sum = sk.w[0] + sk.w[1] + sk.w[2] + sk.w[3], hw = 0;
        KLY_EXPECT(fabsf(sum - 1.0f) < 1e-4f && sk.w[0] >= sk.w[1] && sk.w[1] >= sk.w[2] && sk.w[2] >= sk.w[3]);
        for (int k = 0; k < 4; ++k) hw += sk.j[k] == J_HEAD || sk.j[k] == J_NECK ? sk.w[k] : 0;
        head += hw > 0.9f;
        head_most += sk.j[0] == J_HEAD;
    }
    KLY_EXPECT(head >= hair->nv * 95 / 100 && head_most >= hair->nv * 9 / 10);
    /* following a morph: the shape target that moves the hair's bound
     * vertices most; each hair vertex moves with them (the binding on the
     * moved body less on the rest), within a quarter of the largest move
     * plus a millimetre of the weighted body delta */
    uint32_t nvh = b->nv + b->nh, best = UINT32_MAX;
    float best_sum = 0;
    KlyVec3 *dd = kly_calloc(nvh, sizeof(KlyVec3));
    for (uint32_t t = 0; t < b->nt; ++t) {
        const CharTarget *tg = &b->targets[t];
        if (tg->kind != TK_SHAPE) continue;
        for (uint32_t i = 0; i < tg->count; ++i) dd[b->t_idx.data[tg->first + i]] = b->t_d.data[tg->first + i];
        float sum = 0;
        for (uint32_t v = 0; v < hair->nv; ++v) sum += kly_v3_len(dd[hair->bind[v].a]);
        for (uint32_t i = 0; i < tg->count; ++i) dd[b->t_idx.data[tg->first + i]] = kly_v3(0, 0, 0);
        if (sum > best_sum) best_sum = sum, best = t;
    }
    KLY_REQUIRE(best != UINT32_MAX);
    const CharTarget *tg = &b->targets[best];
    KlyVec3 *p = kly_alloc(sizeof(KlyVec3) * nvh);
    memcpy(p, b->v0, sizeof(KlyVec3) * nvh);
    for (uint32_t i = 0; i < tg->count; ++i) {
        uint32_t v = b->t_idx.data[tg->first + i];
        dd[v] = b->t_d.data[tg->first + i];
        p[v] = kly_v3_add(p[v], dd[v]);
    }
    float most = 0, worst = 0;
    for (uint32_t v = 0; v < hair->nv; ++v) {
        const CharBind *bd = &hair->bind[v];
        KlyVec3 want = kly_v3_add(kly_v3_add(kly_v3_scale(dd[bd->a], bd->u), kly_v3_scale(dd[bd->b], bd->v)), kly_v3_scale(dd[bd->c], bd->w));
        KlyVec3 got = kly_v3_sub(attach_mhclo_eval(bd, &hair->scale, p), attach_mhclo_eval(bd, &hair->scale, b->v0));
        most = fmaxf(most, kly_v3_len(want));
        worst = fmaxf(worst, kly_v3_dist(got, want));
    }
    KLY_EXPECT(most > 0.001f && worst < 0.25f * most + 0.001f);
    kly_free(p);
    kly_free(dd);
    char_wear_free(suit);
    char_wear_free(hair);
    /* klyto-charbase's files: the same bytes for these two, every listed
     * item loadable, the whole set within the budget, the library lists it */
    const char *dir = env_dir("KLY_TEST_CHAR_BASE");
    if (dir) {
        char wdir[700];
        snprintf(wdir, sizeof wdir, "%s/wear", dir);
        KlyPathList files = { 0 };
        KLY_EXPECT(kly_fs_list(wdir, &files));
        uint64_t total = 0;
        uint32_t items = 0;
        for (uint32_t i = 0; i < files.len; ++i) {
            char path[1024];
            snprintf(path, sizeof path, "%s/%s", wdir, files.data[i]);
            size_t n = 0;
            char *data = kly_fs_read(path, &n);
            KLY_EXPECT(data != NULL);
            total += n;
            for (uint32_t k = 0; data && k < w.files.len; ++k)
                if (!strcmp(w.files.data[k].name, files.data[i]))
                    KLY_EXPECT(n == w.files.data[k].bytes.len && !memcmp(data, w.files.data[k].bytes.data, n));
            size_t len = strlen(files.data[i]);
            if (data && len > 6 && !strcmp(files.data[i] + len - 6, ".kwear")) {
                items++;
                CharWear *x = char_wear_load(data, n, hash, nvh, b->nf, NULL);
                KLY_EXPECT(x != NULL);
                char_wear_free(x);
            }
            kly_free(data);
        }
        kly_fs_list_free(&files);
        kly_log_info("wear: %u items, %llu bytes", items, (unsigned long long)total);
        KLY_EXPECT(items >= 8 && total <= WEAR_BUDGET);
        KlyCharLibrary *lib = kly_char_library_create();
        kly_char_library_scan(lib, dir, hash);
        KLY_EXPECT(kly_char_library_wear_count(lib) == items);
        const KlyCharWearDesc *lw = kly_char_library_find_wear(lib, "ponytail01");
        KLY_EXPECT(lw && lw->kind == KLY_CHAR_WEAR_HAIR && lw->diffuse[0]);
        kly_char_library_close(lib);
    }
    mh_wear_out_free(&w);
    kly_char_base_free((KlyCharBase *)core);
}

/* The wear in a full bake (the two items above, converted into a library
 * of their own): each item a material of its own with its texture and
 * tint, the hair an alpha card in place of the hair style, the body's
 * faces under them left out, their vertices skinned as the skin they're
 * bound to and following the live shape morphs as a re-bake places them;
 * a part that conflicts with an item drops it. */
static uint32_t submesh_indices(const KlyCharBake *o, const char *material) {
    int32_t m = kly_char_bake_find_material(o, material);
    for (uint32_t i = 0; m >= 0 && i < o->submesh_count; ++i)
        if (o->submeshes[i].material == (uint32_t)m) return o->submeshes[i].index_count;
    return 0;
}

static const KlySubmesh *find_submesh(const KlyCharBake *o, const char *material) {
    int32_t m = kly_char_bake_find_material(o, material);
    for (uint32_t i = 0; m >= 0 && i < o->submesh_count; ++i)
        if (o->submeshes[i].material == (uint32_t)m) return &o->submeshes[i];
    return NULL;
}

static void repo_path(const char *rel, char *out, size_t cap);

KLY_TEST_SLOW(charbase_mh_wear_bake) {
    NEED_MH(s);
    const char *sys = env_dir("KLY_TEST_MH_SYSTEM");
    if (!sys) return;
    CharBase *core = char_base2_load(s->core.data, s->core.len);
    KLY_REQUIRE(core);
    const KlyCharBase *base = (const KlyCharBase *)core;
    MhWearOut w;
    char err[512] = "";
    bool ok = mh_wear_convert(s->build.base, core->hash, sys, g_wear_test_list, sizeof g_wear_test_list - 1, &w, err, sizeof err);
    if (!ok) kly_test_fail(__FILE__, __LINE__, "wear conversion: %s", err);
    KLY_REQUIRE(ok);
    /* the library: the files under <tmp>/wear_bake/wear, and a part that
     * can't be worn with the hair */
    char dir[600], sub[700], path[900];
    snprintf(dir, sizeof dir, "%s/wear_bake", kly_test_tmpdir());
    snprintf(sub, sizeof sub, "%s/wear", dir);
    KLY_REQUIRE(kly_fs_mkdirs(sub));
    CharWear *suit = NULL, *hair = NULL;
    for (uint32_t i = 0; i < w.files.len; ++i) {
        const MhWearFile *f = &w.files.data[i];
        snprintf(path, sizeof path, "%s/%s", sub, f->name);
        KLY_REQUIRE(kly_fs_write(path, f->bytes.data, f->bytes.len));
        CharWear *x = strstr(f->name, ".kwear") ? char_wear_load(f->bytes.data, f->bytes.len, core->hash, core->nv + core->nh, core->nf, NULL) : NULL;
        if (x && !strcmp(x->desc.id, "female_sportsuit01")) suit = x;
        else if (x && !strcmp(x->desc.id, "short03")) hair = x;
        else char_wear_free(x);
    }
    KLY_REQUIRE(suit && hair);
    snprintf(sub, sizeof sub, "%s/parts", dir);
    KLY_REQUIRE(kly_fs_mkdirs(sub));
    KlyCharPartDesc pd = { 0 };
    snprintf(pd.id, sizeof pd.id, "test_horns");
    snprintf(pd.label, sizeof pd.label, "Horns");
    pd.conflict_count = 1;
    snprintf(pd.conflicts[0], sizeof pd.conflicts[0], "short03");
    pd.kind = KLY_CHAR_PART_ADDON;
    pd.core_hash = core->hash;
    /* (a whole part: one triangle on the body's first face) */
    CharPartFile pf = { .desc = pd, .nv = 3, .ntri = 1 };
    CharBind pb[3];
    KlyVec2 puv[3] = { { 0, 0 }, { 1, 0 }, { 0, 1 } };
    uint32_t ptri[3] = { 0, 1, 2 };
    for (int i = 0; i < 3; ++i)
        pb[i] = (CharBind){ .kind = BIND_TRIANGLE, .a = core->quads[0], .b = core->quads[1], .c = core->quads[2], .u = i == 1 ? 1.0f : 0.0f,
                            .v = i == 2 ? 1.0f : 0.0f, .off = { 0.002f, 0, 0 } };
    pf.bind = pb, pf.uv = puv, pf.tri = ptri;
    KlyStrBuf part = { 0 };
    char_part_write(&pf, &part);
    CharPartFile *pback = char_part_load(part.data, part.len, core->hash, core->nv, NULL);
    KLY_EXPECT(pback != NULL);
    char_part_free(pback);
    snprintf(path, sizeof path, "%s/test_horns.kpb", sub);
    KLY_REQUIRE(kly_fs_write(path, part.data, part.len));
    kly_sb_free(&part);
    KlyCharLibrary *lib = kly_char_library_create();
    kly_char_library_scan(lib, dir, core->hash);
    KLY_REQUIRE(kly_char_library_find_wear(lib, "short03") && kly_char_library_find_wear(lib, "female_sportsuit01"));

    KlyCharBakeOptions opt = { .gates = kly_char_gates_default(), .texture_size = 256 };
    KlyCharBaker *bk = kly_char_baker_create(base);
    kly_char_baker_set_library(bk, lib);
    KlyCharacter c;
    kly_char_init(&c);
    /* shape sliders that are live morphs (body fat, muscle and the
     * skeletal ones aren't): the suit, bound to the tights helper, moves
     * up to about 24 mm with them */
    c.shape.chest_width = 0.8f;
    c.shape.waist_width = -0.6f;
    c.shape.fat_hips = 0.7f;
    c.shape.fat_abdomen = 0.6f;
    kly_char_baker_update(bk, &c, &opt);
    const KlyCharBake *o = kly_char_baker_result(bk);
    KLY_REQUIRE(o);
    uint32_t body0 = submesh_indices(o, "skin") + submesh_indices(o, "mouth");
    KLY_EXPECT(kly_char_bake_find_material(o, "wear.short03") < 0);
    /* the system eyelashes, an alpha card with their texture */
    int32_t lm = kly_char_bake_find_material(o, "eyelashes");
    KLY_EXPECT(lm >= 0 && o->materials[lm].texture >= 0 && (o->materials[lm].desc.flags & KLY_RENDER_MATERIAL_ALPHA_MASK));

    /* worn: the suit tinted, the hair */
    KLY_REQUIRE(kly_char_add_wear(&c, lib, "female_sportsuit01") && kly_char_add_wear(&c, lib, "short03"));
    KlyVec3 tint = kly_v3(0.5f, 0.25f, 1.0f);
    c.wear.data[kly_char_find_wear(&c, "female_sportsuit01")].tint = tint;
    kly_char_baker_update(bk, &c, &opt);
    o = kly_char_baker_result(bk);
    int32_t sm = kly_char_bake_find_material(o, "wear.female_sportsuit01"), hm = kly_char_bake_find_material(o, "wear.short03");
    KLY_REQUIRE(sm >= 0 && hm >= 0);
    const KlyMaterialDesc *sd = &o->materials[sm].desc, *hd = &o->materials[hm].desc;
    KLY_EXPECT(o->materials[sm].texture >= 0 && o->materials[hm].texture >= 0 && o->materials[sm].normal_texture >= 0);
    KLY_EXPECT(sd->base_color.z > sd->base_color.x && sd->base_color.x > sd->base_color.y && fabsf(sd->base_color.z - 1.0f) < 1e-5f);
    KLY_EXPECT((hd->flags & KLY_RENDER_MATERIAL_ALPHA_MASK) && (hd->flags & KLY_RENDER_MATERIAL_HAIR) && hd->base_color.x == 1.0f);
    KLY_EXPECT(sm < hm); /* drawn by layer: the suit (50) under the hair */
    KLY_EXPECT(kly_char_bake_find_material(o, "hair.locks") < 0); /* the hair style is under the item */
    KLY_EXPECT_EQ_U64(submesh_indices(o, "wear.female_sportsuit01"), 3 * suit->ntri);
    KLY_EXPECT_EQ_U64(submesh_indices(o, "wear.short03"), 3 * hair->ntri);
    /* the body under them left out */
    uint8_t *hid = kly_calloc(core->nf, 1);
    uint32_t nhid = 0;
    for (uint32_t i = 0; i < suit->nhide; ++i) nhid += !hid[suit->hide[i]], hid[suit->hide[i]] = 1;
    for (uint32_t i = 0; i < hair->nhide; ++i) nhid += !hid[hair->hide[i]], hid[hair->hide[i]] = 1;
    kly_free(hid);
    KLY_EXPECT(nhid > 1000);
    KLY_EXPECT_EQ_U64(submesh_indices(o, "skin") + submesh_indices(o, "mouth"), body0 - 6 * nhid);
    /* the suit's vertices: skinned as their skin (the first vertex its
     * triangles name is the part's first) */
    const KlySubmesh *ss = find_submesh(o, "wear.female_sportsuit01");
    KLY_REQUIRE(ss);
    uint32_t first = UINT32_MAX, lo = UINT32_MAX;
    for (uint32_t i = 0; i < ss->index_count; ++i) first = KLY_MIN(first, o->indices[ss->first_index + i]);
    for (uint32_t i = 0; i < 3 * suit->ntri; ++i) lo = KLY_MIN(lo, suit->tri[i]);
    first -= lo;
    KLY_REQUIRE(first + suit->nv <= o->vertex_count);
    uint32_t skin_bad = 0;
    for (uint32_t v = 0; v < suit->nv; ++v) {
        CharSkinW sk;
        char_wear_skin(core, &suit->bind[v], &sk);
        for (int k = 0; k < 4; ++k) skin_bad += o->joints[first + v][k] != sk.j[k] || o->weights[first + v][k] != sk.w[k];
    }
    KLY_EXPECT_EQ_U64(skin_bad, 0);
    /* following the live shapes: the live bake with its morphs applied is
     * where the plain bake puts the suit (measured: within a micrometre) */
    KlyVec3 *plain = kly_alloc(sizeof(KlyVec3) * o->vertex_count);
    memcpy(plain, o->positions, sizeof(KlyVec3) * o->vertex_count);
    uint32_t nplain = o->vertex_count;
    c.live_morphs = true;
    kly_char_baker_update(bk, &c, &opt);
    o = kly_char_baker_result(bk);
    KLY_REQUIRE(o->vertex_count == nplain);
    KlyVec3 *moved = kly_alloc(sizeof(KlyVec3) * o->vertex_count);
    kly_char_bake_apply_morphs(o, NULL, moved);
    float worst = 0, most = 0;
    for (uint32_t v = 0; v < suit->nv; ++v) {
        worst = fmaxf(worst, kly_v3_dist(moved[first + v], plain[first + v]));
        most = fmaxf(most, kly_v3_dist(moved[first + v], o->positions[first + v]));
    }
    kly_log_info("wear bake: the suit's vertices move up to %.2f mm with the live shapes, %.3f mm from the plain bake", most * 1e3f,
                 worst * 1e3f);
    KLY_EXPECT(most > 0.005f && worst < 0.001f);
    kly_free(moved);
    kly_free(plain);
    /* the creator's garments under the suit: a T-shirt and the underwear
     * cover lose their triangles over the body faces the suit hides (those
     * over the rest stay), a garment the suit covers whole isn't drawn;
     * the same again on a second bake (deterministic) */
    {
        c.live_morphs = false;
        KlyCharGarment tee = { KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.2f, 0.4f, 0.6f), KLY_CHAR_FABRIC_DEFAULT };
        kly_vec_push(&c.garments, tee);
        KlyCharBakeOptions uo = opt;
        uo.gates.cover = KLY_CHAR_COVER_UNDERWEAR;
        uint8_t *worn = kly_calloc(core->nf, 1);
        for (uint32_t i = 0; i < suit->nhide; ++i) worn[suit->hide[i]] = 1;
        for (uint32_t i = 0; i < hair->nhide; ++i) worn[hair->hide[i]] = 1;
        static const struct { KlyCharGarmentKind kind; const char *mat; } gs[] = { { KLY_CHAR_GARMENT_TSHIRT, "garment.tshirt" },
                                                                                    { KLY_CHAR_GARMENT_BRIEFS, "garment.briefs" } };
        uint32_t want[2], all[2];
        for (int g = 0; g < 2; ++g) {
            CharAttach a;
            KLY_REQUIRE(attach_garment(core, gs[g].kind, 0, &a));
            KLY_REQUIRE(a.tri_face.len * 3 == a.tri.len);
            uint32_t kept = 0, own = 0;
            for (uint32_t t = 0; t < a.tri_face.len; ++t) {
                uint32_t f = a.tri_face.data[t];
                own += f != UINT32_MAX && !worn[f];
                kept += f == UINT32_MAX || !worn[f];
            }
            all[g] = a.tri_face.len;
            want[g] = own ? 3 * kept : 0;
            attach_free(&a);
        }
        kly_free(worn);
        KlyVec3 *first_run = NULL;
        uint32_t first_nv = 0;
        for (int run = 0; run < 2; ++run) {
            kly_char_baker_update(bk, &c, &uo);
            o = kly_char_baker_result(bk);
            for (int g = 0; g < 2; ++g) {
                uint32_t got = submesh_indices(o, gs[g].mat);
                if (!run) kly_log_info("wear bake: %s under the suit draws %u of its %u triangles", gs[g].mat, got / 3, all[g]);
                KLY_EXPECT_EQ_U64(got, want[g]);
            }
            if (!run) {
                first_nv = o->vertex_count;
                first_run = kly_alloc(sizeof(KlyVec3) * first_nv);
                memcpy(first_run, o->positions, sizeof(KlyVec3) * first_nv);
            } else {
                KLY_EXPECT(o->vertex_count == first_nv && !memcmp(first_run, o->positions, sizeof(KlyVec3) * first_nv));
            }
        }
        KLY_EXPECT(want[0] < 3 * all[0]);
        /* what is left of the T-shirt goes under the suit: no vertex of it
         * over a suit triangle facing the way it does (within 2 cm, not past
         * the suit's edge) is outside that triangle */
        const KlySubmesh *ts = find_submesh(o, "garment.tshirt"), *su = find_submesh(o, "wear.female_sportsuit01");
        KLY_REQUIRE(ts && su);
        uint8_t *seen = kly_calloc(o->vertex_count, 1);
        uint32_t outside = 0, under = 0, checked = 0;
        for (uint32_t i = 0; i < ts->index_count; ++i) {
            uint32_t v = o->indices[ts->first_index + i];
            if (seen[v]) continue;
            seen[v] = 1;
            checked++;
            KlyVec3 p = o->positions[v], gn = o->normals[v];
            float best = 0.02f * 0.02f;
            KlyVec3 q = p, fn = { 0 };
            for (uint32_t t = 0; t + 2 < su->index_count; t += 3) {
                const uint32_t *ti = &o->indices[su->first_index + t];
                KlyVec3 a = o->positions[ti[0]], bb = o->positions[ti[1]], cc = o->positions[ti[2]];
                float u, vv;
                KlyVec3 cq = test_part_tri_closest(p, a, bb, cc, &u, &vv);
                float d2 = kly_v3_len2(kly_v3_sub(p, cq));
                if (d2 >= best) continue;
                best = d2, q = cq, fn = kly_v3_norm(kly_v3_cross(kly_v3_sub(bb, a), kly_v3_sub(cc, a)));
                /* (outward: the suit's own vertex normals) */
                KlyVec3 sn = kly_v3_add(kly_v3_add(o->normals[ti[0]], o->normals[ti[1]]), o->normals[ti[2]]);
                if (kly_v3_dot(fn, sn) < 0) fn = kly_v3_scale(fn, -1.0f);
            }
            if (kly_v3_len2(fn) == 0) continue;
            /* (the T-shirt's normal either way: it folds where it goes under) */
            float facing = fabsf(kly_v3_dot(fn, gn));
            KlyVec3 d = kly_v3_sub(p, q);
            float side = kly_v3_dot(d, fn), dl = kly_v3_len(d);
            if (facing < 0.7f || (dl > 1e-6f && fabsf(side) < 0.95f * dl)) continue;
            if (side > 0) outside++;
            else under++;
        }
        kly_free(seen);
        kly_log_info("wear bake: of the T-shirt's %u vertices left, %u are under the suit, %u outside it", checked, under, outside);
        KLY_EXPECT(under > 0);
        KLY_EXPECT_EQ_U64(outside, 0);
        /* with live shapes the same: at the bake's weights and after a
         * weight edit (pushed again there), within 0.5 mm of a re-bake */
        uint32_t ts_first = ts->first_index, ts_count = ts->index_count;
        c.live_morphs = true;
        kly_char_baker_update(bk, &c, &uo);
        o = kly_char_baker_result(bk);
        KLY_REQUIRE(o->vertex_count == first_nv);
        ts = find_submesh(o, "garment.tshirt");
        KLY_REQUIRE(ts && ts->first_index == ts_first && ts->index_count == ts_count);
        KlyVec3 *live = kly_alloc(sizeof(KlyVec3) * first_nv);
        for (int step = 0; step < 2; ++step) {
            if (step) {
                c.shape.chest_width = 0.5f;
                c.shape.fat_hips = 0.4f;
                uint32_t dirty = kly_char_baker_update(bk, &c, &uo);
                KLY_EXPECT_EQ_INT(dirty & ~(uint32_t)KLY_CHAR_DIRTY_CREASES, KLY_CHAR_DIRTY_MORPH_WEIGHTS);
                o = kly_char_baker_result(bk);
            }
            kly_char_bake_apply_morphs(o, NULL, live);
            /* the re-bake at these weights */
            KlyCharBaker *rb = kly_char_baker_create(base);
            kly_char_baker_set_library(rb, lib);
            c.live_morphs = false;
            kly_char_baker_update(rb, &c, &uo);
            c.live_morphs = true;
            const KlyCharBake *r = kly_char_baker_result(rb);
            float far = 0;
            if (r->vertex_count != first_nv) far = 1e9f;
            for (uint32_t i = 0; far < 1e9f && i < ts_count; ++i) {
                uint32_t v = o->indices[ts_first + i];
                far = fmaxf(far, kly_v3_dist(live[v], r->positions[v]));
            }
            kly_log_info("wear bake: the T-shirt under the suit with live shapes (%s) is within %.3f mm of a re-bake",
                         step ? "after a weight edit" : "at the bake's weights", far * 1e3f);
            KLY_EXPECT(far < 0.0005f);
            kly_char_baker_destroy(rb);
        }
        kly_free(live);
        kly_free(first_run);
        c.shape.chest_width = 0.8f;
        c.shape.fat_hips = 0.7f;
        c.live_morphs = false;
        /* without the suit, the whole T-shirt */
        int32_t si = kly_char_find_wear(&c, "female_sportsuit01");
        KLY_REQUIRE(si >= 0);
        KlyCharWear keep = c.wear.data[si];
        c.wear.data[si] = c.wear.data[c.wear.len - 1];
        c.wear.len--;
        kly_char_baker_update(bk, &c, &uo);
        o = kly_char_baker_result(bk);
        KLY_EXPECT(submesh_indices(o, "garment.tshirt") > want[0]);
        kly_vec_push(&c.wear, keep);
        c.garments.len = 0;
    }
    /* goat legs under the suit: the suit is cut round the knee rings'
     * holes (char_wear_cut: below the knees gone, a smooth edge just past
     * each ring), the rest kept */
    {
        char gsrc[600], pdir[700];
        repo_path("assets/character/parts/goat_legs", gsrc, sizeof gsrc);
        if (!kly_fs_is_dir(gsrc)) {
            kly_log_info("test_charbase: no %s: goat legs under the suit not checked", gsrc);
        } else {
            KlyStrBuf gk = { 0 };
            char perr[512];
            bool gok = part_compile(core, gsrc, &gk, perr, sizeof perr);
            if (!gok) kly_log_info("part goat_legs: %s", perr);
            KLY_REQUIRE(gok);
            snprintf(pdir, sizeof pdir, "%s/wear_goat", kly_test_tmpdir());
            snprintf(path, sizeof path, "%s/parts", pdir);
            KLY_REQUIRE(kly_fs_mkdirs(path));
            snprintf(path, sizeof path, "%s/parts/goat_legs.kpb", pdir);
            KLY_REQUIRE(kly_fs_write(path, gk.data, gk.len));
            kly_sb_free(&gk);
            KlyCharLibrary *glib = kly_char_library_create();
            kly_char_library_scan(glib, dir, core->hash);
            kly_char_library_scan(glib, pdir, core->hash);
            KLY_REQUIRE(kly_char_library_find_part(glib, "goat_legs"));
            kly_char_baker_set_library(bk, glib);
            uint8_t *grm = kly_calloc(core->nf, 1);
            uint32_t grings[2];
            static const char *const knees[2] = { "knee_l", "knee_r" };
            for (int k = 0; k < 2; ++k) {
                int r = char_ring_find(knees[k]);
                KLY_REQUIRE(r >= 0);
                grings[k] = (uint32_t)r;
                for (uint32_t i = 0; i < core->rings[r].far.len; ++i) grm[core->rings[r].far.data[i]] = 1;
            }
            /* (a helper vertex counts as the body vertex nearest it) */
            uint32_t *hb = kly_alloc(sizeof(uint32_t) * (core->nh ? core->nh : 1));
            for (uint32_t h = 0; h < core->nh; ++h) {
                float best = 1e30f;
                for (uint32_t v = 0; v < core->nv; ++v) {
                    float d = kly_v3_len2(kly_v3_sub(core->v0[v], core->v0[core->nv + h]));
                    if (d < best) best = d, hb[h] = v;
                }
            }
            CharHoles *holes = char_holes_create(core, grings, 2, grm, hb);
            CharWear *cut = char_wear_cut(core, suit, holes);
            KLY_REQUIRE(cut);
            /* nothing of it on the holes' side */
            uint32_t suit_keep = cut->ntri, under = 0;
            for (uint32_t i = 0; i < 3 * cut->ntri; ++i) {
                const CharBind *bd = &cut->bind[cut->tri[i]];
                under += char_holes_at(core, holes, bd, attach_mhclo_eval(bd, &cut->scale, core->v0)) < -0.0015f;
            }
            KLY_EXPECT(under == 0);
            char_wear_free(cut);
            char_holes_free(holes);
            kly_free(grm);
            kly_free(hb);
            KLY_REQUIRE(kly_char_find_wear(&c, "female_sportsuit01") >= 0);
            KlyCharPart gp = { .color = KLY_CHAR_PART_COLOR_DEFAULT };
            snprintf(gp.id, sizeof gp.id, "goat_legs");
            kly_vec_push(&c.parts, gp);
            kly_char_baker_update(bk, &c, &opt);
            o = kly_char_baker_result(bk);
            uint32_t got = submesh_indices(o, "wear.female_sportsuit01");
            kly_log_info("wear bake: the suit over goat legs draws %u of its %u triangles", got / 3, suit->ntri);
            KLY_EXPECT_EQ_U64(got, 3 * suit_keep);
            KLY_EXPECT(suit_keep > 0 && suit_keep < suit->ntri);
            c.parts.len--;
            kly_char_baker_set_library(bk, lib);
            kly_char_baker_update(bk, &c, &opt);
            kly_char_library_close(glib);
        }
    }
    /* a part that can't be worn with the hair drops it (put on the
     * description as loaded data would be: the bake resolves it) */
    KlyCharPart horns = { .color = KLY_CHAR_PART_COLOR_DEFAULT };
    snprintf(horns.id, sizeof horns.id, "test_horns");
    kly_vec_push(&c.parts, horns);
    c.live_morphs = false;
    kly_char_baker_update(bk, &c, &opt);
    o = kly_char_baker_result(bk);
    KLY_EXPECT(kly_char_bake_find_material(o, "wear.short03") < 0 && kly_char_bake_find_material(o, "wear.female_sportsuit01") >= 0);
    kly_char_fini(&c);
    kly_char_baker_destroy(bk);
    kly_char_library_close(lib);
    char_wear_free(suit);
    char_wear_free(hair);
    mh_wear_out_free(&w);
    kly_char_base_free((KlyCharBase *)core);
}

/* ---- wear opacity maps ---- */

static void op_png_cb(void *ctx, void *data, int size) {
    KlyStrBuf *sb = ctx;
    kly_sb_append(sb, (KlyStr){ (const char *)data, (size_t)size });
}

/* px (w x h, comp channels, the file's row order) as <dir>/wear/<name> */
static bool op_png(const char *dir, const char *name, const uint8_t *px, uint32_t w, uint32_t h, int comp) {
    KlyStrBuf png = { 0 };
    char path[800];
    bool ok = stbi_write_png_to_func(op_png_cb, &png, (int)w, (int)h, comp, px, (int)w * comp) != 0;
    snprintf(path, sizeof path, "%s/wear/%s", dir, name);
    ok = ok && kly_fs_write(path, png.data, png.len);
    kly_sb_free(&png);
    return ok;
}

/* A stub wear item over the top of the head (test_cap's patch) with a
 * diffuse and an opacity map, as <dir>/wear/<id>.kwear. */
static bool op_item(const CharBase *b, const char *dir, const char *id, KlyCharWearKind kind, const char *diffuse, const char *opacity) {
    uint32_t top = 0, face = 0;
    for (uint32_t v = 1; v < b->nv; ++v)
        if (b->v0[v].y > b->v0[top].y) top = v;
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k)
            if (b->quads[4 * f + k] == top) face = f;
    CharWear w = { 0 };
    snprintf(w.desc.id, sizeof w.desc.id, "%s", id);
    snprintf(w.desc.label, sizeof w.desc.label, "%s", id);
    snprintf(w.desc.diffuse, sizeof w.desc.diffuse, "%s", diffuse);
    snprintf(w.desc.opacity, sizeof w.desc.opacity, "%s", opacity);
    w.desc.kind = kind;
    w.desc.layer = 1;
    w.desc.core_hash = b->hash;
    CharBind cb[4];
    KlyVec2 uv[4] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    uint32_t weld[4] = { 0, 1, 2, 3 }, tri[6] = { 0, 1, 2, 0, 2, 3 };
    for (int k = 0; k < 4; ++k) {
        uint32_t v = b->quads[4 * face + k];
        cb[k] = (CharBind){ .kind = BIND_MHCLO, .a = v, .b = v, .c = v, .u = 1, .off = { 0, 0.004f, 0 } };
    }
    w.nv = 4, w.ntri = 2;
    w.bind = cb, w.uv = uv, w.weld = weld, w.tri = tri;
    KlyStrBuf bytes = { 0 };
    char_wear_write(&w, &bytes);
    char path[800];
    snprintf(path, sizeof path, "%s/wear/%s.kwear", dir, id);
    bool ok = kly_fs_write(path, bytes.data, bytes.len);
    kly_sb_free(&bytes);
    return ok;
}

/* The texel's level-0 RGBA: the diffuse (dc channels; no alpha = 255)
 * times the opacity (oc channels: its alpha, else its grey), both in the
 * files' row order, sampled at the nearest opacity texel, the rows
 * flipped (the bake's v up). */
static void op_expect(const uint8_t *dif, uint32_t w, uint32_t h, int dc, const uint8_t *op, uint32_t ow, uint32_t oh, int oc,
                      uint8_t *out) {
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t fy = h - 1 - y;
            const uint8_t *s = &dif[((size_t)fy * w + x) * (size_t)dc];
            uint8_t *d = &out[((size_t)y * w + x) * 4];
            for (int c = 0; c < 3; ++c) d[c] = s[dc >= 3 ? c : 0];
            uint32_t da = dc == 2 || dc == 4 ? s[dc - 1] : 255;
            const uint8_t *o = &op[((size_t)(fy * oh / h) * ow + x * ow / w) * (size_t)oc];
            uint32_t oa = oc == 2 || oc == 4 ? o[oc - 1] : o[0];
            d[3] = (uint8_t)((da * oa + 127) / 255);
        }
}

/* Alpha of each box-filtered mip below level 0 (a quarter of the four
 * texels' sum, in that order), appended after it in out. */
static uint32_t op_expect_mips(uint8_t *out, uint32_t w, uint32_t h) {
    uint32_t levels = 1;
    size_t off = 0;
    while (w > 1 || h > 1) {
        uint32_t nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
        size_t at = off + (size_t)w * h * 4;
        for (uint32_t y = 0; y < nh; ++y)
            for (uint32_t x = 0; x < nw; ++x) {
                float s = 0;
                for (int k = 0; k < 4; ++k) {
                    uint32_t sx = KLY_MIN(2 * x + (uint32_t)(k & 1), w - 1), sy = KLY_MIN(2 * y + (uint32_t)(k >> 1), h - 1);
                    s += (float)out[off + ((size_t)sy * w + sx) * 4 + 3] / 255.0f;
                }
                s *= 0.25f;
                out[at + ((size_t)y * nw + x) * 4 + 3] = (uint8_t)(fminf(fmaxf(s, 0), 1) * 255.0f + 0.5f);
            }
        off = at, w = nw, h = nh;
        levels++;
    }
    return levels;
}

/* The baked texture of wear.<id> against the expected level 0 (all four
 * channels) and the alpha of every mip; texels that differ. */
static uint32_t op_check(const KlyCharBake *o, const char *id, const uint8_t *want0, uint32_t w, uint32_t h) {
    char name[96];
    snprintf(name, sizeof name, "wear.%s", id);
    int32_t m = kly_char_bake_find_material(o, name);
    if (m < 0 || o->materials[m].texture < 0) return UINT32_MAX;
    const KlyCharTexture *t = &o->textures[o->materials[m].texture];
    size_t total = 0;
    for (uint32_t lw = w, lh = h;; lw = lw > 1 ? lw / 2 : 1, lh = lh > 1 ? lh / 2 : 1) {
        total += (size_t)lw * lh * 4;
        if (lw == 1 && lh == 1) break;
    }
    uint8_t *want = kly_calloc(total, 1);
    memcpy(want, want0, (size_t)w * h * 4);
    uint32_t levels = op_expect_mips(want, w, h);
    uint32_t bad = 0;
    if (t->width != w || t->height != h || t->mip_count != levels || t->size != total) bad = UINT32_MAX;
    for (size_t i = 0; bad != UINT32_MAX && i < total; ++i) {
        bool alpha = (i & 3) == 3;
        if ((alpha || i < (size_t)w * h * 4) && t->pixels[i] != want[i]) bad++;
    }
    kly_free(want);
    return bad;
}

/* Wear opacity maps (generated items in a stub library): the diffuse's
 * alpha times the opacity map's alpha (a map with one) or grey, sampled at
 * the nearest texel when the sizes differ, checked texel for texel with
 * every mip's alpha; a clothing item is alpha-tested when a texel is
 * under the 0.5 cut-off (128 isn't, 127 is), hair an alpha card. */
KLY_TEST(charbase_wear_opacity) {
    const KlyCharBase *base = test_char_base();
    const CharBase *b = (const CharBase *)base;
    char dir[600], sub[700];
    snprintf(dir, sizeof dir, "%s/wear_opacity", kly_test_tmpdir());
    snprintf(sub, sizeof sub, "%s/wear", dir);
    KLY_REQUIRE(kly_fs_mkdirs(sub));
    enum { N = 8 };
    /* checker: an RGBA diffuse with an alpha ramp, an RGBA checker whose
     * own alpha (not its colour) is the opacity */
    uint8_t dif4[N * N * 4], chk[N * N * 4], dif3[N * N * 3], grey[N * N], solid[N * N], cut[N * N];
    for (uint32_t y = 0; y < N; ++y)
        for (uint32_t x = 0; x < N; ++x) {
            uint32_t i = y * N + x;
            dif4[4 * i] = (uint8_t)(30 * x), dif4[4 * i + 1] = (uint8_t)(30 * y), dif4[4 * i + 2] = 90, dif4[4 * i + 3] = (uint8_t)(255 - 9 * i);
            bool on = (x + y) & 1;
            chk[4 * i] = on ? 0 : 255, chk[4 * i + 1] = 17, chk[4 * i + 2] = 200, chk[4 * i + 3] = on ? 240 : 40;
            dif3[3 * i] = (uint8_t)(20 + 25 * x), dif3[3 * i + 1] = 128, dif3[3 * i + 2] = (uint8_t)(200 - 20 * y);
            grey[i] = (uint8_t)(i * 4);
            solid[i] = 128;
            cut[i] = i == 37 ? 127 : 128;
        }
    /* sized: a 16 x 8 diffuse with its own alpha, a 4 x 4 grey and alpha
     * opacity (its alpha read) */
    uint8_t big[16 * N * 4], small[4 * 4 * 2];
    for (uint32_t i = 0; i < 16 * N; ++i) big[4 * i] = (uint8_t)i, big[4 * i + 1] = (uint8_t)(255 - i), big[4 * i + 2] = 60, big[4 * i + 3] = (uint8_t)(i & 1 ? 255 : 200);
    for (uint32_t i = 0; i < 16; ++i) small[2 * i] = (uint8_t)(i & 1 ? 0 : 255), small[2 * i + 1] = (uint8_t)(16 * i + 10);
    KLY_REQUIRE(op_png(dir, "op_dif4.png", dif4, N, N, 4) && op_png(dir, "op_chk.png", chk, N, N, 4) &&
                op_png(dir, "op_dif3.png", dif3, N, N, 3) && op_png(dir, "op_grey.png", grey, N, N, 1) &&
                op_png(dir, "op_solid.png", solid, N, N, 1) && op_png(dir, "op_cut.png", cut, N, N, 1) &&
                op_png(dir, "op_big.png", big, 16, N, 4) && op_png(dir, "op_small.png", small, 4, 4, 2));
    static const struct { const char *id; KlyCharWearKind kind; const char *dif, *op; } items[] = {
        { "test_op_checker", KLY_CHAR_WEAR_CLOTHING, "op_dif4.png", "op_chk.png" },
        { "test_op_grey", KLY_CHAR_WEAR_CLOTHING, "op_dif3.png", "op_grey.png" },
        { "test_op_sized", KLY_CHAR_WEAR_CLOTHING, "op_big.png", "op_small.png" },
        { "test_op_solid", KLY_CHAR_WEAR_CLOTHING, "op_dif3.png", "op_solid.png" },
        { "test_op_cut", KLY_CHAR_WEAR_CLOTHING, "op_dif3.png", "op_cut.png" },
        { "test_op_hair", KLY_CHAR_WEAR_HAIR, "op_dif3.png", "op_solid.png" },
    };
    enum { NI = sizeof items / sizeof items[0] };
    for (int i = 0; i < NI; ++i) KLY_REQUIRE(op_item(b, dir, items[i].id, items[i].kind, items[i].dif, items[i].op));
    KlyCharLibrary *lib = kly_char_library_create();
    kly_char_library_scan(lib, dir, b->hash);
    KlyCharacter c;
    kly_char_init(&c);
    for (int i = 0; i < NI; ++i) KLY_REQUIRE(kly_char_add_wear(&c, lib, items[i].id));
    KlyCharBakeOptions opt = { .gates = kly_char_gates_default(), .texture_size = 256 };
    KlyCharBaker *bk = kly_char_baker_create(base);
    kly_char_baker_set_library(bk, lib);
    kly_char_baker_update(bk, &c, &opt);
    const KlyCharBake *o = kly_char_baker_result(bk);
    KLY_REQUIRE(o);

    uint8_t want[16 * N * 4];
    op_expect(dif4, N, N, 4, chk, N, N, 4, want);
    KLY_EXPECT_EQ_U64(op_check(o, "test_op_checker", want, N, N), 0);
    op_expect(dif3, N, N, 3, grey, N, N, 1, want);
    KLY_EXPECT_EQ_U64(op_check(o, "test_op_grey", want, N, N), 0);
    op_expect(big, 16, N, 4, small, 4, 4, 2, want);
    KLY_EXPECT_EQ_U64(op_check(o, "test_op_sized", want, 16, N), 0);
    op_expect(dif3, N, N, 3, solid, N, N, 1, want);
    KLY_EXPECT_EQ_U64(op_check(o, "test_op_solid", want, N, N), 0);
    op_expect(dif3, N, N, 3, cut, N, N, 1, want);
    KLY_EXPECT_EQ_U64(op_check(o, "test_op_cut", want, N, N), 0);
    /* (the expectation's own spot checks: the checker's alpha, not its
     * grey; the small map's texel (1, 3) of the file over (4..7, 6..7)) */
    op_expect(dif4, N, N, 4, chk, N, N, 4, want);
    KLY_EXPECT_EQ_U64(want[((7 * N) + 1) * 4 + 3], (uint32_t)((255 - 9 * 1) * 240 + 127) / 255);
    op_expect(big, 16, N, 4, small, 4, 4, 2, want);
    KLY_EXPECT_EQ_U64(want[((1 * 16) + 5) * 4 + 3], (uint32_t)(255 * (16 * 13 + 10) + 127) / 255);

    /* alpha test against the cut-off: a texel at 127 turns it on, 128s
     * leave the item opaque; hair is an alpha card either way */
    static const struct { const char *id; bool mask; } masks[] = {
        { "test_op_checker", true }, { "test_op_grey", true }, { "test_op_sized", true }, { "test_op_solid", false }, { "test_op_cut", true },
    };
    for (size_t i = 0; i < sizeof masks / sizeof masks[0]; ++i) {
        char name[96];
        snprintf(name, sizeof name, "wear.%s", masks[i].id);
        int32_t m = kly_char_bake_find_material(o, name);
        KLY_REQUIRE(m >= 0);
        bool mask = (o->materials[m].desc.flags & KLY_RENDER_MATERIAL_ALPHA_MASK) != 0;
        if (mask != masks[i].mask) kly_test_fail(__FILE__, __LINE__, "%s: alpha test %d, expected %d", name, mask, masks[i].mask);
        KLY_EXPECT(!(o->materials[m].desc.flags & KLY_RENDER_MATERIAL_HAIR));
    }
    int32_t hm = kly_char_bake_find_material(o, "wear.test_op_hair");
    KLY_REQUIRE(hm >= 0 && o->materials[hm].texture >= 0);
    uint32_t hf = o->materials[hm].desc.flags;
    KLY_EXPECT((hf & KLY_RENDER_MATERIAL_HAIR) && (hf & KLY_RENDER_MATERIAL_ALPHA_MASK));
    /* worn hair takes the character's hair colour, whatever its file's
     * colour: the file's alpha, its value brought round the hair colour */
    const KlyCharTexture *ht = &o->textures[o->materials[hm].texture];
    op_expect(dif3, N, N, 3, solid, N, N, 1, want);
    uint32_t hbad = ht->width == N && ht->height == N ? 0 : 1;
    for (uint32_t i = 0; !hbad && i < N * N; ++i) hbad += ht->pixels[4 * i + 3] != want[4 * i + 3];
    KLY_EXPECT_EQ_U64(hbad, 0);
    {
        KlyVec3 hs = kly_char_hair_srgb(&c.hair);
        double mean[3] = { 0, 0, 0 };
        uint32_t opaque = 0;
        for (uint32_t i = 0; !hbad && i < N * N; ++i) {
            if (ht->pixels[4 * i + 3] < 128) continue;
            for (int k = 0; k < 3; ++k) mean[k] += ht->pixels[4 * i + k];
            opaque++;
        }
        KLY_REQUIRE(opaque > 0);
        for (int k = 0; k < 3; ++k) {
            float m = (float)(mean[k] / opaque) / 255.0f;
            if (fabsf(m - (&hs.x)[k]) > 0.12f) kly_test_fail(__FILE__, __LINE__, "worn hair channel %d: %.3f, hair colour %.3f", k, m, (&hs.x)[k]);
        }
        /* the default tint keeps it */
        KLY_EXPECT(fabsf(o->materials[hm].desc.base_color.x - 1.0f) < 1e-4f);
        /* a lighter hair colour, a lighter texture (made again for it) */
        uint64_t h0 = ht->hash;
        float dark = (float)(mean[0] + mean[1] + mean[2]) / (float)opaque;
        KlyCharacter fair;
        kly_char_init(&fair);
        kly_char_copy(&fair, &c);
        fair.hair.melanin = 0.1f;
        kly_char_baker_update(bk, &fair, &opt);
        o = kly_char_baker_result(bk);
        int32_t fm = kly_char_bake_find_material(o, "wear.test_op_hair");
        KLY_REQUIRE(fm >= 0 && o->materials[fm].texture >= 0);
        const KlyCharTexture *ft = &o->textures[o->materials[fm].texture];
        KLY_EXPECT(ft->hash != h0);
        double light = 0;
        for (uint32_t i = 0; i < N * N; ++i)
            if (ft->pixels[4 * i + 3] >= 128) light += (double)ft->pixels[4 * i] + ft->pixels[4 * i + 1] + ft->pixels[4 * i + 2];
        KLY_EXPECT(light / opaque > dark + 30.0);
        kly_char_fini(&fair);
        kly_char_baker_update(bk, &c, &opt);
        o = kly_char_baker_result(bk);
    }
    /* without textures, no alpha test */
    opt.no_textures = true;
    kly_char_baker_update(bk, &c, &opt);
    o = kly_char_baker_result(bk);
    int32_t cm = kly_char_bake_find_material(o, "wear.test_op_cut");
    KLY_EXPECT(cm >= 0 && !(o->materials[cm].desc.flags & KLY_RENDER_MATERIAL_ALPHA_MASK));
    kly_char_fini(&c);
    kly_char_baker_destroy(bk);
    kly_char_library_close(lib);
}

/* ---- parts in the bake ---- */

static int cmp_u64_asc(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

/* (part vertices by place: a part's copies at the body's UV seam as one) */
static const KlyVec3 *g_open_pos;
static int cmp_by_pos(const void *pa, const void *pb) {
    const KlyVec3 *a = &g_open_pos[*(const uint32_t *)pa], *b = &g_open_pos[*(const uint32_t *)pb];
    int c = memcmp(a, b, sizeof(KlyVec3));
    return c ? c : (*(const uint32_t *)pa > *(const uint32_t *)pb) - (*(const uint32_t *)pa < *(const uint32_t *)pb);
}

/* Edges used by exactly one triangle of the bake's submeshes, the body's
 * render vertices welded (UV seams aren't holes), a part's copies at one
 * place as one; garments and worn items
 * left out (a replace part cuts them, which opens new hems: the check is
 * of the body and its parts). */
static uint32_t open_edges(const CharBase *b, const KlyCharBake *o) {
    KlyVec(uint64_t) e = { 0 };
    uint32_t n = o->vertex_count;
    uint32_t *ord = kly_alloc(sizeof(uint32_t) * (n ? n : 1)), *first = kly_alloc(sizeof(uint32_t) * (n ? n : 1));
    for (uint32_t v = 0; v < n; ++v) ord[v] = v;
    g_open_pos = o->positions;
    qsort(ord, n, sizeof(uint32_t), cmp_by_pos);
    for (uint32_t i = 0; i < n; ++i)
        first[ord[i]] = i && !memcmp(&o->positions[ord[i]], &o->positions[ord[i - 1]], sizeof(KlyVec3)) ? first[ord[i - 1]] : ord[i];
    for (uint32_t s = 0; s < o->submesh_count; ++s) {
        const KlySubmesh *sm = &o->submeshes[s];
        const char *mn = sm->material < o->material_count ? o->materials[sm->material].name : NULL;
        if (mn && (!strncmp(mn, "garment.", 8) || !strncmp(mn, "wear.", 5))) continue;
        for (uint32_t t = 0; t + 3 <= sm->index_count; t += 3) {
            uint32_t id[3];
            for (int k = 0; k < 3; ++k) {
                uint32_t v = o->indices[sm->first_index + t + (uint32_t)k];
                id[k] = v < b->nr ? b->r_geo[v] : b->nv + first[v];
            }
            for (int k = 0; k < 3; ++k) {
                uint64_t x = id[k], y = id[(k + 1) % 3];
                kly_vec_push(&e, x < y ? (x << 32 | y) : (y << 32 | x));
            }
        }
    }
    qsort(e.data, e.len, sizeof(uint64_t), cmp_u64_asc);
    uint32_t open = 0;
    for (uint32_t i = 0; i < e.len;) {
        uint32_t j = i;
        while (j < e.len && e.data[j] == e.data[i]) j++;
        open += j - i == 1;
        i = j;
    }
    kly_vec_free(&e);
    kly_free(ord);
    kly_free(first);
    return open;
}

/* A small generated part library: a replace part closing the left ear's
 * ring (its loop's vertices seam aliases, a ring and a tip bound to the
 * nearest body triangles, a "point" parameter, a bone the tip hangs on)
 * and an addon on the top of the head with a material of its own and a
 * two-bone verlet chain. In the bake: the ear's far faces go, the seam is
 * watertight (no open edge the body without parts doesn't have), the
 * parameter is a live morph that lands where a re-bake puts the part and
 * changes by weight alone, the bones are in the skeleton with the part's
 * vertices on them, and the chain is a strand the secondary motion
 * swings and saves. */
KLY_TEST_SLOW(charbase_mh_parts) {
    NEED_MH(s);
    CharBase *core = char_base2_load(s->core.data, s->core.len);
    KLY_REQUIRE(core);
    const KlyCharBase *base = (const KlyCharBase *)core;
    const CharRing *ring = &core->rings[RING_EAR_L];
    KLY_REQUIRE(ring->loop.len >= 3 && ring->far.len > 0);
    uint32_t n = ring->loop.len;

    /* the ear: the loop's vertices, a ring of n halfway in and out, a tip */
    KlyVec3 lc = kly_v3(0, 0, 0), fc = kly_v3(0, 0, 0);
    for (uint32_t i = 0; i < n; ++i) lc = kly_v3_add(lc, core->v0[ring->loop.data[i]]);
    lc = kly_v3_scale(lc, 1.0f / (float)n);
    for (uint32_t k = 0; k < ring->far.len; ++k)
        for (int q = 0; q < 4; ++q) fc = kly_v3_add(fc, core->v0[core->quads[4 * ring->far.data[k] + q]]);
    fc = kly_v3_scale(fc, 1.0f / (float)(4 * ring->far.len));
    KlyVec3 out = kly_v3_sub(fc, lc);
    float h = kly_v3_len(out) * 1.5f;
    out = kly_v3_norm(out);
    CharPartFile ear = { 0 };
    KlyCharPartDesc *ed = &ear.desc;
    snprintf(ed->id, sizeof ed->id, "test_ear");
    snprintf(ed->label, sizeof ed->label, "Test ear");
    ed->kind = KLY_CHAR_PART_REPLACE;
    ed->ring_count = 1;
    snprintf(ed->rings[0], sizeof ed->rings[0], "ear_l");
    ed->param_count = 1;
    ed->params[0] = (KlyCharPartParam){ "point", 0.0f, 1.0f, 0.0f };
    ed->core_hash = core->hash;
    ear.nv = 2 * n + 1;
    ear.bind = kly_calloc(ear.nv, sizeof(CharBind));
    ear.uv = kly_calloc(ear.nv, sizeof(KlyVec2));
    ear.skin = kly_calloc(ear.nv, sizeof(CharSkinW));
    KlyVec3 tip = kly_v3_add(lc, kly_v3_scale(out, h));
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t v = ring->loop.data[i];
        ear.bind[i] = (CharBind){ .kind = BIND_VERTEX, .a = v };
        KlyVec3 m = kly_v3_add(kly_v3_lerp(core->v0[v], lc, 0.4f), kly_v3_scale(out, h * 0.5f));
        ear.bind[n + i] = test_part_bind_nearest(core, m);
        ear.skin[n + i] = (CharSkinW){ { J_HEAD, J_COUNT, 0, 0 }, { 0.5f, 0.5f, 0, 0 } };
    }
    ear.bind[2 * n] = test_part_bind_nearest(core, tip);
    ear.skin[2 * n] = (CharSkinW){ { J_COUNT, 0, 0, 0 }, { 1, 0, 0, 0 } };
    for (uint32_t i = 0; i < n; ++i) ear.skin[i] = (CharSkinW){ { J_HEAD, 0, 0, 0 }, { 1, 0, 0, 0 } };
    /* the band and the cap, wound as the far faces hold the loop's edges */
    ear.ntri = 3 * n;
    ear.tri = kly_alloc(sizeof(uint32_t) * 9 * n);
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t j = (i + 1) % n, *t = &ear.tri[9 * i];
        t[0] = i, t[1] = j, t[2] = n + j;
        t[3] = i, t[4] = n + j, t[5] = n + i;
        t[6] = n + i, t[7] = n + j, t[8] = 2 * n;
    }
    ear.nbone = 1;
    ear.bone = kly_calloc(1, sizeof(CharPartBone));
    snprintf(ear.bone[0].name, sizeof ear.bone[0].name, "TestEarTip");
    ear.bone[0].parent = J_HEAD;
    ear.bone[0].head = test_part_bind_nearest(core, kly_v3_add(lc, kly_v3_scale(out, h * 0.4f)));
    ear.bone[0].tail = ear.bind[2 * n];
    ear.bone[0].chain = CHAR_PART_NO_CHAIN;
    /* "point": the tip 8 mm along its triangle's normal, the ring 3 mm */
    ear.ntgt = 1;
    ear.tgt = kly_calloc(1, sizeof(CharPartTarget));
    ear.tgt[0].n = n + 1;
    ear.tgt[0].idx = kly_alloc(sizeof(uint32_t) * (n + 1));
    ear.tgt[0].d = kly_alloc(sizeof(KlyVec3) * (n + 1));
    for (uint32_t i = 0; i <= n; ++i) {
        ear.tgt[0].idx[i] = n + i;
        ear.tgt[0].d[i] = kly_v3(i == n ? 0.008f : 0.003f, 0, 0);
    }

    /* the horn: a tetrahedron on the top of the head */
    uint32_t top = 0;
    for (uint32_t v = 1; v < core->nv; ++v)
        if (core->v0[v].y > core->v0[top].y) top = v;
    KlyVec3 hc = kly_v3_add(core->v0[top], kly_v3(0, 0.005f, 0));
    float r = 0.01f, hh = 0.04f;
    KlyVec3 hp[4] = { kly_v3_add(hc, kly_v3(r, 0, 0)), kly_v3_add(hc, kly_v3(-0.5f * r, 0, 0.866f * r)),
                      kly_v3_add(hc, kly_v3(-0.5f * r, 0, -0.866f * r)), kly_v3_add(hc, kly_v3(0, hh, 0)) };
    CharPartFile horn = { 0 };
    KlyCharPartDesc *hd = &horn.desc;
    snprintf(hd->id, sizeof hd->id, "test_horn");
    snprintf(hd->label, sizeof hd->label, "Test horn");
    hd->kind = KLY_CHAR_PART_ADDON;
    hd->material = 1;
    hd->core_hash = core->hash;
    horn.nv = 4;
    horn.bind = kly_calloc(4, sizeof(CharBind));
    horn.uv = kly_calloc(4, sizeof(KlyVec2));
    horn.skin = kly_calloc(4, sizeof(CharSkinW));
    for (int i = 0; i < 4; ++i) {
        horn.bind[i] = test_part_bind_nearest(core, hp[i]);
        horn.skin[i] = (CharSkinW){ { (uint16_t)(i == 3 ? J_COUNT + 1 : J_HEAD), 0, 0, 0 }, { 1, 0, 0, 0 } };
    }
    static const uint32_t htri[12] = { 0, 1, 2, 1, 0, 3, 2, 1, 3, 0, 2, 3 };
    horn.ntri = 4;
    horn.tri = kly_alloc(sizeof htri);
    memcpy(horn.tri, htri, sizeof htri);
    horn.nbone = 2;
    horn.bone = kly_calloc(2, sizeof(CharPartBone));
    KlyVec3 hm = kly_v3_add(hc, kly_v3(0, hh * 0.5f, 0));
    snprintf(horn.bone[0].name, sizeof horn.bone[0].name, "TestHorn1");
    horn.bone[0].parent = J_HEAD;
    horn.bone[0].head = test_part_bind_nearest(core, hc);
    horn.bone[0].tail = test_part_bind_nearest(core, hm);
    snprintf(horn.bone[1].name, sizeof horn.bone[1].name, "TestHorn2");
    horn.bone[1].parent = J_COUNT;
    horn.bone[1].head = horn.bone[0].tail;
    horn.bone[1].tail = horn.bind[3];
    horn.bone[0].chain = horn.bone[1].chain = 0;

    /* the library */
    char dir[600], sub[700], path[900];
    snprintf(dir, sizeof dir, "%s/parts_bake", kly_test_tmpdir());
    snprintf(sub, sizeof sub, "%s/parts", dir);
    KLY_REQUIRE(kly_fs_mkdirs(sub));
    const CharPartFile *files[2] = { &ear, &horn };
    for (int i = 0; i < 2; ++i) {
        KlyStrBuf bytes = { 0 };
        char_part_write(files[i], &bytes);
        CharPartFile *back = char_part_load(bytes.data, bytes.len, core->hash, core->nv, NULL);
        KLY_EXPECT(back && back->nv == files[i]->nv && back->ntri == files[i]->ntri && back->nbone == files[i]->nbone &&
                   back->ntgt == files[i]->ntgt);
        char_part_free(back);
        snprintf(path, sizeof path, "%s/%s.kpb", sub, files[i]->desc.id);
        KLY_REQUIRE(kly_fs_write(path, bytes.data, bytes.len));
        kly_sb_free(&bytes);
    }
    KlyCharLibrary *lib = kly_char_library_create();
    kly_char_library_scan(lib, dir, core->hash);
    KLY_REQUIRE(kly_char_library_part_count(lib) == 2);

    KlyCharBakeOptions opt = { .gates = kly_char_gates_default(), .no_textures = true };
    KlyCharBaker *bk = kly_char_baker_create(base);
    kly_char_baker_set_library(bk, lib);
    KlyCharacter c;
    kly_char_init(&c);
    /* long hair: its strand rig's bones first, the parts' after them */
    c.hair.style = KLY_CHAR_HAIR_LONG;
    c.hair.length = 1.0f;
    kly_char_baker_update(bk, &c, &opt);
    const KlyCharBake *o = kly_char_baker_result(bk);
    uint32_t open0 = open_edges(core, o), skin0 = submesh_indices(o, "skin"), nv0 = o->vertex_count, nj0 = o->joint_count;
    uint32_t ns0 = o->strand_count;
    kly_log_info("parts: long hair has %u strands, %u joints before the parts", ns0, nj0);
    KLY_EXPECT(ns0 > 0 && nj0 == J_COUNT + ns0 * HAIR_BONES);

    KLY_REQUIRE(kly_char_add_part(&c, lib, "test_ear") && kly_char_add_part(&c, lib, "test_horn"));
    c.parts.data[kly_char_find_part(&c, "test_ear")].params[0] = 0.8f;
    kly_char_baker_update(bk, &c, &opt);
    o = kly_char_baker_result(bk);
    /* the parts after everything else, in the description's order */
    KLY_REQUIRE(o->vertex_count == nv0 + ear.nv + horn.nv);
    uint32_t ear0 = nv0, horn0 = nv0 + ear.nv;
    KLY_EXPECT(kly_char_bake_find_material(o, "part.test_horn") >= 0);
    /* the far faces gone, the ear's triangles drawn with the skin */
    KLY_EXPECT_EQ_U64(submesh_indices(o, "skin"), skin0 - 6 * ring->far.len + 3 * ear.ntri);
    uint32_t open1 = open_edges(core, o);
    kly_log_info("parts: %u open edges without parts, %u with", open0, open1);
    KLY_EXPECT_EQ_U64(open1, open0);
    /* one normal across the seam: each ring vertex's, on all its render
     * vertices, is the normal of the triangles drawn round it (the body's
     * kept faces and the ear's), each weighted by its angle there */
    {
        float off = 0;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t g = ring->loop.data[i];
            KlyVec3 sum = kly_v3(0, 0, 0);
            for (uint32_t sidx = 0; sidx < o->submesh_count; ++sidx) {
                const KlySubmesh *sm = &o->submeshes[sidx];
                for (uint32_t t = 0; t + 3 <= sm->index_count; t += 3) {
                    const uint32_t *q = &o->indices[sm->first_index + t];
                    int on = -1;
                    for (int k = 0; k < 3; ++k)
                        if (q[k] < core->nr && core->r_geo[q[k]] == g) on = k;
                    if (on < 0) continue;
                    KlyVec3 a = o->positions[q[0]];
                    KlyVec3 tn = kly_v3_norm(kly_v3_cross(kly_v3_sub(o->positions[q[1]], a), kly_v3_sub(o->positions[q[2]], a)));
                    KlyVec3 p0 = o->positions[q[on]], e1 = kly_v3_sub(o->positions[q[(on + 1) % 3]], p0),
                            e2 = kly_v3_sub(o->positions[q[(on + 2) % 3]], p0);
                    float ang = atan2f(kly_v3_len(kly_v3_cross(e1, e2)), kly_v3_dot(e1, e2));
                    sum = kly_v3_add(sum, kly_v3_scale(tn, ang));
                }
            }
            KlyVec3 want = kly_v3_norm(sum);
            for (uint32_t rr = 0; rr < core->nr; ++rr)
                if (core->r_geo[rr] == g) off = fmaxf(off, kly_v3_dist(o->normals[rr], want));
        }
        kly_log_info("parts: seam normals within %.2g of the surface's", off);
        KLY_EXPECT(off < 1e-4f);
    }
    /* the bones: after the hair rig's, the part's vertices on them */
    KLY_REQUIRE(o->joint_count == nj0 + 3);
    KLY_EXPECT(o->joint_count <= KLY_CHAR_JOINT_MAX);
    KLY_EXPECT(!strcmp(o->joints_desc[nj0].name, "TestEarTip") && o->joints_desc[nj0].parent == J_HEAD);
    KLY_EXPECT(!strcmp(o->joints_desc[nj0 + 2].name, "TestHorn2") && o->joints_desc[nj0 + 2].parent == (int32_t)nj0 + 1);
    KLY_EXPECT(o->joints[ear0 + 2 * n][0] == nj0 && o->weights[ear0 + 2 * n][0] == 1.0f);
    KLY_EXPECT(o->joints[horn0 + 3][0] == nj0 + 2);
    /* the tip where its binding puts it, the bone's tail on it */
    KlyVec3 tip_tail = kly_v3_add(o->joints_desc[nj0].position, o->joints_desc[nj0].tail);
    KLY_EXPECT(kly_v3_dist(tip_tail, o->positions[ear0 + 2 * n]) < 0.009f); /* (the tip moved by "point", the tail not) */
    /* the horn's chain, a strand */
    KLY_REQUIRE(o->strand_count == ns0 + 1);
    KLY_EXPECT(o->strands[ns0].first_joint == nj0 + 1 && o->strands[ns0].joint_count == 2);
    /* the same bytes from another baker */
    KlyCharBaker *bk2 = kly_char_baker_create(base);
    kly_char_baker_set_library(bk2, lib);
    kly_char_baker_update(bk2, &c, &opt);
    KLY_EXPECT_EQ_U64(kly_char_bake_hash(kly_char_baker_result(bk2)), kly_char_bake_hash(o));
    kly_char_baker_destroy(bk2);

    /* the parameter live: the morph lands where the re-bake above put the
     * ear */
    KlyVec3 *plain = kly_alloc(sizeof(KlyVec3) * o->vertex_count);
    memcpy(plain, o->positions, sizeof(KlyVec3) * o->vertex_count);
    c.live_morphs = true;
    kly_char_baker_update(bk, &c, &opt);
    o = kly_char_baker_result(bk);
    int32_t pm = kly_char_bake_find_morph(o, "part.test_ear.point");
    KLY_REQUIRE(pm >= 0);
    KLY_EXPECT(o->morphs[pm].kind == KLY_CHAR_MORPH_SHAPE && o->morphs[pm].weight == 0.8f && o->morphs[pm].count >= n + 1);
    KlyVec3 *moved = kly_alloc(sizeof(KlyVec3) * o->vertex_count);
    kly_char_bake_apply_morphs(o, NULL, moved);
    float worst = 0, most = 0;
    for (uint32_t v = ear0; v < ear0 + ear.nv; ++v) {
        worst = fmaxf(worst, kly_v3_dist(moved[v], plain[v]));
        most = fmaxf(most, kly_v3_dist(moved[v], o->positions[v]));
    }
    kly_log_info("parts: \"point\" moves the ear up to %.2f mm, %.4f mm from the re-bake", most * 1e3f, worst * 1e3f);
    KLY_EXPECT(most > 0.005f && worst < 0.0005f);
    /* a new value: the weight alone */
    c.parts.data[kly_char_find_part(&c, "test_ear")].params[0] = 0.3f;
    uint32_t dirty = kly_char_baker_update(bk, &c, &opt);
    o = kly_char_baker_result(bk);
    KLY_EXPECT(dirty == KLY_CHAR_DIRTY_MORPH_WEIGHTS || dirty == (KLY_CHAR_DIRTY_MORPH_WEIGHTS | KLY_CHAR_DIRTY_CREASES));
    KLY_EXPECT(o->morphs[pm].weight == 0.3f);

    /* the chain swings: the head carried sideways, the horn's bones lag
     * behind; saved and loaded, the same motion follows */
    uint32_t nb = o->joint_count;
    KlyMat4 *m1 = kly_alloc(sizeof(KlyMat4) * nb), *m2 = kly_alloc(sizeof(KlyMat4) * nb), *rest = kly_alloc(sizeof(KlyMat4) * nb);
    for (uint32_t j = 0; j < nb; ++j) rest[j] = kly_mat4_translate(o->joints_desc[j].position);
    KlyCharSecondary *sec = kly_char_secondary_create(o, KLY_CHAR_REST_IDENTITY, NULL);
    KLY_REQUIRE(sec);
    memcpy(m1, rest, sizeof(KlyMat4) * nb);
    kly_char_secondary_step(sec, m1, nb, kly_mat4_identity(), 1.0f / 60.0f);
    KlyBinWriter sw = { 0 };
    memcpy(m1, rest, sizeof(KlyMat4) * nb);
    uint32_t moved_bits = kly_char_secondary_step(sec, m1, nb, kly_mat4_translate(kly_v3(0.05f, 0, 0)), 1.0f / 60.0f);
    KLY_EXPECT(moved_bits & KLY_CHAR_SECONDARY_HAIR);
    KLY_EXPECT(memcmp(&m1[nj0 + 1], &rest[nj0 + 1], sizeof(KlyMat4)) != 0 && memcmp(&m1[nj0 + 2], &rest[nj0 + 2], sizeof(KlyMat4)) != 0);
    kly_char_secondary_save(sec, &sw);
    KlyCharSecondary *sec2 = kly_char_secondary_create(o, KLY_CHAR_REST_IDENTITY, NULL);
    KlyBinReader sr = kly_bin_reader(sw.bytes.data, sw.bytes.len);
    KLY_EXPECT(kly_char_secondary_load(sec2, &sr));
    memcpy(m1, rest, sizeof(KlyMat4) * nb);
    memcpy(m2, rest, sizeof(KlyMat4) * nb);
    kly_char_secondary_step(sec, m1, nb, kly_mat4_translate(kly_v3(0.08f, 0, 0)), 1.0f / 60.0f);
    kly_char_secondary_step(sec2, m2, nb, kly_mat4_translate(kly_v3(0.08f, 0, 0)), 1.0f / 60.0f);
    KLY_EXPECT(memcmp(m1, m2, sizeof(KlyMat4) * nb) == 0);
    kly_bin_free(&sw);
    kly_char_secondary_destroy(sec);
    kly_char_secondary_destroy(sec2);
    /* with the hair off the chain still swings (the hair's strands don't) */
    KlyCharSecondaryDesc no_hair = { .no_hair = true };
    sec = kly_char_secondary_create(o, KLY_CHAR_REST_IDENTITY, &no_hair);
    KLY_REQUIRE(sec);
    memcpy(m1, rest, sizeof(KlyMat4) * nb);
    kly_char_secondary_step(sec, m1, nb, kly_mat4_identity(), 1.0f / 60.0f);
    memcpy(m1, rest, sizeof(KlyMat4) * nb);
    kly_char_secondary_step(sec, m1, nb, kly_mat4_translate(kly_v3(0.05f, 0, 0)), 1.0f / 60.0f);
    uint32_t hair_j = o->strands[0].first_joint + 1;
    KLY_EXPECT(memcmp(&m1[nj0 + 2], &rest[nj0 + 2], sizeof(KlyMat4)) != 0);
    KLY_EXPECT(memcmp(&m1[hair_j], &rest[hair_j], sizeof(KlyMat4)) == 0);
    kly_char_secondary_destroy(sec);
    /* bald: the chain the only strand, swinging */
    c.hair.style = KLY_CHAR_HAIR_BALD;
    kly_char_baker_update(bk, &c, &opt);
    o = kly_char_baker_result(bk);
    KLY_REQUIRE(o->strand_count == 1 && o->strands[0].part && o->strands[0].joint_count == 2);
    uint32_t hb = o->strands[0].first_joint, nbb = o->joint_count;
    KLY_REQUIRE(nbb <= nb && !strcmp(o->joints_desc[hb].name, "TestHorn1"));
    for (uint32_t j = 0; j < nbb; ++j) rest[j] = kly_mat4_translate(o->joints_desc[j].position);
    sec = kly_char_secondary_create(o, KLY_CHAR_REST_IDENTITY, NULL);
    KLY_REQUIRE(sec);
    memcpy(m1, rest, sizeof(KlyMat4) * nbb);
    kly_char_secondary_step(sec, m1, nbb, kly_mat4_identity(), 1.0f / 60.0f);
    memcpy(m1, rest, sizeof(KlyMat4) * nbb);
    moved_bits = kly_char_secondary_step(sec, m1, nbb, kly_mat4_translate(kly_v3(0.05f, 0, 0)), 1.0f / 60.0f);
    KLY_EXPECT((moved_bits & KLY_CHAR_SECONDARY_HAIR) && memcmp(&m1[hb + 1], &rest[hb + 1], sizeof(KlyMat4)) != 0);
    kly_char_secondary_destroy(sec);
    /* the bake as an animation mesh (every morph of the base and the parts
     * within its limits), garments in creases moved by a weight edit
     * written into it: each crease vertex one of the mesh's */
    c.live_morphs = true;
    c.shape.fat_thighs = 1.0f, c.shape.fat_hips = 1.0f;
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_PANTS, kly_v3(0.2f, 0.2f, 0.3f));
    kly_char_baker_update(bk, &c, &opt);
    c.shape.fat_thighs = 0.7f;
    KLY_EXPECT_EQ_INT(kly_char_baker_update(bk, &c, &opt), KLY_CHAR_DIRTY_MORPH_WEIGHTS | KLY_CHAR_DIRTY_CREASES);
    o = kly_char_baker_result(bk);
    KlyAnimMesh *am = kly_char_bake_anim_mesh(o, "character", 1);
    kly_log_info("parts: the animation mesh: %u morphs (at most %u), %u crease vertices", o->morph_count, KLY_ANIM_MAX_MORPHS, o->crease_count);
    KLY_REQUIRE(am != NULL);
    uint32_t bad_crease = 0;
    for (uint32_t k = 0; k < o->crease_count; ++k) bad_crease += o->crease_indices[k] >= kly_anim_mesh_geometry(am).vertex_count;
    KLY_EXPECT(o->crease_count > 0 && bad_crease == 0);
    KLY_EXPECT(kly_char_bake_apply_creases(o, am));
    kly_anim_mesh_destroy(am);
    kly_free(m1);
    kly_free(m2);
    kly_free(rest);
    kly_free(moved);
    kly_free(plain);
    kly_char_fini(&c);
    kly_char_baker_destroy(bk);
    kly_char_library_close(lib);
    kly_free(ear.bind), kly_free(ear.uv), kly_free(ear.skin), kly_free(ear.tri), kly_free(ear.bone);
    kly_free(ear.tgt[0].idx), kly_free(ear.tgt[0].d), kly_free(ear.tgt);
    kly_free(horn.bind), kly_free(horn.uv), kly_free(horn.skin), kly_free(horn.tri), kly_free(horn.bone);
    kly_char_base_free((KlyCharBase *)core);
}

/* ---- the proof parts (assets/character/parts, tools/blender/parts) ---- */

static void repo_path(const char *rel, char *out, size_t cap) {
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr repo = kly_path_dirname(tests);
    snprintf(out, cap, "%.*s%s%s", (int)repo.len, repo.ptr, repo.len ? "/" : "", rel);
}

static int joint_named(const KlyCharBake *o, const char *name) {
    for (uint32_t j = 0; j < o->joint_count; ++j)
        if (!strcmp(o->joints_desc[j].name, name)) return (int)j;
    return -1;
}

/* The committed part sources compiled against the base
 * (part_compile.c, as klyto-charbase does): each compiles the same twice
 * and loads, with its seam on its rings and the rest bound. In the bake,
 * on every gallery body and a young one, all four together leave no open
 * edge the body without them doesn't have (a limb cut on a part's far side takes
 * that side away); each parameter is a live morph that lands where a
 * re-bake puts the part; the tail's eight bones are one swinging chain;
 * the goat legs move the foot and toe joints on both sides and can't be
 * worn with shoes; the horns draw in their own material. (The previews:
 * tools/blender/parts.) */
/* A part vertex where its binding (blended: the mix) puts it on body
 * positions p, offsets unscaled (the bake's arithmetic at scale 1). */
static KlyVec3 bind_at(const CharBind *bd, const KlyVec3 *p) {
    if (bd->kind != BIND_TRIANGLE) return p[bd->a];
    KlyVec3 pa = p[bd->a], pb = p[bd->b], pc = p[bd->c];
    KlyVec3 q = kly_v3_add(kly_v3_add(kly_v3_scale(pa, 1.0f - bd->u - bd->v), kly_v3_scale(pb, bd->u)), kly_v3_scale(pc, bd->v));
    KlyVec3 n = kly_v3_norm(kly_v3_cross(kly_v3_sub(pb, pa), kly_v3_sub(pc, pa)));
    KlyVec3 t1 = kly_v3_norm(kly_v3_sub(pb, pa)), t2 = kly_v3_cross(n, t1);
    return kly_v3_add(q, kly_v3_add(kly_v3_add(kly_v3_scale(n, bd->off.x), kly_v3_scale(t1, bd->off.y)), kly_v3_scale(t2, bd->off.z)));
}

static KlyVec3 part_bind_at(const CharPartFile *f, uint32_t v, const KlyVec3 *p) {
    KlyVec3 a = bind_at(&f->bind[v], p);
    return f->blend && f->blend[v] > 0 ? kly_v3_lerp(a, bind_at(&f->bind2[v], p), f->blend[v]) : a;
}

KLY_TEST_SLOW(charbase_mh_part_sources) {
    NEED_MH(s);
    char src[600], dir[700], sub[800], path[900], err[512];
    repo_path("assets/character/parts", src, sizeof src);
    if (!kly_fs_is_dir(src)) {
        kly_log_info("test_charbase: no %s: case not checked", src);
        return;
    }
    CharBase *core = char_base2_load(s->core.data, s->core.len);
    KLY_REQUIRE(core && char_base2_load_extra(core, s->young.data, s->young.len));
    static const char *const ids[4] = { "ears_pointed", "horns", "tail", "goat_legs" };
    uint32_t part_nv[4] = { 0 };
    KlyStrBuf kept[4] = { 0 };
    snprintf(dir, sizeof dir, "%s/part_sources", kly_test_tmpdir());
    snprintf(sub, sizeof sub, "%s/parts", dir);
    KLY_REQUIRE(kly_fs_mkdirs(sub));
    for (int i = 0; i < 4; ++i) {
        char pd[700];
        snprintf(pd, sizeof pd, "%s/%s", src, ids[i]);
        KlyStrBuf a = { 0 }, b = { 0 };
        bool ok = part_compile(core, pd, &a, err, sizeof err);
        if (!ok) kly_log_info("part %s: %s", ids[i], err);
        KLY_REQUIRE(ok && part_compile(core, pd, &b, err, sizeof err));
        KLY_EXPECT(a.len == b.len && memcmp(a.data, b.data, a.len) == 0);
        CharPartFile *f = char_part_load(a.data, a.len, core->hash, core->nv, NULL);
        KLY_REQUIRE(f);
        /* seam vertices by body vertex: a copy pair split at a UV seam
         * (the tail's midline) counts once */
        uint32_t seam = 0, bound = 0, nseam = 0;
        uint8_t *on_body = kly_calloc(core->nv, 1);
        for (uint32_t v = 0; v < f->nv; ++v) {
            bound += f->bind[v].kind == BIND_TRIANGLE;
            if (f->bind[v].kind != BIND_VERTEX) continue;
            nseam++;
            if (f->bind[v].a < core->nv && !on_body[f->bind[v].a]) on_body[f->bind[v].a] = 1, seam++;
        }
        kly_free(on_body);
        uint32_t loop = 0;
        for (uint32_t r = 0; r < f->desc.ring_count; ++r) loop += core->rings[char_ring_find(f->desc.rings[r])].loop.len;
        kly_log_info("part %s: %u vertices (%u on the seam), %u triangles, %u bones, %u overrides, %u targets, %zu bytes", ids[i],
                     f->nv, seam, f->ntri, f->nbone, f->njovr, f->ntgt, (size_t)a.len);
        KLY_EXPECT_EQ_U64(seam, f->desc.kind == KLY_CHAR_PART_REPLACE ? loop : 0);
        KLY_EXPECT(bound > 0 && nseam + bound == f->nv);
        if (!strcmp(ids[i], "goat_legs")) {
            /* the hooves in the part's own colour (dark horn), the legs in the skin */
            KLY_EXPECT(!f->desc.material && f->desc.has_color && f->own_n > 0 && f->own_n < f->ntri);
            KLY_EXPECT(f->desc.color.x < 0.3f && f->desc.color.y < 0.3f && f->desc.color.z < 0.3f);
            /* the copied shin loops (follow): on a body vertex, offset zero,
             * three loops of the knee ring's length */
            uint32_t on = 0;
            for (uint32_t v = 0; v < f->nv; ++v) {
                const CharBind *bd = &f->bind[v];
                on += bd->kind == BIND_TRIANGLE && bd->u == 0 && bd->v == 0 && bd->off.x == 0 && bd->off.y == 0 && bd->off.z == 0;
            }
            KLY_EXPECT_EQ_U64(on, 3 * loop);
        }
        if (!strcmp(ids[i], "goat_legs") || !strcmp(ids[i], "tail")) {
            /* blended bindings (KCP2): near the seam on the body's faces,
             * toward one triangle farther out, the weight in (0, 1) */
            uint32_t mixed = 0;
            for (uint32_t v = 0; f->blend && v < f->nv; ++v) {
                if (!(f->blend[v] > 0)) continue;
                KLY_EXPECT(f->blend[v] < 1 && f->bind[v].kind == BIND_TRIANGLE && f->bind2[v].kind == BIND_TRIANGLE);
                mixed++;
            }
            kly_log_info("part %s: %u blended vertices", ids[i], mixed);
            KLY_EXPECT(mixed >= 2 * loop);
        }
        part_nv[i] = f->nv;
        char_part_free(f);
        snprintf(path, sizeof path, "%s/%s.kpb", sub, ids[i]);
        KLY_REQUIRE(kly_fs_write(path, a.data, a.len));
        kept[i] = a;
        kly_sb_free(&b);
    }
    KlyCharLibrary *lib = kly_char_library_create();
    kly_char_library_scan(lib, dir, core->hash);
    KLY_REQUIRE(kly_char_library_part_count(lib) == 4);
    KLY_EXPECT(kly_char_library_conflict(lib, "goat_legs", "shoes02") && kly_char_library_conflict(lib, "goat_legs", "shoes03"));
    const KlyCharPartDesc *ears = kly_char_library_find_part(lib, "ears_pointed");
    KLY_EXPECT(ears && ears->mirror && ears->param_count == 1 && !strcmp(ears->params[0].name, "point"));

    KlyCharGates gates = kly_char_gates_default();
    gates.young_ages = true;
    KlyCharBakeOptions opt = { .gates = gates, .no_textures = true };
    KlyCharBaker *bk = kly_char_baker_create((const KlyCharBase *)core);
    kly_char_baker_set_library(bk, lib);

    /* watertight on every body */
    for (int g = 0; g <= GALLERY_COUNT; ++g) {
        KlyCharacter c;
        if (g < GALLERY_COUNT) gallery_character(g, &c);
        else {
            kly_char_init(&c);
            c.shape.age = 6.0f;
        }
        /* (shoes hide the skin under them, opening it there; goat legs
         * drop them: the body measured without) */
        uint32_t no_shoes = 0;
        for (uint32_t gi = 0; gi < c.garments.len; ++gi)
            if (c.garments.data[gi].kind != KLY_CHAR_GARMENT_SHOES) c.garments.data[no_shoes++] = c.garments.data[gi];
        kly_vec_resize(&c.garments, no_shoes);
        kly_char_baker_update(bk, &c, &opt);
        uint32_t open0 = open_edges(core, kly_char_baker_result(bk));
        for (int i = 0; i < 4; ++i) KLY_REQUIRE(kly_char_add_part(&c, lib, ids[i]));
        kly_char_baker_update(bk, &c, &opt);
        const KlyCharBake *o = kly_char_baker_result(bk);
        uint32_t open1 = open_edges(core, o);
        kly_log_info("parts: body %d: %u open edges without the parts, %u with", g, open0, open1);
        KLY_EXPECT_EQ_U64(open1, open0);
        KLY_EXPECT(kly_char_bake_find_material(o, "part.horns") >= 0);
        KLY_EXPECT(joint_named(o, "Tail8") >= 0);
        /* a leg cut (gallery 2's left) takes that goat leg away, not the other */
        if (c.limbs[KLY_CHAR_LEG_LEFT].cut != KLY_CHAR_LIMB_FULL) {
            uint32_t nv1 = o->vertex_count;
            kly_vec_resize(&c.parts, 0);
            kly_char_baker_update(bk, &c, &opt);
            uint32_t nv0 = kly_char_baker_result(bk)->vertex_count;
            KLY_REQUIRE(kly_char_add_part(&c, lib, "goat_legs"));
            kly_char_baker_update(bk, &c, &opt);
            KLY_EXPECT_EQ_U64(kly_char_baker_result(bk)->vertex_count, nv0 + part_nv[3]);
            KLY_EXPECT(nv1 > nv0);
        }
        kly_char_fini(&c);
    }

    /* the parameters live, each against a re-bake at its value */
    KlyCharacter c;
    kly_char_init(&c);
    for (int i = 0; i < 4; ++i) KLY_REQUIRE(kly_char_add_part(&c, lib, ids[i]));
    static const struct {
        const char *id;
        int param;
        float value;
    } live[3] = { { "ears_pointed", 0, 0.9f }, { "horns", 0, 0.85f }, { "horns", 1, -0.6f } };
    for (int k = 0; k < 3; ++k) {
        KlyCharPart *cp = &c.parts.data[kly_char_find_part(&c, live[k].id)];
        float keep = cp->params[live[k].param];
        cp->params[live[k].param] = live[k].value;
        c.live_morphs = false;
        kly_char_baker_update(bk, &c, &opt);
        const KlyCharBake *o = kly_char_baker_result(bk);
        uint32_t nv = o->vertex_count;
        KlyVec3 *plain = kly_alloc(sizeof(KlyVec3) * nv), *moved = kly_alloc(sizeof(KlyVec3) * nv);
        memcpy(plain, o->positions, sizeof(KlyVec3) * nv);
        c.live_morphs = true;
        kly_char_baker_update(bk, &c, &opt);
        o = kly_char_baker_result(bk);
        KLY_REQUIRE(o->vertex_count == nv);
        char name[96];
        const KlyCharPartDesc *d = kly_char_library_find_part(lib, live[k].id);
        snprintf(name, sizeof name, "part.%s.%s", live[k].id, d->params[live[k].param].name);
        int32_t m = kly_char_bake_find_morph(o, name);
        KLY_REQUIRE(m >= 0);
        KLY_EXPECT(o->morphs[m].weight == live[k].value);
        kly_char_bake_apply_morphs(o, NULL, moved);
        float worst = 0, most = 0;
        for (uint32_t v = 0; v < nv; ++v) {
            worst = fmaxf(worst, kly_v3_dist(moved[v], plain[v]));
            most = fmaxf(most, kly_v3_dist(moved[v], o->positions[v]));
        }
        kly_log_info("parts: %s moves the part up to %.1f mm, %.4f mm from the re-bake", name, most * 1e3f, worst * 1e3f);
        KLY_EXPECT(most > 0.005f && worst < 0.0005f);
        kly_free(plain);
        kly_free(moved);
        cp->params[live[k].param] = keep;
    }
    c.live_morphs = false;

    /* the tail's chain and the goat legs' joints */
    KlyCharacter bare;
    kly_char_init(&bare);
    kly_char_baker_update(bk, &bare, &opt);
    const KlyCharBake *o = kly_char_baker_result(bk);
    uint32_t strands0 = o->strand_count;
    KlyVec3 foot0[2] = { o->joints_desc[J_FOOT_L].position, o->joints_desc[J_FOOT_R].position };
    KlyVec3 toe0 = o->joints_desc[J_TOE_L].position;
    kly_char_baker_update(bk, &c, &opt);
    o = kly_char_baker_result(bk);
    KLY_REQUIRE(o->strand_count == strands0 + 1);
    const KlyCharStrand *st = &o->strands[strands0];
    int t1 = joint_named(o, "Tail1");
    KLY_EXPECT(t1 >= 0 && st->first_joint == (uint32_t)t1 && st->joint_count == 8 && o->joints_desc[t1].parent == J_HIPS);
    KLY_EXPECT(joint_named(o, "Tail8") == t1 + 7);
    /* the digitigrade leg's joints (on the template: the fetlock 4 cm above
     * the ankle, the coronet 6 cm above the ball of the foot and 7 cm
     * behind it): the foot joint moves up to the fetlock, the toe joint to
     * the hoof below it and in front of it, so clips bend the leg there;
     * the right side is the mirror image */
    KlyVec3 f1 = o->joints_desc[J_FOOT_L].position, fr = o->joints_desc[J_FOOT_R].position;
    KlyVec3 t1p = o->joints_desc[J_TOE_L].position, tr = o->joints_desc[J_TOE_R].position;
    kly_log_info("parts: the left foot joint moves from (%.3f %.3f %.3f) to (%.3f %.3f %.3f), the toe joint from (%.3f %.3f %.3f) to "
                 "(%.3f %.3f %.3f)",
                 foot0[0].x, foot0[0].y, foot0[0].z, f1.x, f1.y, f1.z, toe0.x, toe0.y, toe0.z, t1p.x, t1p.y, t1p.z);
    KLY_EXPECT(f1.y > foot0[0].y + 0.025f && fabsf(f1.z - foot0[0].z) < 0.04f);
    KLY_EXPECT(t1p.y < f1.y - 0.015f && t1p.z > f1.z + 0.025f);
    KLY_EXPECT(t1p.y > toe0.y + 0.03f && t1p.z < toe0.z - 0.03f);
    KLY_EXPECT(fabsf(fr.x + f1.x) < 1e-4f && fabsf(fr.y - f1.y) < 1e-4f && fabsf(fr.z - f1.z) < 1e-4f && fr.y > foot0[1].y + 0.025f);
    KLY_EXPECT(fabsf(tr.x + t1p.x) < 1e-4f && fabsf(tr.y - t1p.y) < 1e-4f && fabsf(tr.z - t1p.z) < 1e-4f);
    KLY_EXPECT(!strcmp(o->joints_desc[J_FOOT_L].name, "LeftFoot"));

    /* goat legs with trousers and shoes: the shoes can't be worn with them
     * (adding the part and the sanitizing drop them, and the bake doesn't
     * draw them while the description lists them); the trousers are cut
     * round the knee rings' holes (attach_cut: below the knees gone) and
     * keep the rest */
    {
        KLY_EXPECT(kly_char_library_conflict_garment(lib, "goat_legs", KLY_CHAR_GARMENT_SHOES));
        KLY_EXPECT(!kly_char_library_conflict_garment(lib, "goat_legs", KLY_CHAR_GARMENT_PANTS));
        KLY_EXPECT(!kly_char_library_conflict_garment(lib, "tail", KLY_CHAR_GARMENT_SHOES));
        KlyCharacter gc;
        kly_char_init(&gc);
        kly_char_add_garment(&gc, KLY_CHAR_GARMENT_PANTS, kly_v3(0.2f, 0.3f, 0.5f));
        kly_char_add_garment(&gc, KLY_CHAR_GARMENT_SHOES, kly_v3(0.1f, 0.1f, 0.1f));
        kly_char_baker_update(bk, &gc, &opt);
        o = kly_char_baker_result(bk);
        uint32_t pants0 = submesh_indices(o, "garment.pants");
        KLY_EXPECT(pants0 > 0 && submesh_indices(o, "garment.shoes") > 0);
        KLY_REQUIRE(kly_char_add_part(&gc, lib, "goat_legs"));
        KLY_EXPECT(gc.garments.len == 1 && gc.garments.data[0].kind == KLY_CHAR_GARMENT_PANTS);
        kly_char_add_garment(&gc, KLY_CHAR_GARMENT_SHOES, kly_v3(0.1f, 0.1f, 0.1f));
        uint8_t *gone = kly_calloc(core->nf, 1);
        uint32_t grings[2];
        static const char *const knees[2] = { "knee_l", "knee_r" };
        for (int k = 0; k < 2; ++k) {
            int r = char_ring_find(knees[k]);
            KLY_REQUIRE(r >= 0);
            grings[k] = (uint32_t)r;
            for (uint32_t i = 0; i < core->rings[r].far.len; ++i) gone[core->rings[r].far.data[i]] = 1;
        }
        CharHoles *holes = char_holes_create(core, grings, 2, gone, NULL);
        CharAttach pa, pc;
        KLY_REQUIRE(attach_garment(core, KLY_CHAR_GARMENT_PANTS, 0, &pa));
        KLY_REQUIRE(attach_cut(core, &pa, holes, CHAR_GARMENT_BIND_PARTS, &pc));
        KLY_REQUIRE(pc.tri_face.len * 3 == pc.tri.len);
        uint32_t drawn = pc.tri_face.len, under = 0;
        for (uint32_t i = 0; i < pc.tri.len; ++i)
            under += char_holes_at(core, holes, &pc.bind.data[pc.tri.data[i]], pc.p.data[pc.tri.data[i]]) < -0.0015f;
        KLY_EXPECT(under == 0);
        attach_free(&pc);
        char_holes_free(holes);
        for (int run = 0; run < 2; ++run) {
            kly_char_baker_update(bk, &gc, &opt);
            o = kly_char_baker_result(bk);
            uint32_t got = submesh_indices(o, "garment.pants");
            if (!run) kly_log_info("parts: trousers over goat legs draw %u of their %u triangles", got / 3, pa.tri_face.len);
            KLY_EXPECT_EQ_U64(got, 3 * drawn);
            KLY_EXPECT_EQ_U64(submesh_indices(o, "garment.shoes"), 0);
        }
        KLY_EXPECT(drawn > 0 && 3 * drawn < pants0);
        attach_free(&pa);
        kly_free(gone);
        KlyCharGates gg = kly_char_gates_default();
        KLY_EXPECT(kly_char_sanitize_with_library(&gc, &gg, lib) > 0);
        KLY_EXPECT(gc.garments.len == 1 && gc.garments.data[0].kind == KLY_CHAR_GARMENT_PANTS);
        kly_char_fini(&gc);
    }
    kly_char_fini(&bare);
    kly_char_fini(&c);
    kly_char_baker_destroy(bk);
    kly_char_library_close(lib);
    /* the base moved up 6.5 mm and scaled by 1.01 as a whole: the sources
     * still compile (fitted by _BODY and the fit points), their vertices
     * where the bindings put them moved and scaled the same way */
    KlyVec3 *v_old = kly_alloc(sizeof(KlyVec3) * core->nv);
    memcpy(v_old, core->v0, sizeof(KlyVec3) * core->nv);
    for (uint32_t v = 0; v < core->nv; ++v)
        core->v0[v] = kly_v3_add(kly_v3_scale(core->v0[v], 1.01f), kly_v3(0, 0.0065f, 0));
    for (int i = 0; i < 4; ++i) {
        char pd[700];
        snprintf(pd, sizeof pd, "%s/%s", src, ids[i]);
        KlyStrBuf a = { 0 };
        bool ok = part_compile(core, pd, &a, err, sizeof err);
        if (!ok) kly_log_info("part %s on the moved base: %s", ids[i], err);
        KLY_REQUIRE(ok);
        CharPartFile *f = char_part_load(a.data, a.len, core->hash, core->nv, NULL);
        CharPartFile *g = char_part_load(kept[i].data, kept[i].len, core->hash, core->nv, NULL);
        KLY_REQUIRE(f && g && f->nv == g->nv);
        uint32_t differ = 0;
        float off = 0;
        for (uint32_t v = 0; v < f->nv; ++v) {
            differ += f->bind[v].kind != g->bind[v].kind || (f->blend && f->blend[v] > 0) != (g->blend && g->blend[v] > 0);
            KlyVec3 want = kly_v3_add(kly_v3_scale(part_bind_at(g, v, v_old), 1.01f), kly_v3(0, 0.0065f, 0));
            off = fmaxf(off, kly_v3_dist(part_bind_at(f, v, core->v0), want));
        }
        kly_log_info("part %s on the moved base: %u bindings of another kind, vertices within %.4f mm", ids[i], differ, (double)off * 1e3);
        KLY_EXPECT_EQ_U64(differ, 0);
        KLY_EXPECT(off < 2e-5f);
        char_part_free(f);
        char_part_free(g);
        kly_sb_free(&a);
    }
    /* a ring's shape changed (one sacrum vertex 1 mm out): the tail fails */
    core->v0[core->rings[char_ring_find("sacrum")].loop.data[0]].z -= 0.001f;
    KlyStrBuf a = { 0 };
    char tp[700];
    snprintf(tp, sizeof tp, "%s/tail", src);
    KLY_EXPECT(!part_compile(core, tp, &a, err, sizeof err) && strstr(err, "regenerate") != NULL);
    kly_sb_free(&a);
    for (int i = 0; i < 4; ++i) kly_sb_free(&kept[i]);
    kly_free(v_old);
    kly_char_base_free((KlyCharBase *)core);
}

/* The expression correctives (mh_expr_pairs.c): driven by one shape or a
 * pair, each a hat a half, quarter or eighth wide about a lattice point,
 * on face vertices of the body only, named after their drivers and node
 * ("a@0.500", "a~c@ij", "a^c@ij": the bake's pair_small), and every one
 * of a side has its mirror's on the other. (That they keep the lips and
 * lids apart: character_expressions_every_pair and the tests after it.) */
KLY_TEST(charbase_mh_expression_correctives) {
    NEED_MH(s);
    if (!env_dir("KLY_TEST_MH_FACEUNITS")) return;
    const CharBase *b = s->build.base;
    uint32_t single = 0, pair = 0, unmatched = 0;
    for (uint32_t i = 0; i < b->nt; ++i) {
        const CharTarget *t = &b->targets[i];
        if (t->kind != TK_CORRECTIVE) continue;
        KLY_EXPECT(t->count > 0 && t->deye == 0 && t->drv_n >= 1 && t->drv_n <= 2);
        for (uint32_t k = 0; k < t->count; ++k) KLY_EXPECT(b->t_idx.data[t->first + k] < b->nv);
        int m[2] = { -1, -1 };
        for (uint32_t k = 0; k < t->drv_n; ++k) {
            KLY_EXPECT(t->drv[k] >= 0 && t->drv[k] < KLY_CHAR_EXPRESSION_COUNT);
            float w = t->drv_peak[k], step = w - t->drv_lo[k];
            KLY_EXPECT(step == 0.5f || step == 0.25f || step == 0.125f);
            KLY_EXPECT(t->drv_hi[k] - w == step && w > 0 && w <= 1);
            char name[64];
            snprintf(name, sizeof name, "%s", char_expression_names[t->drv[k]]);
            char *l = strstr(name, "Left"), *r = strstr(name, "Right");
            if (l) memmove(l + 5, l + 4, strlen(l + 4) + 1), memcpy(l, "Right", 5);
            else if (r) memmove(r + 4, r + 5, strlen(r + 5) + 1), memcpy(r, "Left", 4);
            m[k] = kly_char_expression_find(name);
            KLY_EXPECT(m[k] >= 0);
        }
        if (t->drv_n == 2) {
            KLY_EXPECT(t->drv[0] < t->drv[1] && strpbrk(t->name, "~^") != NULL);
            pair++;
        } else {
            KLY_EXPECT(strchr(t->name, '@') != NULL && strpbrk(t->name, "*&<>~^") == NULL);
            single++;
        }
        /* the mirror's: the drivers mirrored, at the same weights */
        bool self = m[0] == t->drv[0] && (t->drv_n == 1 || m[1] == t->drv[1]);
        bool swapped = t->drv_n == 2 && m[0] == t->drv[1] && m[1] == t->drv[0];
        if (self || swapped) continue;
        bool found = false;
        for (uint32_t j = 0; j < b->nt && !found; ++j) {
            const CharTarget *u = &b->targets[j];
            if (u->kind != TK_CORRECTIVE || u->drv_n != t->drv_n || u->count != t->count) continue;
            if (t->drv_n == 1) found = u->drv[0] == m[0] && u->drv_peak[0] == t->drv_peak[0];
            else
                for (int o = 0; o < 2 && !found; ++o)
                    found = u->drv[o] == m[0] && u->drv[1 - o] == m[1] && u->drv_peak[o] == t->drv_peak[0] && u->drv_peak[1 - o] == t->drv_peak[1];
        }
        unmatched += !found;
    }
    kly_log_info("expression correctives: %u of one shape, %u of pairs", single, pair);
    KLY_EXPECT(single > 0 && pair > 50 && single + pair < 2000);
    KLY_EXPECT_EQ_INT(unmatched, 0);
}

/* ---- a project's own parts and wear against a cooked base ---- */

/* The rebuilt base carries the importer's vertex map (MHMAP): the build's
 * own, read back the same from the core file, and the same in
 * klyto-charbase's files (the suites' base). */
KLY_TEST_SLOW(charbase_mh_map_round_trip) {
    NEED_MH(s);
    const CharBase *b = s->build.base;
    KLY_REQUIRE(b->mh_map && b->mh_no == s->build.obj.nv);
    KLY_EXPECT(memcmp(b->mh_map, s->build.map, sizeof(int32_t) * b->mh_no) == 0);
    CharBase *core = char_base2_load(s->core.data, s->core.len);
    KLY_REQUIRE(core);
    KLY_EXPECT(core->mh_no == b->mh_no && core->mh_map && memcmp(core->mh_map, b->mh_map, sizeof(int32_t) * b->mh_no) == 0);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < core->mh_no; ++i) kept += core->mh_map[i] >= 0;
    KLY_EXPECT_EQ_U64(kept, core->nv + core->nh);
    const char *dir = env_dir("KLY_TEST_CHAR_BASE");
    if (dir) {
        char p[700];
        snprintf(p, sizeof p, "%s/%s", dir, kly_char_base_file_names[0]);
        CharBase *built = (CharBase *)kly_char_base_read(p);
        KLY_REQUIRE(built);
        KLY_EXPECT(built->mh_no == core->mh_no && built->mh_map &&
                   memcmp(built->mh_map, core->mh_map, sizeof(int32_t) * core->mh_no) == 0);
        kly_char_base_free((KlyCharBase *)built);
    }
    kly_char_base_free((KlyCharBase *)core);
}

static bool same_file(const MhWearOut *a, const MhWearOut *b, const char *name) {
    const MhWearFile *x = NULL, *y = NULL;
    for (uint32_t i = 0; i < a->files.len; ++i)
        if (!strcmp(a->files.data[i].name, name)) x = &a->files.data[i];
    for (uint32_t i = 0; i < b->files.len; ++i)
        if (!strcmp(b->files.data[i].name, name)) y = &b->files.data[i];
    return x && y && x->bytes.len == y->bytes.len && !memcmp(x->bytes.data, y->bytes.data, x->bytes.len);
}

static void copy_dir_files(const char *src, const char *dst) {
    KLY_REQUIRE(kly_fs_mkdirs(dst));
    KlyPathList names = { 0 };
    KLY_REQUIRE(kly_fs_list(src, &names));
    for (uint32_t i = 0; i < names.len; ++i) {
        char a[900], b[900];
        snprintf(a, sizeof a, "%s/%s", src, names.data[i]);
        snprintf(b, sizeof b, "%s/%s", dst, names.data[i]);
        if (kly_fs_is_dir(a)) continue;
        size_t n = 0;
        char *d = kly_fs_read(a, &n);
        KLY_REQUIRE(d);
        KLY_CHECK(kly_fs_write(b, d, n));
        kly_free(d);
    }
    kly_fs_list_free(&names);
}

/* A starter item (shoes02) converted against the cooked base alone (the
 * core file read back: its MHMAP, no MakeHuman build), as the editor does
 * on import, gives the full build's bytes: the .kwear and its texture.
 * Copied into a project folder with a licence file that says what the
 * manifest says, it converts to the same bytes again; its licence lines
 * name it and its copyright holders. */
KLY_TEST_SLOW(charbase_mh_wear_from_cooked_base) {
    NEED_MH(s);
    const char *sys = env_dir("KLY_TEST_MH_SYSTEM");
    if (!sys) return;
    CharBase *core = char_base2_load(s->core.data, s->core.len);
    KLY_REQUIRE(core && core->mh_map);
    static const char list[] = "shoes02 clothing clothes/shoes02/shoes02\n";
    MhWearOut full;
    char err[512] = "";
    bool ok = mh_wear_convert(s->build.base, core->hash, sys, list, sizeof list - 1, &full, err, sizeof err);
    if (!ok) kly_test_fail(__FILE__, __LINE__, "full build: %s", err);
    KLY_REQUIRE(ok);
    /* the same item from the cooked base, described as the manifest does */
    char dir[700];
    snprintf(dir, sizeof dir, "%s/assets/clothes/shoes02", sys);
    if (!kly_fs_is_dir(dir)) snprintf(dir, sizeof dir, "%s/clothes/shoes02", sys);
    MhWearItem it = { .id = "shoes02", .kind = KLY_CHAR_WEAR_CLOTHING, .label = "Shoes 02", .author = "core-assets", .licence = "CC0" };
    MhWearOut one = { 0 };
    ok = mh_wear_convert_item(core, core->hash, dir, "shoes02", &it, &one, err, sizeof err);
    if (!ok) kly_test_fail(__FILE__, __LINE__, "from the cooked base: %s", err);
    KLY_REQUIRE(ok);
    KLY_EXPECT_EQ_U64(one.files.len, full.files.len);
    KLY_EXPECT(same_file(&full, &one, "shoes02.kwear") && same_file(&full, &one, "shoes02_diffuse.png"));
    /* klyto-charbase's own file for it: the same bytes as well */
    const char *built = env_dir("KLY_TEST_CHAR_BASE");
    if (built) {
        char p[800];
        snprintf(p, sizeof p, "%s/wear/shoes02.kwear", built);
        size_t n = 0;
        char *d = kly_fs_read(p, &n);
        if (d) {
            const MhWearFile *f = &one.files.data[0];
            for (uint32_t i = 0; i < one.files.len; ++i)
                if (!strcmp(one.files.data[i].name, "shoes02.kwear")) f = &one.files.data[i];
            KLY_EXPECT(n == f->bytes.len && !memcmp(d, f->bytes.data, n));
        }
        kly_free(d);
    }
    /* as a project's own: a folder with a licence file */
    char proj[700];
    snprintf(proj, sizeof proj, "%s/own_wear/shoes02", kly_test_tmpdir());
    kly_fs_remove_tree(proj);
    copy_dir_files(dir, proj);
    char lic[800];
    snprintf(lic, sizeof lic, "%s/licence", proj);
    static const char text[] = "# what the manifest says\nlabel: Shoes 02\nauthor: core-assets\nlicence: CC0\nhttps://example.org/shoes\n";
    KLY_CHECK(kly_fs_write(lic, text, sizeof text - 1));
    MhWearItem src;
    KlyStrBuf extra = { 0 };
    char note[256];
    KLY_REQUIRE(mh_wear_source(proj, "shoes02", &src, &extra, note, sizeof note, err, sizeof err));
    KLY_EXPECT(!note[0] && src.kind == KLY_CHAR_WEAR_CLOTHING);
    KLY_EXPECT_STR(src.label, "Shoes 02");
    KLY_EXPECT_STR(src.licence, "CC0");
    KLY_EXPECT_STR(kly_sb_cstr(&extra), "https://example.org/shoes\n");
    MhWearOut own = { 0 };
    KLY_REQUIRE(mh_wear_convert_item(core, core->hash, proj, "shoes02", &src, &own, err, sizeof err));
    KLY_EXPECT(same_file(&full, &own, "shoes02.kwear") && same_file(&full, &own, "shoes02_diffuse.png"));
    KlyStrBuf entry = { 0 };
    char clo[800];
    snprintf(clo, sizeof clo, "%s/shoes02.mhclo", proj);
    mh_wear_licence_entry(&entry, src.label, mh_wear_kind_name(src.kind), src.id, src.author, src.licence, "assets/x/shoes02.mhclo", clo,
                          kly_sb_cstr(&extra));
    KLY_EXPECT(strstr(kly_sb_cstr(&entry), "Shoes 02 (clothing): shoes02") && strstr(kly_sb_cstr(&entry), "Copyright") &&
               strstr(kly_sb_cstr(&entry), "  https://example.org/shoes\n"));
    /* without the licence file: converts, licence "not given", a note */
    KLY_CHECK(kly_fs_remove(lic));
    KLY_REQUIRE(mh_wear_source(proj, "shoes02", &src, NULL, note, sizeof note, err, sizeof err));
    KLY_EXPECT(note[0] && !strcmp(src.licence, "not given"));
    /* an id that isn't one: refused with the reason */
    KLY_EXPECT(!mh_wear_source(proj, "Shoes-02", &src, NULL, note, sizeof note, err, sizeof err) && strstr(err, "id"));
    /* a base without the map: refused, not mis-bound (a valid item again:
     * the refused source above left src cleared) */
    KLY_REQUIRE(mh_wear_source(proj, "shoes02", &src, NULL, note, sizeof note, err, sizeof err));
    int32_t *map = core->mh_map;
    core->mh_map = NULL;
    MhWearOut none = { 0 };
    KLY_EXPECT(!mh_wear_convert_item(core, core->hash, proj, "shoes02", &src, &none, err, sizeof err) && strstr(err, "MHMAP"));
    core->mh_map = map;
    mh_wear_out_free(&none);
    kly_sb_free(&entry);
    kly_sb_free(&extra);
    mh_wear_out_free(&own);
    mh_wear_out_free(&one);
    mh_wear_out_free(&full);
    kly_char_base_free((KlyCharBase *)core);
}

/* A part source copied into a project folder (the engine's tail) compiles
 * to the bytes the committed one does and says what its licence node
 * says; broken sources report why: a mesh that isn't there, an unknown
 * node, a folder not named for the part, a ring of the base that the part
 * doesn't close. */
KLY_TEST_SLOW(charbase_part_source_errors) {
    NEED_MH(s);
    char src[600], err[512];
    repo_path("assets/character/parts/tail", src, sizeof src);
    if (!kly_fs_is_dir(src)) return;
    CharBase *core = char_base2_load(s->core.data, s->core.len);
    KLY_REQUIRE(core && char_base2_load_extra(core, s->anat.data, s->anat.len) && char_base2_load_extra(core, s->young.data, s->young.len));
    KlyStrBuf want = { 0 }, got = { 0 };
    KLY_REQUIRE(part_compile(core, src, &want, err, sizeof err));
    char dir[700], kpart[800];
    snprintf(dir, sizeof dir, "%s/own_parts/tail", kly_test_tmpdir());
    kly_fs_remove_tree(dir);
    copy_dir_files(src, dir);
    snprintf(kpart, sizeof kpart, "%s/part.kpart", dir);
    size_t n = 0;
    char *orig = kly_fs_read(kpart, &n);
    KLY_REQUIRE(orig);
    KlyStrBuf t = { 0 };
    kly_sb_append(&t, (KlyStr){ orig, n });
    kly_sb_append_c(&t, "licence \"CC-BY 4.0\" author=\"Someone\"\n");
    KLY_CHECK(kly_fs_write(kpart, t.data, t.len));
    PartSourceInfo info;
    KLY_REQUIRE(part_compile_ex(core, dir, &got, &info, err, sizeof err));
    KLY_EXPECT(got.len == want.len && !memcmp(got.data, want.data, want.len));
    KLY_EXPECT_STR(info.id, "tail");
    KLY_EXPECT_STR(info.label, "Tail");
    KLY_EXPECT_STR(info.licence, "CC-BY 4.0");
    KLY_EXPECT_STR(info.author, "Someone");
    /* a mesh that isn't there */
    kly_sb_clear(&t);
    kly_sb_append(&t, (KlyStr){ orig, n });
    char *m = strstr(t.data, "\"tail.glb\"");
    KLY_REQUIRE(m);
    memcpy(m, "\"tale.glb\"", 10);
    KLY_CHECK(kly_fs_write(kpart, t.data, t.len));
    kly_sb_clear(&got);
    KLY_EXPECT(!part_compile_ex(core, dir, &got, &info, err, sizeof err) && strstr(err, "tale.glb") && strstr(err, "glTF"));
    /* an unknown node, with its line */
    kly_sb_clear(&t);
    kly_sb_append(&t, (KlyStr){ orig, n });
    kly_sb_append_c(&t, "wings 2\n");
    KLY_CHECK(kly_fs_write(kpart, t.data, t.len));
    KLY_EXPECT(!part_compile_ex(core, dir, &got, &info, err, sizeof err) && strstr(err, "unknown node") && strstr(err, "line"));
    /* a ring the part's seam doesn't run (the waist for the tail's sacrum) */
    kly_sb_clear(&t);
    kly_sb_append(&t, (KlyStr){ orig, n });
    kly_sb_append_c(&t, "ring \"waist\"\n");
    KLY_CHECK(kly_fs_write(kpart, t.data, t.len));
    KLY_EXPECT(!part_compile_ex(core, dir, &got, &info, err, sizeof err) && err[0]);
    kly_log_info("tail with the waist ring: %s", err);
    /* a folder not named for the part */
    KLY_CHECK(kly_fs_write(kpart, orig, n));
    char moved[800];
    snprintf(moved, sizeof moved, "%s/own_parts/tail2", kly_test_tmpdir());
    kly_fs_remove_tree(moved);
    KLY_REQUIRE(kly_fs_rename(dir, moved));
    KLY_EXPECT(!part_compile_ex(core, moved, &got, &info, err, sizeof err) && strstr(err, "directory's name"));
    kly_free(orig);
    kly_sb_free(&t);
    kly_sb_free(&want);
    kly_sb_free(&got);
    kly_char_base_free((KlyCharBase *)core);
}
