/* Character creator core: parameters and gating, base generation
 * (determinism, topology, skeleton, weights, UVs), targets, bakes,
 * clothing fit, .kchar files and performance.
 *
 * KLY_CHAR_DUMP=<dir> writes OBJ files of the template and some bakes. */
#include "kly_test.h"
#include "character/character_internal.h"
#include "kly/character.h"
#include "kly/mem.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static KlyCharBase *g_base;

static const KlyCharBase *shared_base(void) {
    kly_test_allow_leaks();
    if (!g_base) g_base = kly_char_base_generate(&(KlyCharBaseDesc){ .anatomy = true });
    return g_base;
}

static void dump_obj(const char *name, const KlyVec3 *p, uint32_t nv, const uint32_t *quads, uint32_t nf) {
    const char *dir = getenv("KLY_CHAR_DUMP");
    if (!dir) return;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.obj", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    for (uint32_t v = 0; v < nv; ++v) fprintf(f, "v %.5f %.5f %.5f\n", p[v].x, p[v].y, p[v].z);
    for (uint32_t i = 0; i < nf; ++i)
        fprintf(f, "f %u %u %u %u\n", quads[4 * i] + 1, quads[4 * i + 1] + 1, quads[4 * i + 2] + 1, quads[4 * i + 3] + 1);
    fclose(f);
}

/* ---- parameters ---- */

KLY_TEST(character_defaults_are_constants_and_independent) {
    KlyCharacter c, d;
    kly_char_init(&c);
    kly_char_init(&d);
    uint32_t n = kly_char_param_count();
    KLY_EXPECT(n > 60);
    int32_t pres = kly_char_param_find("presentation");
    KLY_REQUIRE(pres >= 0);
    KlyCharGates g = kly_char_gates_default();
    for (uint32_t i = 0; i < n; ++i) {
        const KlyCharParamInfo *in = kly_char_param_info(i);
        KLY_EXPECT(kly_char_get(&c, i) == in->def);
        KLY_EXPECT(in->min <= in->def && in->def <= in->max);
        KLY_EXPECT(in->label && in->label[0] && in->id && in->path);
    }
    /* changing presentation touches nothing else, at any value */
    const float values[] = { -1.0f, -0.4f, 0.3f, 1.0f };
    for (uint32_t k = 0; k < KLY_ARRAY_COUNT(values); ++k) {
        KLY_EXPECT(kly_char_set(&c, (uint32_t)pres, values[k], &g));
        kly_char_sanitize(&c, &g);
        for (uint32_t i = 0; i < n; ++i)
            if (i != (uint32_t)pres) KLY_EXPECT(kly_char_get(&c, i) == kly_char_get(&d, i));
        for (uint32_t i = 0; i < kly_char_choice_count(); ++i) KLY_EXPECT(kly_char_get_choice(&c, i) == kly_char_get_choice(&d, i));
        for (uint32_t i = 0; i < kly_char_toggle_count(); ++i) KLY_EXPECT(kly_char_get_toggle(&c, i) == kly_char_get_toggle(&d, i));
    }
    /* a fresh description after presentation changes still has the same defaults */
    KlyCharacter e;
    kly_char_init(&e);
    KLY_EXPECT(kly_char_equal(&e, &d));
    /* nothing is labelled by sex or gender */
    static const char *const banned[] = { "male", "female", "man", "woman", "boy", "girl", "gender", "sex" };
    for (uint32_t i = 0; i < n; ++i) {
        const KlyCharParamInfo *in = kly_char_param_info(i);
        const char *texts[4] = { in->id, in->label, in->label_min, in->label_max };
        for (int t = 0; t < 4; ++t)
            for (uint32_t b = 0; b < KLY_ARRAY_COUNT(banned); ++b) {
                char low[128];
                size_t l = strlen(texts[t]);
                for (size_t q = 0; q <= l && q < sizeof low; ++q) low[q] = (char)((texts[t][q] >= 'A' && texts[t][q] <= 'Z') ? texts[t][q] + 32 : texts[t][q]);
                /* whole words only */
                const char *hit = strstr(low, banned[b]);
                bool word = hit && (hit == low || hit[-1] == ' ' || hit[-1] == '_') &&
                            (hit[strlen(banned[b])] == 0 || hit[strlen(banned[b])] == ' ' || hit[strlen(banned[b])] == '_');
                KLY_EXPECT(!word);
            }
    }
    kly_char_fini(&c);
    kly_char_fini(&d);
    kly_char_fini(&e);
}

KLY_TEST(character_metadata_tables) {
    KLY_EXPECT(kly_char_param_find("hip_width") >= 0);
    KLY_EXPECT(kly_char_param_find("nope") < 0);
    for (uint32_t i = 0; i < kly_char_choice_count(); ++i) {
        const KlyCharChoiceInfo *c = kly_char_choice_info(i);
        KLY_EXPECT(c->option_count >= 2 && c->def >= 0 && (uint32_t)c->def < c->option_count);
        KLY_EXPECT(kly_char_choice_find(c->id) == (int32_t)i);
    }
    for (uint32_t i = 0; i < kly_char_param_count(); ++i) {
        const KlyCharParamInfo *p = kly_char_param_info(i);
        KLY_EXPECT(kly_char_param_find(p->id) == (int32_t)i);
        KLY_EXPECT(p->group < KLY_CHAR_GROUP_COUNT && kly_char_group_label(p->group)[0]);
    }
    KLY_EXPECT_EQ_INT(kly_char_joint_count(), J_COUNT);
    for (uint32_t j = 0; j < kly_char_joint_count(); ++j) {
        KLY_EXPECT(kly_char_joint_parent(j) < (int32_t)j);
        KLY_EXPECT(kly_char_joint_find(kly_char_joint_name(j)) == (int32_t)j);
    }
    KLY_EXPECT(kly_char_joint_find("LeftForeArm") >= 0 && kly_char_joint_find("RightToeBase") >= 0);
    KLY_EXPECT_EQ_INT(kly_char_expression_find("jawOpen"), 17);
    KLY_EXPECT_EQ_INT(kly_char_expression_find("tongueOut"), KLY_CHAR_EXPRESSION_COUNT - 1);
}

/* Every combination of the nudity gates and ages around the adult line. */
KLY_TEST(character_gating_every_combination) {
    const float ages[] = { 6.0f, 12.0f, 17.99f, 18.0f, 40.0f, 90.0f };
    int32_t chest = kly_char_param_find("chest_size"), gsize = kly_char_param_find("genital_size");
    int32_t age_i = kly_char_param_find("age"), gen = kly_char_choice_find("genitals");
    for (int mask = 0; mask < 32; ++mask)
        for (uint32_t a = 0; a < KLY_ARRAY_COUNT(ages); ++a) {
            KlyCharGates g = kly_char_gates_default();
            g.project_nudity = mask & 1;
            g.player_nudity = (mask >> 1) & 1;
            g.young_ages = (mask >> 3) & 1;
            g.chest_form_needs_nudity = (mask >> 4) & 1;
            bool char_ok = (mask >> 2) & 1;
            KlyCharacter c;
            kly_char_init(&c);
            c.nudity = char_ok;
            /* start adult with anatomy set (where allowed), then move the age */
            bool adult_nudity = g.project_nudity && g.player_nudity && char_ok;
            bool adult_chest = !g.chest_form_needs_nudity || adult_nudity;
            KLY_EXPECT(kly_char_set(&c, (uint32_t)chest, 0.8f, &g) == adult_chest);
            KLY_EXPECT(kly_char_set_choice(&c, (uint32_t)gen, KLY_CHAR_GENITALS_VULVA, &g) == adult_nudity);
            KLY_EXPECT(kly_char_set(&c, (uint32_t)gsize, 0.5f, &g) == adult_nudity);
            kly_char_set(&c, (uint32_t)age_i, ages[a], &g);
            float lo, hi;
            kly_char_param_range((uint32_t)age_i, &g, &lo, &hi);
            KLY_EXPECT(c.shape.age >= lo && c.shape.age <= hi);
            KLY_EXPECT(lo == (g.young_ages ? KLY_CHAR_MIN_AGE : KLY_CHAR_ADULT_AGE));
            bool adult = c.shape.age >= KLY_CHAR_ADULT_AGE;
            KLY_EXPECT(kly_char_is_adult(&c) == adult);
            KLY_EXPECT(kly_char_nudity_allowed(&c, &g) == (adult && adult_nudity));
            KLY_EXPECT(kly_char_chest_allowed(&c, &g) == (adult && adult_chest));
            if (!adult) {
                /* nothing anatomical survives below the adult age */
                KLY_EXPECT(c.anatomy.chest_size == 0 && c.anatomy.genitals == 0 && c.anatomy.genital_size == 0);
                KLY_EXPECT(!kly_char_set(&c, (uint32_t)chest, 0.5f, &g));
                KLY_EXPECT(!kly_char_set_choice(&c, (uint32_t)gen, KLY_CHAR_GENITALS_PENIS, &g));
                /* even data written behind the API's back is cleared */
                c.anatomy.chest_size = 0.7f;
                c.anatomy.genitals = KLY_CHAR_GENITALS_PENIS;
                c.nudity = true;
                kly_char_sanitize(&c, &g);
                KLY_EXPECT(c.anatomy.chest_size == 0 && c.anatomy.genitals == 0 && !c.nudity);
            } else {
                KLY_EXPECT(c.anatomy.chest_size == (adult_chest ? 0.8f : 0.0f));
                KLY_EXPECT(c.anatomy.genitals == (adult_nudity ? KLY_CHAR_GENITALS_VULVA : 0));
            }
            kly_char_fini(&c);
        }
}

KLY_TEST(character_sanitize_clamps_and_repairs) {
    KlyCharacter c;
    kly_char_init(&c);
    KlyCharGates g = kly_char_gates_default();
    c.shape.hip_width = 7.0f;
    c.shape.leg_length = NAN;
    c.shape.age = 3.0f;
    c.skin.undertone = 99;
    c.hair.dye = kly_v3(2, -1, INFINITY);
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_PANTS, kly_v3(0.2f, 0.2f, 0.3f));
    kly_vec_push(&c.garments, (KlyCharGarment){ 77, { 0, 0, 0 } });
    uint32_t fixes = kly_char_sanitize(&c, &g);
    KLY_EXPECT(fixes >= 6);
    KLY_EXPECT(c.shape.hip_width == 1.0f && c.shape.leg_length == 0.0f);
    KLY_EXPECT(c.shape.age == KLY_CHAR_ADULT_AGE);
    KLY_EXPECT(c.skin.undertone == KLY_CHAR_UNDERTONE_NEUTRAL);
    KLY_EXPECT(c.hair.dye.x == 1 && c.hair.dye.y == 0 && c.hair.dye.z >= 0 && c.hair.dye.z <= 1);
    KLY_EXPECT_EQ_INT(c.garments.len, 1);
    KLY_EXPECT_EQ_INT(kly_char_sanitize(&c, &g), 0);
    kly_char_fini(&c);
}

/* ---- skin tone ---- */

KLY_TEST(character_skin_tone_is_perceptually_even) {
    /* lightness falls monotonically across the measured range */
    KlyVec3 first = kly_char_skin_lab(0, KLY_CHAR_UNDERTONE_NEUTRAL, 0);
    KlyVec3 last = kly_char_skin_lab(1, KLY_CHAR_UNDERTONE_NEUTRAL, 0);
    KLY_EXPECT(first.x > 70 && first.x < 78);
    KLY_EXPECT(last.x > 20 && last.x < 28);
    float prev_l = 200, dmin = 1e9f, dmax = 0;
    KlyVec3 prev = first;
    for (int i = 1; i <= 40; ++i) {
        KlyVec3 lab = kly_char_skin_lab((float)i / 40.0f, KLY_CHAR_UNDERTONE_NEUTRAL, 0);
        KLY_EXPECT(lab.x < prev_l);
        prev_l = lab.x;
        float d = kly_v3_dist(lab, prev);
        dmin = fminf(dmin, d), dmax = fmaxf(dmax, d);
        prev = lab;
        /* skin hues: a* and b* positive (red-yellow quadrant) */
        KLY_EXPECT(lab.y > 3 && lab.z > 5);
    }
    /* equal steps are close to equal perceived differences */
    KLY_EXPECT(dmax / dmin < 1.6f);
    /* undertones move hue the expected way */
    KlyVec3 n = kly_char_skin_lab(0.5f, KLY_CHAR_UNDERTONE_NEUTRAL, 1), cool = kly_char_skin_lab(0.5f, KLY_CHAR_UNDERTONE_COOL, 1);
    KlyVec3 warm = kly_char_skin_lab(0.5f, KLY_CHAR_UNDERTONE_WARM, 1), olive = kly_char_skin_lab(0.5f, KLY_CHAR_UNDERTONE_OLIVE, 1);
    float hn = atan2f(n.z, n.y), hc = atan2f(cool.z, cool.y), hw = atan2f(warm.z, warm.y), ho = atan2f(olive.z, olive.y);
    KLY_EXPECT(hc < hn && hw > hn && ho > hw - 0.05f);
    KLY_EXPECT(olive.y < n.y);
    /* round trip through sRGB */
    KlyVec3 s = kly_char_skin_srgb(0.3f, KLY_CHAR_UNDERTONE_WARM, 0.5f), lab = kly_char_srgb_to_lab(s), back = kly_char_lab_to_srgb(lab);
    KLY_EXPECT(kly_v3_near(s, back, 1e-3f));
    KlyCharHair h;
    memset(&h, 0, sizeof h);
    h.melanin = 1;
    KlyVec3 dark = kly_char_hair_srgb(&h);
    h.melanin = 0.15f;
    KlyVec3 light = kly_char_hair_srgb(&h);
    KLY_EXPECT(dark.x < 0.35f && light.x > 0.7f);
    h.gray = 1;
    KlyVec3 white = kly_char_hair_srgb(&h);
    KLY_EXPECT(white.x > 0.8f && fabsf(white.x - white.z) < 0.05f);
}

/* ---- base generation ---- */

KLY_TEST(character_base_topology_and_skeleton) {
    const CharBase *b = (const CharBase *)shared_base();
    KLY_REQUIRE(b != NULL);
    KlyCharBaseInfo info;
    kly_char_base_info((const KlyCharBase *)b, &info);
    fprintf(stderr, "    note: template %u vertices, %u quads (%u triangles), %u targets + %u anatomy\n", info.vertex_count,
            info.face_count, info.triangle_count, info.target_count, info.anatomy_target_count);
    KLY_EXPECT(info.triangle_count >= 10000 && info.triangle_count <= 25000);
    dump_obj("template", b->v0, b->nv, b->quads, b->nf);
    /* closed, consistently oriented 2-manifold */
    PolyMesh pm;
    poly_init(&pm);
    for (uint32_t v = 0; v < b->nv; ++v) poly_vertex(&pm, b->v0[v], false);
    for (uint32_t f = 0; f < b->nf; ++f) poly_face(&pm, &b->quads[4 * f], 4, b->ftag[f]);
    uint32_t bad = 0;
    KLY_EXPECT(poly_is_closed_manifold(&pm, &bad));
    if (bad) fprintf(stderr, "    %u bad edges\n", bad);
    poly_free(&pm);
    /* outward orientation: signed volume positive, roughly a body's */
    double vol = 0;
    for (uint32_t f = 0; f < b->nf; ++f) {
        const uint32_t *q = &b->quads[4 * f];
        for (int t = 0; t < 2; ++t) {
            KlyVec3 a = b->v0[q[0]], c1 = b->v0[q[t + 1]], c2 = b->v0[q[t + 2]];
            vol += kly_v3_dot(a, kly_v3_cross(c1, c2)) / 6.0;
        }
    }
    fprintf(stderr, "    note: template volume %.4f m^3\n", vol);
    KLY_EXPECT(vol > 0.03 && vol < 0.12);
    /* bounds: feet on the floor, stature as authored */
    KlyAabb bb = kly_aabb_empty();
    for (uint32_t v = 0; v < b->nv; ++v) kly_aabb_expand(&bb, b->v0[v]);
    KLY_EXPECT(bb.min.y > -0.01f && bb.min.y < 0.02f);
    KLY_EXPECT(bb.max.y > 1.66f && bb.max.y < 1.76f);
    KLY_EXPECT(fabsf(bb.min.x + bb.max.x) < 1e-4f);
    /* exact mirror symmetry */
    uint32_t pairs = 0;
    for (uint32_t v = 0; v < b->nv; ++v) {
        uint32_t m = b->mirror[v];
        KLY_EXPECT(b->mirror[m] == v);
        KLY_EXPECT(b->v0[m].x == -b->v0[v].x && b->v0[m].y == b->v0[v].y && b->v0[m].z == b->v0[v].z);
        pairs += m != v;
    }
    KLY_EXPECT(pairs > b->nv * 9 / 10);
    /* skeleton: parents first, joints inside the body's bounds */
    for (int j = 1; j < J_COUNT; ++j) {
        KLY_EXPECT(char_joint_parent[j] >= 0 && char_joint_parent[j] < j);
        KLY_EXPECT(b->j0[j].y >= 0 && b->j0[j].y <= bb.max.y);
    }
    KLY_EXPECT(b->j0[J_ARM_L].x > 0 && b->j0[J_ARM_R].x < 0 && b->j0[J_HEAD].y > b->j0[J_NECK].y);
    /* every limb cut loop is a closed loop of the mesh */
    for (int l = 0; l < CUT_COUNT; ++l) KLY_EXPECT(b->loops[l].len >= 16);
}

KLY_TEST(character_skin_weights_are_sane) {
    const CharBase *b = (const CharBase *)shared_base();
    KLY_REQUIRE(b != NULL);
    uint32_t far = 0;
    for (uint32_t v = 0; v < b->nv; ++v) {
        float s = 0;
        for (int k = 0; k < 4; ++k) {
            KLY_EXPECT(b->sw[v][k] >= 0 && b->sj[v][k] < J_COUNT);
            s += b->sw[v][k];
        }
        KLY_EXPECT(fabsf(s - 1) < 1e-4f);
        /* the strongest influence is a bone close to the vertex */
        int j = b->sj[v][0];
        KlyVec3 a = b->j0[j], c = b->jt0[j], ab = kly_v3_sub(c, a);
        float t = cm_saturate(kly_v3_dot(kly_v3_sub(b->v0[v], a), ab) / fmaxf(kly_v3_len2(ab), 1e-9f));
        float d = kly_v3_dist(b->v0[v], kly_v3_add(a, kly_v3_scale(ab, t)));
        if (d > 0.22f) far++;
        /* mirrored vertex, mirrored bones */
        uint32_t m = b->mirror[v];
        if (m != v)
            for (int k = 0; k < 4; ++k)
                if (b->sw[v][k] > 0) KLY_EXPECT(b->sj[m][k] == char_joint_mirror(b->sj[v][k]) && b->sw[m][k] == b->sw[v][k]);
    }
    KLY_EXPECT(far == 0);
    /* left hand vertices never weight to the right side or the legs */
    for (uint32_t f = 0; f < b->nf; ++f) {
        if (b->ftag[f].part < G_HAND_L || b->ftag[f].part > G_PINKY_L) continue;
        for (int k = 0; k < 4; ++k) {
            uint32_t v = b->quads[4 * f + k];
            for (int i = 0; i < 4; ++i)
                if (b->sw[v][i] > 0) KLY_EXPECT(b->sj[v][i] >= J_SHOULDER_L && b->sj[v][i] < J_SHOULDER_R);
        }
    }
}

KLY_TEST(character_uvs_are_clean) {
    const CharBase *b = (const CharBase *)shared_base();
    KLY_REQUIRE(b != NULL);
    uint32_t flipped[CH_COUNT] = { 0 }, total[CH_COUNT] = { 0 };
    for (uint32_t r = 0; r < b->nr; ++r) {
        KlyVec2 uv = b->r_uv[r];
        KLY_EXPECT(uv.x >= 0 && uv.x <= 1 && uv.y >= 0 && uv.y <= 1);
    }
    for (uint32_t f = 0; f < b->nf; ++f) {
        int ch = b->f_chart[f];
        const uint32_t *c = &b->corner_r[4 * f];
        /* inside the chart's rectangle */
        for (int k = 0; k < 4; ++k) {
            KlyVec2 uv = b->r_uv[c[k]];
            const ChartRect *rc = &char_chart_rects[ch];
            KLY_EXPECT(uv.x >= rc->u0 - 1e-4f && uv.x <= rc->u1 + 1e-4f && uv.y >= rc->v0 - 1e-4f && uv.y <= rc->v1 + 1e-4f);
        }
        KlyVec2 a = b->r_uv[c[0]], p1 = b->r_uv[c[1]], p2 = b->r_uv[c[2]];
        float area = (p1.x - a.x) * (p2.y - a.y) - (p2.x - a.x) * (p1.y - a.y);
        total[ch]++;
        if (area < 0) flipped[ch]++;
    }
    for (int ch = 0; ch < CH_COUNT; ++ch) {
        if (!total[ch] || ch == CH_INNER) continue;
        /* one consistent orientation per chart (the minority may fold at caps) */
        uint32_t minority = KLY_MIN(flipped[ch], total[ch] - flipped[ch]);
        if (minority * 100 > total[ch] * 6)
            fprintf(stderr, "    chart %d: %u of %u faces flipped\n", ch, flipped[ch], total[ch]);
        KLY_EXPECT(minority * 100 <= total[ch] * 6);
    }
}

/* The template sits on the body field it was fitted to (against the
 * primitive groups each vertex is fitted to), apart from the analytic
 * socket and mouth-interior vertices. */
KLY_TEST(character_template_lies_on_the_field) {
    const CharBase *b = (const CharBase *)shared_base();
    KLY_REQUIRE(b != NULL);
    uint32_t *mk = vertex_masks(b);
    uint32_t off = 0, fitted = 0;
    float worst = 0;
    for (uint32_t v = 0; v < b->nv; ++v) {
        if (b->vfixed[v]) continue;
        fitted++;
        float d = fabsf(body_sdf(&b->body0, b->v0[v], mk[v]));
        worst = fmaxf(worst, d);
        if (d > 0.001f) off++;
    }
    kly_free(mk);
    fprintf(stderr, "    note: %u of %u fitted vertices more than 1 mm off the field (worst %.1f mm)\n", off, fitted,
            worst * 1000.0f);
    KLY_EXPECT(off * 100 < fitted * 2);
}
