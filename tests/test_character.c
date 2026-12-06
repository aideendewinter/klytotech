/* Character creator core: parameters and gating, base generation
 * (determinism, topology, skeleton, weights, UVs), targets, bakes,
 * clothing fit, .kchar files and performance.
 *
 * KLY_CHAR_DUMP=<dir> writes OBJ files of the template and some bakes. */
#include "kly_test.h"
#include "character/character_internal.h"
#include "character_gallery.h"
#include "kly/anim_chain.h"
#include "kly/character.h"
#include "kly/char_anim.h"
#include "kly/anim_mesh.h"
#include "kly/mem.h"
#include "kly/rng.h"
#include "kly/ecs.h"
#include "kly/job.h"
#include "kly/serial.h"
#include "kly/thread.h"
#include "fuzz_mutate.h"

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

/* A bake as OBJ with vertex colours (textures sampled at level 0, sRGB);
 * morph weights optional. */
static void dump_bake(const char *name, const KlyCharBake *r, const float *weights) {
    const char *dir = getenv("KLY_CHAR_DUMP");
    if (!dir || !r) return;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.obj", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    KlyVec3 *pos = kly_alloc(sizeof(KlyVec3) * r->vertex_count);
    kly_char_bake_apply_morphs(r, weights, pos);
    KlyVec3 *col = kly_calloc(r->vertex_count, sizeof(KlyVec3));
    for (uint32_t s = 0; s < r->submesh_count; ++s) {
        const KlyCharMaterial *m = &r->materials[r->submeshes[s].material];
        for (uint32_t i = r->submeshes[s].first_index; i < r->submeshes[s].first_index + r->submeshes[s].index_count; ++i) {
            uint32_t v = r->indices[i];
            KlyVec3 c = kly_v3(powf(m->desc.base_color.x, 1 / 2.2f), powf(m->desc.base_color.y, 1 / 2.2f), powf(m->desc.base_color.z, 1 / 2.2f));
            if (m->texture >= 0 && (uint32_t)m->texture < r->texture_count) {
                const KlyCharTexture *t = &r->textures[m->texture];
                uint32_t x = (uint32_t)fminf(r->uvs[v].x * (float)t->width, (float)t->width - 1);
                uint32_t y = (uint32_t)fminf(r->uvs[v].y * (float)t->height, (float)t->height - 1);
                const uint8_t *px = &t->pixels[((size_t)y * t->width + x) * 4];
                c = kly_v3(px[0] / 255.0f, px[1] / 255.0f, px[2] / 255.0f);
            }
            col[v] = c;
        }
    }
    for (uint32_t v = 0; v < r->vertex_count; ++v)
        fprintf(f, "v %.5f %.5f %.5f %.3f %.3f %.3f\n", pos[v].x, pos[v].y, pos[v].z, col[v].x, col[v].y, col[v].z);
    for (uint32_t s = 0; s < r->submesh_count; ++s) {
        const KlySubmesh *sm = &r->submeshes[s];
        fprintf(f, "usemtl %s\n", r->materials[sm->material].name);
        for (uint32_t i = sm->first_index; i + 2 < sm->first_index + sm->index_count; i += 3)
            fprintf(f, "f %u %u %u\n", r->indices[i] + 1, r->indices[i + 1] + 1, r->indices[i + 2] + 1);
    }
    fclose(f);
    kly_free(pos);
    kly_free(col);
    /* the textures' top levels as PPM (RGB) */
    for (uint32_t t = 0; t < r->texture_count; ++t) {
        const KlyCharTexture *tx = &r->textures[t];
        snprintf(path, sizeof path, "%s/%s.%s.ppm", dir, name, tx->name);
        FILE *g = fopen(path, "wb");
        if (!g) continue;
        fprintf(g, "P6\n%u %u\n255\n", tx->width, tx->height);
        for (size_t i = 0; i < (size_t)tx->width * tx->height; ++i) fwrite(&tx->pixels[4 * i], 1, 3, g);
        fclose(g);
    }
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

/* The toes are modelled: across the front of each foot the template's
 * outline (its farthest reach forward, in 2 mm bands across) has five
 * peaks, one per toe, with clefts between them; and each nostril is an
 * opening, the analytic pocket's faces under the nose. */
KLY_TEST(character_base_models_toes_and_nostrils) {
    const CharBase *b = (const CharBase *)shared_base();
    KLY_REQUIRE(b != NULL);
    for (int side = 0; side < 2; ++side) {
        int part = side ? G_FOOT_R : G_FOOT_L;
        KlyVec3 toe = b->body0.joint[side ? J_TOE_R : J_TOE_L];
        enum { NB = 60 };
        float reach[NB];
        for (int i = 0; i < NB; ++i) reach[i] = -1e9f;
        for (uint32_t f = 0; f < b->nf; ++f) {
            if (b->ftag[f].part != part) continue;
            for (int k = 0; k < 4; ++k) {
                KlyVec3 p = b->v0[b->quads[4 * f + k]];
                if (p.y > toe.y + 0.03f) continue;
                int bin = (int)floorf((p.x - toe.x) / 0.002f) + NB / 2;
                if (bin >= 0 && bin < NB) reach[bin] = fmaxf(reach[bin], p.z);
            }
        }
        /* peaks: a band ahead of every band within 5 mm either side, and
         * 3 mm ahead of the lowest band between it and the next peak */
        int peaks = 0, last = -1;
        for (int i = 0; i < NB; ++i) {
            if (reach[i] < -1e8f) continue;
            bool top = true;
            for (int d = -2; d <= 2 && top; ++d)
                if (d && i + d >= 0 && i + d < NB && reach[i + d] > reach[i]) top = false;
            if (!top) continue;
            if (last >= 0) {
                float cleft = 1e9f;
                for (int j = last; j <= i; ++j)
                    if (reach[j] > -1e8f) cleft = fminf(cleft, reach[j]);
                if (fminf(reach[i], reach[last]) - cleft < 0.003f) continue;
            }
            peaks++, last = i;
        }
        fprintf(stderr, "    note: %s foot: %d toes across its front; its reach across (mm behind the farthest):", side ? "right" : "left", peaks);
        float far = -1e9f;
        for (int i = 0; i < NB; ++i) far = fmaxf(far, reach[i]);
        for (int i = 0; i < NB; ++i)
            if (reach[i] > -1e8f) fprintf(stderr, " %.1f", (double)(far - reach[i]) * 1e3);
        fprintf(stderr, "\n");
        KLY_EXPECT_EQ_INT(peaks, 5);
    }
    uint32_t nostril = 0;
    for (uint32_t f = 0; f < b->nf; ++f) nostril += (b->ftag[f].flags & FL_NOSTRIL) != 0;
    fprintf(stderr, "    note: nostrils: %u faces of pocket\n", nostril);
    KLY_EXPECT(nostril >= 2u * 5u);
}

/* The ears are modelled: across each ear at the concha's height the
 * template's outline (its farthest reach outwards, in 1.5 mm bands from
 * front to back) rises over the tragus, drops into the concha's bowl and
 * rises again over the antihelix and the helix's rim (at least two ridges
 * with a bowl 1.5 mm deep or more between them; one ellipsoid's shell
 * has a single rounded crest), and the lobe hangs below, standing out
 * from the jaw. */
KLY_TEST(character_base_models_ears) {
    const CharBase *b = (const CharBase *)shared_base();
    KLY_REQUIRE(b != NULL);
    for (int side = 0; side < 2; ++side) {
        float sx = side ? -1.0f : 1.0f;
        KlyVec3 ear = b->body0.land[side ? L_EAR_R : L_EAR_L];
        float y0 = ear.y - 0.006f;
        /* (the relief measured along the ear's own normal, across it front
         * to back: the ear is turned, so its reach sideways slopes across
         * it by more than its ridges stand; the flap's frame) */
        KlyVec3 en = kly_v3(sx, 0, 0), eu = kly_v3(0, 0, 1);
        for (uint32_t i = 0; i < b->body0.prim_count; ++i)
            if (b->body0.prims[i].group == (side ? G_EAR_R : G_EAR_L)) {
                en = b->body0.prims[i].ax, eu = b->body0.prims[i].az;
                break;
            }
        if (kly_v3_dot(en, kly_v3(sx, 0, 0)) < 0) en = kly_v3_scale(en, -1.0f);
        if (eu.z < 0) eu = kly_v3_scale(eu, -1.0f);
        enum { NB = 40 };
        float reach[NB];
        for (int i = 0; i < NB; ++i) reach[i] = -1e9f;
        bool lobe = false;
        for (uint32_t v = 0; v < b->nv; ++v) {
            KlyVec3 p = b->v0[v];
            float x = sx * p.x;
            if (x < sx * ear.x - 0.025f || fabsf(p.z - ear.z) > 0.03f) continue;
            if (fabsf(p.y - y0) < 0.0012f) {
                /* front first */
                KlyVec3 r = kly_v3_sub(p, ear);
                int bin = (int)floorf((0.03f - kly_v3_dot(r, eu)) / 0.0015f);
                if (bin >= 0 && bin < NB) reach[bin] = fmaxf(reach[bin], kly_v3_dot(r, en));
            }
            if (p.y < ear.y - 0.020f && p.y > ear.y - 0.034f && fabsf(p.z - ear.z) < 0.012f && x > sx * ear.x - 0.006f) lobe = true;
        }
        int peaks = 0, last = -1;
        float deepest = 0;
        for (int i = 0; i < NB; ++i) {
            if (reach[i] < -1e8f) continue;
            bool top = true;
            for (int d = -2; d <= 2 && top; ++d)
                if (d && i + d >= 0 && i + d < NB && reach[i + d] > reach[i]) top = false;
            if (!top) continue;
            if (last >= 0) {
                float dip = 1e9f;
                for (int j = last; j <= i; ++j)
                    if (reach[j] > -1e8f) dip = fminf(dip, reach[j]);
                float depth = fminf(reach[i], reach[last]) - dip;
                /* (no bowl between them: one ridge, at the higher of the
                 * two; else a low band at the outline's edge, a "peak"
                 * only for the empty bands beside it, would hide every
                 * ridge after it) */
                if (depth < 0.001f) {
                    if (reach[i] > reach[last]) last = i;
                    continue;
                }
                deepest = fmaxf(deepest, depth);
            }
            peaks++, last = i;
        }
        fprintf(stderr, "    note: %s ear: %d ridges across it at the concha, its deepest bowl %.1f mm, lobe %s; its relief front to back (mm):", side ? "right" : "left",
                peaks, (double)deepest * 1e3, lobe ? "yes" : "no");
        for (int i = 0; i < NB; ++i)
            if (reach[i] > -1e8f) fprintf(stderr, " %.1f", (double)reach[i] * 1e3);
        fprintf(stderr, "\n");
        KLY_EXPECT(peaks >= 2);
        KLY_EXPECT(deepest >= 0.0015f);
        KLY_EXPECT(lobe);
    }
}

/* The face's creases are two loops, not one: the lip line (the border
 * between the vermilion and the skin) and the lid's crease (the border
 * between the lid and the orbit's skin) each have a second loop close
 * outside them (the skin's edges from the border are short: under 0.8 mm
 * and 1.7 mm on average), and each nose
 * wing's crease against the cheek has a column of the head's cage of its
 * own (vertices of the cage between the wing and the cheek, where there
 * were none). */
static float border_skin_edge(const CharBase *b, uint16_t inside, uint16_t exclude) {
    uint8_t *in = kly_calloc(b->nv, 1), *out = kly_calloc(b->nv, 1);
    for (uint32_t f = 0; f < b->nf; ++f) {
        uint16_t fl = b->ftag[f].flags;
        if (b->ftag[f].part != G_HEAD || (fl & exclude)) continue;
        for (int k = 0; k < 4; ++k) {
            uint32_t v = b->quads[4 * f + k];
            if (fl & inside) in[v] = 1;
            else out[v] |= 1;
        }
    }
    double sum = 0;
    uint32_t n = 0;
    for (uint32_t f = 0; f < b->nf; ++f) {
        uint16_t fl = b->ftag[f].flags;
        if (b->ftag[f].part != G_HEAD || (fl & (inside | exclude))) continue;
        for (int k = 0; k < 4; ++k) {
            uint32_t v = b->quads[4 * f + k], u = b->quads[4 * f + (k + 1) % 4];
            /* an edge from a border vertex out into the skin */
            bool vb = in[v] && out[v], ub = in[u] && out[u];
            if (vb == ub || (vb ? in[u] : in[v])) continue;
            sum += kly_v3_dist(b->v0[v], b->v0[u]), n++;
        }
    }
    kly_free(in);
    kly_free(out);
    return n ? (float)(sum / n) : 1.0f;
}

KLY_TEST(character_base_face_creases_have_two_loops) {
    const CharBase *b = (const CharBase *)shared_base();
    KLY_REQUIRE(b != NULL);
    float lip = border_skin_edge(b, FL_VERMILION, FL_MOUTH_IN | FL_EYE_SOCKET);
    float lid = border_skin_edge(b, FL_LID_UPPER | FL_LID_LOWER, FL_EYE_SOCKET | FL_MOUTH_IN);
    CageOut cage;
    cage_build(&b->body0, &cage);
    KlyVec3 tip = b->body0.land[L_NOSE_TIP];
    int wing[2] = { 0, 0 };
    for (uint32_t v = 0; v < cage.mesh.pos.len; ++v) {
        KlyVec3 p = cage.mesh.pos.data[v];
        float ax = fabsf(p.x);
        if (ax > 0.017f && ax < 0.030f && p.y > tip.y - 0.012f && p.y < tip.y + 0.006f && p.z > tip.z - 0.04f) wing[p.x < 0]++;
    }
    cage_free(&cage);
    fprintf(stderr, "    note: skin edges from the lip line %.2f mm, from the lid crease %.2f mm; cage vertices by the nose wings %d, %d\n",
            (double)lip * 1e3, (double)lid * 1e3, wing[0], wing[1]);
    KLY_EXPECT(lip < 0.0008f);
    /* (the lid's: measured 1.55 mm with the second loop a quarter of the
     * way out and 1.75 mm an eighth of the way: the edges out of the crease
     * are set by the fit over the brow's curve, not by the loop's place) */
    KLY_EXPECT(lid < 0.0017f);
    KLY_EXPECT(wing[0] >= 2 && wing[1] >= 2);
}

KLY_TEST(character_base_topology_and_skeleton) {
    const CharBase *b = (const CharBase *)shared_base();
    KLY_REQUIRE(b != NULL);
    KlyCharBaseInfo info;
    kly_char_base_info((const KlyCharBase *)b, &info);
    fprintf(stderr, "    note: template %u vertices, %u quads (%u triangles), %u targets + %u anatomy\n", info.vertex_count,
            info.face_count, info.triangle_count, info.target_count, info.anatomy_target_count);
    /* (the budget: 40,000, raised from 28,000 for the modelled toes and
     * nostrils, then from 36,000 for the modelled ears and the face's
     * second loops) */
    KLY_EXPECT(info.triangle_count >= 10000 && info.triangle_count <= 40000);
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
    /* left hand vertices never weight to the right side or the legs (the
     * forearm's twist bones may reach the wrist: the forearm's weight there
     * is split between them by the place along it, the elbow's share small
     * but not zero on the wrist's ring) */
    uint32_t stray = 0;
    float elbow_w = 0;
    for (uint32_t f = 0; f < b->nf; ++f) {
        if (b->ftag[f].part < G_HAND_L || b->ftag[f].part > G_PINKY_L) continue;
        for (int k = 0; k < 4; ++k) {
            uint32_t v = b->quads[4 * f + k];
            for (int i = 0; i < 4; ++i) {
                if (!(b->sw[v][i] > 0)) continue;
                int j = b->sj[v][i];
                if (j == J_ELBOW_TWIST_L) elbow_w = fmaxf(elbow_w, b->sw[v][i]);
                bool ok = (j >= J_SHOULDER_L && j < J_SHOULDER_R) || j == J_FOREARM_TWIST_L || j == J_ELBOW_TWIST_L;
                if (!ok && stray++ < 4) fprintf(stderr, "    left hand vertex %u weights %.3f to %s\n", v, (double)b->sw[v][i], char_joint_names[j]);
            }
        }
    }
    fprintf(stderr, "    note: left hand: %u stray weights, the elbow's twist bone at most %.3f\n", stray, (double)elbow_w);
    KLY_EXPECT_EQ_INT(stray, 0);
    KLY_EXPECT(elbow_w < 0.25f);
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
    /* (the thumbs' roots are smoothed off the field's crease on purpose,
     * smooth_thumbs: most of the vertices off it) */
    KLY_EXPECT(off * 1000 < fitted * 25);
}

/* The base mesh's own field (char_field.c, what attachments read) against
 * the primitive field the template was fitted to: near the skin they
 * agree to a few millimetres (each vertex's groups, a few millimetres
 * inside and out along its normal), the scalp's rays from the head's
 * centre land together, and the closed mesh's sign holds away from it. */
KLY_TEST(character_mesh_field_matches_the_body_field) {
    const CharBase *b = (const CharBase *)shared_base();
    KLY_REQUIRE(b != NULL && b->field0 != NULL);
    uint32_t *mk = vertex_masks(b);
    KlyVec3 *n = kly_alloc(sizeof(KlyVec3) * b->nv);
    char_vertex_normals(b->nv, b->v0, b->nf, b->quads, n);
    static const float offs[] = { -0.002f, 0.0f, 0.002f, 0.005f };
    uint32_t total = 0, apart = 0;
    float worst = 0;
    double sum = 0;
    for (uint32_t v = 0; v < b->nv; v += 5) {
        if (b->vfixed[v]) continue;
        for (size_t k = 0; k < KLY_ARRAY_COUNT(offs); ++k) {
            KlyVec3 p = kly_v3_add(b->v0[v], kly_v3_scale(n[v], offs[k]));
            float e = fabsf(field_sdf(b->field0, p, mk[v]) - body_sdf(&b->body0, p, mk[v]));
            total++, sum += e, worst = fmaxf(worst, e);
            if (e > 0.003f) apart++;
        }
    }
    kly_free(n);
    kly_free(mk);
    fprintf(stderr, "    note: mesh field against the body field: mean %.2f mm, worst %.1f mm, %u of %u over 3 mm\n",
            sum / (double)total * 1000.0, worst * 1000.0f, apart, total);
    /* (mostly the toes, the thumbs and round the eyes, where the
     * primitives' smooth blends and the mesh part most) */
    KLY_EXPECT(sum / (double)total < 0.0006);
    KLY_EXPECT(apart * 100 < total * 3);
    /* inside and outside agree away from the skin (but round the eyes,
     * which the primitives fill, and where the shapes differ most) */
    KlyRng rng = kly_rng_seed(0x7369676eu, 1);
    uint32_t signs = 0, flipped = 0;
    for (int i = 0; i < 20000; ++i) {
        KlyVec3 p = kly_v3_add(b->v0[kly_rng_below(&rng, b->nv)],
                               kly_v3(0.06f * kly_rng_f32(&rng) - 0.03f, 0.06f * kly_rng_f32(&rng) - 0.03f, 0.06f * kly_rng_f32(&rng) - 0.03f));
        float db = body_sdf(&b->body0, p, 0xffffffffu), df = field_sdf(b->field0, p, 0xffffffffu);
        if (fabsf(db) < 0.006f || fabsf(df) < 0.003f) continue;
        signs++;
        flipped += (db < 0) != (df < 0);
    }
    fprintf(stderr, "    note: %u of %u points inside one field and outside the other\n", flipped, signs);
    KLY_EXPECT(flipped * 100 < signs);
    /* the scalp seen from the head's centre */
    KlyVec3 hc = b->rest0.land[L_HEAD_CENTER], o = kly_v3(hc.x, hc.y - 0.01f, hc.z - 0.01f);
    uint32_t rays = 0, missed = 0;
    float rworst = 0;
    for (uint32_t i = 0; i < 64; ++i) {
        float y = 1.0f - 1.2f * ((float)i + 0.5f) / 64.0f, r = sqrtf(fmaxf(0.0f, 1.0f - y * y)), a = 2.39996323f * (float)i;
        KlyVec3 d = kly_v3(r * cm_cos(a), y, r * cm_sin(a)), pf, pb;
        if (d.z > 0.3f) continue; /* (not the face) */
        bool hb = body_ray(&b->body0, o, d, GB(G_HEAD), 0.25f, &pb), hf = field_ray(b->field0, o, d, GB(G_HEAD), 0.25f, &pf);
        if (!hb) continue;
        rays++;
        if (!hf) {
            missed++;
            continue;
        }
        rworst = fmaxf(rworst, kly_v3_dist(pf, pb));
    }
    fprintf(stderr, "    note: scalp rays: %u, %u missed, worst %.1f mm apart\n", rays, missed, rworst * 1000.0f);
    KLY_EXPECT(rays > 20 && missed == 0);
    KLY_EXPECT(rworst < 0.006f);
    /* the closed mesh: the skeleton's trunk inside, the air round it outside */
    static const int inner[] = { J_HIPS, J_SPINE, J_SPINE1, J_SPINE2, J_NECK, J_ARM_L, J_FOREARM_L, J_UPLEG_R, J_LEG_R };
    for (size_t k = 0; k < KLY_ARRAY_COUNT(inner); ++k) KLY_EXPECT(field_sdf(b->field0, b->rest0.joint[inner[k]], 0xffffffffu) < 0);
    KLY_EXPECT(field_sdf(b->field0, kly_v3_add(b->rest0.joint[J_SPINE2], kly_v3(0, 0, 0.4f)), 0xffffffffu) > 0.2f);
    KLY_EXPECT(field_sdf(b->field0, kly_v3_add(b->rest0.land[L_HEAD_TOP], kly_v3(0, 0.05f, 0)), GB(G_HEAD)) > 0.03f);
    KLY_EXPECT(field_sdf(b->field0, hc, GB(G_HEAD)) < -0.03f);
}

/* Two builds of the field from one mesh are the same bytes, and queries
 * on them the same bits. */
KLY_TEST(character_mesh_field_is_deterministic) {
    const CharBase *b = (const CharBase *)shared_base();
    KLY_REQUIRE(b != NULL && b->field0 != NULL);
    uint8_t *group = kly_alloc(b->nf);
    char_field_groups(b->ftag, b->nf, group);
    CharField *a = char_field_build(b->v0, b->quads, b->nf, group), *c = char_field_build(b->v0, b->quads, b->nf, group);
    kly_free(group);
    KLY_EXPECT(char_field_triangles(a) > b->nf && char_field_triangles(a) <= 2 * b->nf);
    KLY_EXPECT(char_field_hash(a) == char_field_hash(c));
    KLY_EXPECT(char_field_hash(a) == char_field_hash(b->field0));
    KlyRng rng = kly_rng_seed(0x6669656cu, 1);
    uint32_t differ = 0;
    for (int i = 0; i < 2000; ++i) {
        KlyVec3 p = kly_v3(1.8f * kly_rng_f32(&rng) - 0.9f, 1.9f * kly_rng_f32(&rng), 0.6f * kly_rng_f32(&rng) - 0.3f);
        uint32_t mask = (i & 1) ? 0xffffffffu : GB(G_HEAD) | GB(G_NECK);
        KlyVec3 ga, gc;
        float da = field_sdf_grad(a, p, mask, &ga), dc = field_sdf_grad(c, p, mask, &gc);
        if (memcmp(&da, &dc, sizeof da) || memcmp(&ga, &gc, sizeof ga)) differ++;
    }
    KLY_EXPECT_EQ_INT(differ, 0);
    char_field_free(a);
    char_field_free(c);
}

/* ---- bakes ---- */

static int32_t find_texture(const KlyCharBake *r, const char *name) {
    for (uint32_t t = 0; t < r->texture_count; ++t)
        if (strcmp(r->textures[t].name, name) == 0) return (int32_t)t;
    return -1;
}

static KlyCharBakeOptions bake_opts(bool textures) {
    KlyCharBakeOptions o;
    memset(&o, 0, sizeof o);
    o.gates = kly_char_gates_default();
    o.texture_size = 256;
    o.no_textures = !textures;
    /* KLY_CHAR_DUMP_SIZE: bigger textures for looking at the dumps */
    const char *ds = getenv("KLY_CHAR_DUMP_SIZE");
    if (ds && getenv("KLY_CHAR_DUMP")) o.texture_size = (uint32_t)atoi(ds);
    return o;
}

static void check_bake(const KlyCharBake *o) {
    KLY_REQUIRE(o != NULL);
    KLY_EXPECT(o->vertex_count > 10000 && o->index_count % 3 == 0);
    for (uint32_t i = 0; i < o->index_count; ++i) KLY_EXPECT(o->indices[i] < o->vertex_count);
    uint32_t covered = 0;
    for (uint32_t s = 0; s < o->submesh_count; ++s) {
        KLY_EXPECT(o->submeshes[s].first_index == covered && o->submeshes[s].material < o->material_count);
        covered += o->submeshes[s].index_count;
    }
    KLY_EXPECT(covered == o->index_count);
    uint32_t bad_n = 0, bad_w = 0;
    for (uint32_t v = 0; v < o->vertex_count; ++v) {
        if (fabsf(kly_v3_len(o->normals[v]) - 1.0f) > 1e-3f) bad_n++;
        float s = 0;
        for (int k = 0; k < 4; ++k) {
            s += o->weights[v][k];
            if (o->joints[v][k] >= o->joint_count) bad_w++;
        }
        if (fabsf(s - 1.0f) > 1e-3f) bad_w++;
    }
    KLY_EXPECT(bad_n == 0 && bad_w == 0);
    for (uint32_t m = 0; m < o->morph_count; ++m) {
        const KlyCharMorph *mo = &o->morphs[m];
        for (uint32_t k = 0; k < mo->count; ++k) {
            KLY_EXPECT(mo->indices[k] < o->vertex_count);
            if (k) KLY_EXPECT(mo->indices[k] > mo->indices[k - 1]);
        }
    }
    for (uint32_t j = 0; j < o->joint_count; ++j) {
        const KlyCharJoint *jt = &o->joints_desc[j];
        KlyVec3 back = kly_mat4_mul_point(jt->inverse_bind, jt->position);
        KLY_EXPECT(kly_v3_near(back, kly_v3(0, 0, 0), 1e-5f));
        KLY_EXPECT(jt->parent < (int32_t)j);
    }
}

KLY_TEST(character_bake_default) {
    KlyCharBaker *bk = kly_char_baker_create(shared_base());
    KlyCharacter c;
    kly_char_init(&c);
    KlyCharBakeOptions o = bake_opts(true);
    uint32_t dirty = kly_char_baker_update(bk, &c, &o);
    KLY_EXPECT(dirty == (KLY_CHAR_DIRTY_POSITIONS | KLY_CHAR_DIRTY_TOPOLOGY | KLY_CHAR_DIRTY_SKELETON | KLY_CHAR_DIRTY_MORPHS |
                         KLY_CHAR_DIRTY_MATERIALS | KLY_CHAR_DIRTY_TEXTURES));
    const KlyCharBake *r = kly_char_baker_result(bk);
    check_bake(r);
    KLY_EXPECT(!r->anatomy && !r->chest_form);
    KLY_EXPECT(r->bounds.max.y > 1.70f && r->bounds.max.y < 1.80f); /* hair adds a little */
    KLY_EXPECT(r->bounds.min.y > -0.01f && r->bounds.min.y < 0.02f);
    /* every expression is there, at weight 0 */
    for (uint32_t e = 0; e < KLY_CHAR_EXPRESSION_COUNT; ++e) {
        int32_t m = kly_char_bake_find_morph(r, kly_char_expression_name(e));
        KLY_EXPECT(m >= 0);
        if (m >= 0) KLY_EXPECT(r->morphs[m].weight == 0 && r->morphs[m].count > 0);
    }
    KLY_EXPECT(kly_char_bake_find_material(r, "skin") >= 0 && kly_char_bake_find_material(r, "eyes") >= 0);
    KLY_EXPECT(kly_char_bake_find_material(r, "hair") >= 0 && kly_char_bake_find_material(r, "teeth") >= 0);
    /* skin and eyes with normal and ORM maps (linear data), the hair cap's
     * strands (no garments: no clothes; the sculpted hair has no texture) */
    static const char *const tex_names[] = { "skin", "skin.normal", "skin.orm", "eyes", "eyes.normal", "eyes.orm", "hair.strands" };
    KLY_EXPECT_EQ_INT(r->texture_count, (int)KLY_ARRAY_COUNT(tex_names));
    for (uint32_t t = 0; t < KLY_ARRAY_COUNT(tex_names); ++t) {
        int32_t i = find_texture(r, tex_names[t]);
        KLY_EXPECT(i >= 0);
        if (i >= 0)
            KLY_EXPECT(r->textures[i].linear == (strchr(tex_names[t], '.') && strcmp(tex_names[t], "hair.strands") != 0));
    }
    KLY_EXPECT(find_texture(r, "clothes") < 0);
    KLY_EXPECT(r->textures[0].width == 256 && r->textures[0].mip_count == 9);
    int32_t skin = kly_char_bake_find_material(r, "skin");
    KLY_REQUIRE(skin >= 0);
    const KlyCharMaterial *sm = &r->materials[skin];
    KLY_EXPECT(sm->texture == find_texture(r, "skin") && sm->normal_texture == find_texture(r, "skin.normal") &&
               sm->orm_texture == find_texture(r, "skin.orm"));
    /* the same input again changes nothing */
    KLY_EXPECT_EQ_INT(kly_char_baker_update(bk, &c, &o), 0);
    kly_char_baker_destroy(bk);
    kly_char_fini(&c);
}

static void random_character(KlyRng *rng, KlyCharacter *c, const KlyCharGates *g) {
    kly_char_init(c);
    int32_t gaze = kly_char_param_find("eye_gaze");
    for (uint32_t i = 0; i < kly_char_param_count(); ++i) {
        if ((int32_t)i == gaze) continue; /* below: the bodies keep the sequence they had before the gaze */
        float lo, hi;
        kly_char_param_range(i, g, &lo, &hi);
        kly_char_set(c, i, lo + (hi - lo) * kly_rng_f32(rng), g);
    }
    c->hair.style = (int32_t)kly_rng_below(rng, KLY_CHAR_HAIR_COUNT);
    c->hair.facial = (int32_t)kly_rng_below(rng, KLY_CHAR_FACIAL_COUNT);
    c->skin.undertone = (int32_t)kly_rng_below(rng, 4);
    c->seed = kly_rng_u64(rng);
    c->eyes.gaze = (float)(c->seed >> 40) / (float)(1u << 24);
}

/* Fresh bakes and bakes reached through a chain of edits give the same bytes. */
KLY_TEST(character_bake_is_deterministic_and_incremental) {
    const KlyCharBase *base = shared_base();
    KlyCharBaker *a = kly_char_baker_create(base), *b = kly_char_baker_create(base);
    KlyCharBakeOptions o = bake_opts(true);
    KlyRng rng = kly_rng_seed(1234, 5);
    KlyCharacter c;
    for (int step = 0; step < 4; ++step) {
        random_character(&rng, &c, &o.gates);
        if (step == 3) kly_char_add_garment(&c, KLY_CHAR_GARMENT_PANTS, kly_v3(0.2f, 0.3f, 0.5f));
        kly_char_baker_update(a, &c, &o);
        if (step < 3) kly_char_fini(&c);
    }
    /* the final description, baked fresh */
    kly_char_baker_update(b, &c, &o);
    KLY_EXPECT_EQ_U64(kly_char_bake_hash(kly_char_baker_result(a)), kly_char_bake_hash(kly_char_baker_result(b)));
    check_bake(kly_char_baker_result(a));
    /* a single slider re-bakes positions only */
    int32_t nose = kly_char_param_find("nose_width");
    kly_char_set(&c, (uint32_t)nose, c.shape.nose_width > 0 ? -0.5f : 0.5f, &o.gates);
    uint32_t dirty = kly_char_baker_update(a, &c, &o);
    KLY_EXPECT(dirty & KLY_CHAR_DIRTY_POSITIONS);
    KLY_EXPECT(!(dirty & (KLY_CHAR_DIRTY_TOPOLOGY | KLY_CHAR_DIRTY_TEXTURES | KLY_CHAR_DIRTY_MATERIALS)));
    kly_char_baker_update(b, &c, &o);
    KLY_EXPECT_EQ_U64(kly_char_bake_hash(kly_char_baker_result(a)), kly_char_bake_hash(kly_char_baker_result(b)));
    /* a skin colour change only touches the texture */
    c.skin.tone = c.skin.tone > 0.5f ? 0.2f : 0.8f;
    dirty = kly_char_baker_update(a, &c, &o);
    KLY_EXPECT(dirty == KLY_CHAR_DIRTY_TEXTURES);
    /* with live shape morphs: skeletal edits, full or interactive then
     * refined, against fresh full bakes; between them live shape edits
     * (weights only) */
    c.live_morphs = true;
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.6f, 0.2f, 0.2f));
    KlyCharBakeOptions oi = o;
    oi.interactive = true;
    static const char *const skeletal[] = { "hip_width", "shoulder_width", "leg_length", "hip_width" };
    static const char *const shapes[] = { "fat", "muscle", "fat_thighs", "nose_width" };
    kly_char_baker_update(a, &c, &o);
    for (int step = 0; step < 4; ++step) {
        kly_char_set(&c, (uint32_t)kly_char_param_find(shapes[step]), step % 2 ? 0.7f : -0.4f, &o.gates);
        KLY_EXPECT_EQ_INT(kly_char_baker_update(a, &c, &oi) & ~(uint32_t)KLY_CHAR_DIRTY_CREASES, KLY_CHAR_DIRTY_MORPH_WEIGHTS);
        kly_char_set(&c, (uint32_t)kly_char_param_find(skeletal[step]), step % 2 ? 0.5f : -0.3f, &o.gates);
        kly_char_baker_update(a, &c, step % 2 ? &oi : &o);
        KLY_EXPECT(kly_char_baker_pending(a) == (step % 2 == 1));
        if (step % 2) KLY_EXPECT(kly_char_baker_refine(a, true) == KLY_CHAR_DIRTY_MORPHS);
        KLY_EXPECT(!kly_char_baker_pending(a));
        KlyCharBaker *f = kly_char_baker_create(base);
        kly_char_baker_update(f, &c, &o);
        KLY_EXPECT_EQ_U64(kly_char_bake_hash(kly_char_baker_result(a)), kly_char_bake_hash(kly_char_baker_result(f)));
        kly_char_baker_destroy(f);
    }
    kly_char_fini(&c);
    kly_char_baker_destroy(a);
    kly_char_baker_destroy(b);
}

/* Refines an interactive bake to the end, in the background when the
 * baker has workers (polling as a frame loop would). */
static uint32_t refine_in_background(KlyCharBaker *bk) {
    uint32_t dirty = 0;
    while (kly_char_baker_pending(bk)) {
        dirty |= kly_char_baker_refine(bk, false);
        if (kly_char_baker_pending(bk)) kly_thread_yield();
    }
    return dirty;
}

/* The bake's parallel stages (push-out, morph targets, hashes) give the
 * bytes of the calling thread alone on any number of workers, fresh and
 * through a sequence of edits (live shapes, a limb difference, layered
 * garments, several hair styles); so do interactive bakes once refined
 * (in the background, also after a refinement dropped by the next edit). */
KLY_TEST_SLOW(character_bake_same_on_any_worker_count) {
    const KlyCharBase *base = shared_base();
    KlyJobSystem *one = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 1, .name = "char-bake-1" });
    KlyJobSystem *four = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 4, .name = "char-bake-4" });
    KlyJobSystem *systems[3] = { NULL, one, four };
    KlyCharBaker *edits[3], *inter[3];
    for (int w = 0; w < 3; ++w) {
        edits[w] = kly_char_baker_create(base);
        kly_char_baker_set_jobs(edits[w], systems[w]);
        inter[w] = kly_char_baker_create(base);
        kly_char_baker_set_jobs(inter[w], systems[w]);
    }
    KlyCharBakeOptions o = bake_opts(false), oi = o;
    oi.interactive = true;
    uint32_t refined = 0;
    KlyRng rng = kly_rng_seed(77, 3);
    uint32_t compared = 0;
    for (int step = 0; step < 6; ++step) {
        KlyCharacter c;
        random_character(&rng, &c, &o.gates);
        c.hair.style = step % KLY_CHAR_HAIR_COUNT;
        c.live_morphs = step % 2 == 1;
        if (step >= 2) kly_char_add_garment(&c, KLY_CHAR_GARMENT_PANTS, kly_v3(0.2f, 0.3f, 0.5f));
        if (step >= 3) kly_char_add_garment(&c, step % 2 ? KLY_CHAR_GARMENT_COAT : KLY_CHAR_GARMENT_SKIRT, kly_v3(0.4f, 0.3f, 0.2f));
        if (step == 4) c.limbs[KLY_CHAR_ARM_RIGHT].cut = 1;
        uint64_t h[3], fresh[3], hi[3];
        for (int w = 0; w < 3; ++w) {
            kly_char_baker_update(edits[w], &c, &o);
            h[w] = kly_char_bake_hash(kly_char_baker_result(edits[w]));
            KlyCharBaker *f = kly_char_baker_create(base);
            kly_char_baker_set_jobs(f, systems[w]);
            kly_char_baker_update(f, &c, &o);
            fresh[w] = kly_char_bake_hash(kly_char_baker_result(f));
            kly_char_baker_destroy(f);
            /* interactive: a slider's skeletal edit first, whose refinement
             * the next edit (the step's description) drops when it is still
             * running */
            KlyCharacter pre;
            kly_char_init(&pre);
            kly_char_copy(&pre, &c);
            pre.shape.leg_length = c.shape.leg_length > 0 ? -0.2f : 0.2f;
            kly_char_baker_update(inter[w], &pre, &oi);
            kly_char_baker_refine(inter[w], false);
            kly_char_fini(&pre);
            kly_char_baker_update(inter[w], &c, &oi);
            KLY_EXPECT(kly_char_baker_pending(inter[w]) == (bool)c.live_morphs);
            refined += kly_char_baker_pending(inter[w]);
            uint32_t dirty = refine_in_background(inter[w]);
            KLY_EXPECT(!c.live_morphs || dirty == KLY_CHAR_DIRTY_MORPHS);
            hi[w] = kly_char_bake_hash(kly_char_baker_result(inter[w]));
        }
        for (int w = 0; w < 3; ++w) {
            KLY_EXPECT_EQ_U64(h[w], fresh[0]);
            KLY_EXPECT_EQ_U64(fresh[w], fresh[0]);
            KLY_EXPECT_EQ_U64(hi[w], fresh[0]);
            compared += 3;
        }
        kly_char_fini(&c);
    }
    KLY_EXPECT_EQ_INT(compared, 54);
    KLY_EXPECT_EQ_INT(refined, 9); /* the live steps */
    for (int w = 0; w < 3; ++w) kly_char_baker_destroy(edits[w]), kly_char_baker_destroy(inter[w]);
    kly_jobs_destroy(one);
    kly_jobs_destroy(four);
}

/* A face's live shapes (nose, lips, jaw, ears...) keep their morphs and
 * rig deltas across edits that change nothing they read (a hip width
 * drag) and make them again for everything that does: the head or the
 * neck moving (shoulder width), the stature, the hair, facial hair,
 * glasses and hearing aids, live morphs turned off and on; their own
 * sliders (weights only) between. After every other edit the bake is a
 * fresh bake's bytes: full bakes (bald, no garments: no crease push-out,
 * so every live shape is taken or made in the update itself), and
 * interactive ones with long hair (the strand rig deltas kept) once
 * refined, and before that the same as a baker that baked the edit's
 * predecessor in full; on the calling thread and on four workers. */
KLY_TEST_SLOW(character_face_live_shapes_kept_across_edits) {
    const KlyCharBase *base = shared_base();
    KlyJobSystem *four = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 4, .name = "char-face-4" });
    KlyCharBakeOptions o = bake_opts(false), oi = o;
    oi.interactive = true;
    enum { SLIDER, WEIGHTS, ACCESSORIES, FACIAL, HAIR, LIVE_OFF };
    static const struct { int kind; const char *param; float v; } edits[] = {
        { SLIDER, "hip_width", 0.3f }, { SLIDER, "hip_width", -0.2f }, { WEIGHTS, "nose_width", 0.6f }, { SLIDER, "hip_width", 0.1f },
        { SLIDER, "shoulder_width", 0.4f }, { SLIDER, "hip_width", 0.4f }, { SLIDER, "leg_length", 0.3f }, { SLIDER, "hip_width", -0.1f },
        { WEIGHTS, "jaw_width", -0.5f }, { SLIDER, "hip_width", 0.05f }, { ACCESSORIES, NULL, 0 }, { SLIDER, "hip_width", 0.2f },
        { FACIAL, NULL, 0 }, { SLIDER, "hip_width", 0.0f }, { HAIR, NULL, 0 }, { SLIDER, "hip_width", 0.25f }, { LIVE_OFF, NULL, 0 },
        { SLIDER, "hip_width", 0.15f },
    };
    uint32_t compared = 0, weights = 0;
    for (int hair = 0; hair < 2; ++hair)
        for (int w = 0; w < 2; ++w) {
            KlyCharacter c, prev;
            kly_char_init(&c);
            kly_char_init(&prev);
            c.live_morphs = true;
            c.hair.style = hair ? KLY_CHAR_HAIR_LONG : KLY_CHAR_HAIR_BALD;
            c.hair.length = 1.0f;
            c.shape.nose_width = 0.3f, c.shape.lip_upper = 0.4f, c.shape.cheek_fullness = 0.3f, c.shape.fat = 0.2f;
            c.accessories.glasses = KLY_CHAR_GLASSES_ROUND;
            if (hair) kly_char_add_garment(&c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.3f, 0.3f, 0.4f));
            KlyCharBaker *bk = kly_char_baker_create(base);
            kly_char_baker_set_jobs(bk, w ? four : NULL);
            kly_char_baker_update(bk, &c, &o);
            for (size_t e = 0; e < KLY_ARRAY_COUNT(edits); ++e) {
                kly_char_copy(&prev, &c);
                int kind = edits[e].kind;
                if (kind == SLIDER || kind == WEIGHTS) kly_char_set(&c, (uint32_t)kly_char_param_find(edits[e].param), edits[e].v, &o.gates);
                else if (kind == ACCESSORIES) c.accessories.hearing_aids = KLY_CHAR_HEARING_BOTH, c.accessories.glasses = KLY_CHAR_GLASSES_RECT;
                else if (kind == FACIAL) c.hair.facial = KLY_CHAR_FACIAL_GOATEE;
                else if (kind == HAIR) c.hair.style = hair ? KLY_CHAR_HAIR_PONYTAIL : KLY_CHAR_HAIR_BUZZ;
                else {
                    /* off for a bake, then on again */
                    c.live_morphs = false;
                    kly_char_baker_update(bk, &c, &o);
                    kly_char_copy(&prev, &c);
                    c.live_morphs = true;
                }
                if (kind == WEIGHTS) {
                    /* the live shapes' weights only: nothing is made again */
                    KLY_EXPECT_EQ_INT(kly_char_baker_update(bk, &c, hair ? &oi : &o) & ~(uint32_t)KLY_CHAR_DIRTY_CREASES,
                                      KLY_CHAR_DIRTY_MORPH_WEIGHTS);
                    weights++;
                    continue;
                }
                KlyCharBaker *fresh = kly_char_baker_create(base);
                kly_char_baker_update(fresh, &c, &o);
                uint64_t want = kly_char_bake_hash(kly_char_baker_result(fresh));
                kly_char_baker_destroy(fresh);
                if (!hair) {
                    kly_char_baker_update(bk, &c, &o);
                    KLY_EXPECT(!kly_char_baker_pending(bk));
                } else {
                    kly_char_baker_update(bk, &c, &oi);
                    /* before the refinement: a baker that baked the predecessor in full */
                    KlyCharBaker *ref = kly_char_baker_create(base);
                    kly_char_baker_update(ref, &prev, &o);
                    kly_char_baker_update(ref, &c, &oi);
                    KLY_EXPECT_EQ_U64(kly_char_bake_hash(kly_char_baker_result(bk)), kly_char_bake_hash(kly_char_baker_result(ref)));
                    kly_char_baker_destroy(ref);
                    KLY_EXPECT(kly_char_baker_pending(bk));
                    kly_char_baker_refine(bk, true);
                }
                KLY_EXPECT_EQ_U64(kly_char_bake_hash(kly_char_baker_result(bk)), want);
                compared++;
            }
            kly_char_baker_destroy(bk);
            kly_char_fini(&c);
            kly_char_fini(&prev);
        }
    KLY_EXPECT_EQ_INT(compared + weights, 4 * KLY_ARRAY_COUNT(edits));
    KLY_EXPECT_EQ_INT(weights, 8);
    kly_jobs_destroy(four);
}

KLY_TEST(character_bake_stature_and_age) {
    KlyCharBaker *bk = kly_char_baker_create(shared_base());
    KlyCharBakeOptions o = bake_opts(false);
    o.gates.young_ages = true;
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_BALD;
    const float heights[] = { 1.45f, 1.72f, 2.05f };
    for (uint32_t i = 0; i < 3; ++i) {
        c.shape.height = heights[i];
        kly_char_baker_update(bk, &c, &o);
        KLY_EXPECT_NEAR(kly_char_baker_result(bk)->bounds.max.y, heights[i], 0.01);
    }
    /* leg length changes proportions, not stature */
    c.shape.height = 1.72f;
    c.shape.leg_length = 1.0f;
    kly_char_baker_update(bk, &c, &o);
    const KlyCharBake *r = kly_char_baker_result(bk);
    KLY_EXPECT_NEAR(r->bounds.max.y, 1.72, 0.01);
    float hips_long = r->joints_desc[J_HIPS].position.y;
    c.shape.leg_length = -1.0f;
    kly_char_baker_update(bk, &c, &o);
    KLY_EXPECT(r->joints_desc[J_HIPS].position.y < hips_long - 0.04f);
    /* younger proportions: shorter, relatively bigger head */
    c.shape.leg_length = 0;
    c.shape.age = 8.0f;
    kly_char_baker_update(bk, &c, &o);
    float top = r->bounds.max.y, head = top - r->joints_desc[J_NECK].position.y;
    KLY_EXPECT(top < 1.72f * 0.8f);
    KLY_EXPECT(head / top > 0.15f);
    kly_char_fini(&c);
    kly_char_baker_destroy(bk);
}

/* Anatomy reaches the bake only with every gate open on an adult body. */
KLY_TEST(character_bake_gating) {
    const KlyCharBase *base = shared_base();
    KLY_REQUIRE(kly_char_base_has_anatomy(base));
    KlyCharBaker *bk = kly_char_baker_create(base);
    const float ages[] = { 10.0f, 18.0f, 35.0f };
    for (int mask = 0; mask < 16; ++mask)
        for (uint32_t a = 0; a < 3; ++a) {
            KlyCharBakeOptions o = bake_opts(false);
            o.gates.project_nudity = mask & 1;
            o.gates.player_nudity = (mask >> 1) & 1;
            o.gates.young_ages = true;
            o.gates.cover = (mask >> 3) & 1 ? KLY_CHAR_COVER_UNDERWEAR : KLY_CHAR_COVER_SMOOTH;
            KlyCharacter c;
            kly_char_init(&c);
            c.nudity = (mask >> 2) & 1;
            /* anatomy written directly: the bake must gate it, not trust the data */
            c.anatomy.chest_size = 0.8f;
            c.anatomy.genitals = KLY_CHAR_GENITALS_PENIS;
            c.shape.age = ages[a];
            kly_char_baker_update(bk, &c, &o);
            const KlyCharBake *r = kly_char_baker_result(bk);
            bool adult = ages[a] >= KLY_CHAR_ADULT_AGE;
            bool nude = adult && o.gates.project_nudity && o.gates.player_nudity && c.nudity;
            KLY_EXPECT(r->anatomy == nude);
            KLY_EXPECT(r->chest_form == adult);
            bool briefs = kly_char_bake_find_material(r, "garment.briefs") >= 0;
            KLY_EXPECT(briefs == (!nude && o.gates.cover == KLY_CHAR_COVER_UNDERWEAR));
            if (!nude)
                for (uint32_t m = 0; m < r->morph_count; ++m)
                    KLY_EXPECT(strcmp(r->morphs[m].name, "chest_detail") != 0 && strcmp(r->morphs[m].name, "vulva_form") != 0);
            kly_char_fini(&c);
        }
    /* chest form can also be gated behind nudity */
    KlyCharBakeOptions o = bake_opts(false);
    o.gates.chest_form_needs_nudity = true;
    KlyCharacter c;
    kly_char_init(&c);
    c.anatomy.chest_size = 1.0f;
    kly_char_baker_update(bk, &c, &o);
    KLY_EXPECT(!kly_char_baker_result(bk)->chest_form);
    kly_char_fini(&c);
    kly_char_baker_destroy(bk);
}

/* Hands read as hands on every body: the thumb leaves the base of the palm
 * angled along the hand (its tip short of the index finger's middle
 * knuckle, not sticking out sideways past the index knuckle, near the
 * palm's plane), and each finger keeps a gap to the next along its
 * middle segment. Both hands, gallery bodies (a child among them). */
static float farthest_on_bone(const KlyCharBake *r, int32_t j, KlyVec3 *far_out, KlyVec3 from) {
    float best = -1;
    for (uint32_t v = 0; v < r->vertex_count; ++v) {
        if (r->joints[v][0] != j || r->weights[v][0] < 0.9f) continue;
        float d = kly_v3_dist(r->positions[v], from);
        if (d > best) best = d, *far_out = r->positions[v];
    }
    return best;
}

KLY_TEST(character_hands_thumb_and_finger_gaps) {
    KlyCharBaker *bk = kly_char_baker_create(shared_base());
    KlyCharBakeOptions o = bake_opts(false);
    o.gates.young_ages = true;
    for (int i = 0; i < GALLERY_COUNT; ++i) {
        KlyCharacter c;
        gallery_character(i, &c);
        kly_char_baker_update(bk, &c, &o);
        const KlyCharBake *r = kly_char_baker_result(bk);
        for (int side = 0; side < 2; ++side) {
            int o2 = side ? J_SIDE_OFFSET : 0;
            if (c.limbs[side ? KLY_CHAR_ARM_RIGHT : KLY_CHAR_ARM_LEFT].cut) continue; /* no hand */
            KlyVec3 wr = r->joints_desc[J_HAND_L + o2].position, k1 = r->joints_desc[J_INDEX1_L + o2].position;
            KlyVec3 k2 = r->joints_desc[J_INDEX2_L + o2].position, kp = r->joints_desc[J_PINKY1_L + o2].position;
            KlyVec3 hax = kly_v3_norm(kly_v3_sub(r->joints_desc[J_MIDDLE1_L + o2].position, wr));
            KlyVec3 across = kly_v3_sub(k1, kp);
            across = kly_v3_norm(kly_v3_sub(across, kly_v3_scale(hax, kly_v3_dot(across, hax))));
            KlyVec3 normal = kly_v3_cross(hax, across);
            KlyVec3 tip;
            KLY_REQUIRE(farthest_on_bone(r, J_THUMB3_L + o2, &tip, wr) > 0);
            KlyVec3 t = kly_v3_sub(tip, wr);
            float along = kly_v3_dot(t, hax), side_out = kly_v3_dot(t, across) - kly_v3_dot(kly_v3_sub(k1, wr), across);
            float off_plane = fabsf(kly_v3_dot(t, normal));
            float hand_len = kly_v3_dist(r->joints_desc[J_MIDDLE1_L + o2].position, wr);
            KLY_EXPECT(along > 0.4f * hand_len && along < kly_v3_dot(kly_v3_sub(k2, wr), hax) + 0.004f);
            KLY_EXPECT(side_out < 0.45f * hand_len);
            KLY_EXPECT(off_plane < 0.6f * hand_len);
            if (!(along > 0.4f * hand_len && along < kly_v3_dot(kly_v3_sub(k2, wr), hax) + 0.004f) || !(side_out < 0.45f * hand_len) ||
                !(off_plane < 0.6f * hand_len))
                fprintf(stderr, "    gallery %d side %d: thumb tip along %.3f (index PIP %.3f) out %.3f off plane %.3f, hand %.3f\n", i,
                        side, along, kly_v3_dot(kly_v3_sub(k2, wr), hax), side_out, off_plane, hand_len);
            /* gaps between neighbouring fingers' middle segments */
            for (int f = 0; f < 3; ++f) {
                int ja = J_INDEX2_L + o2 + 3 * f, jb = ja + 3;
                float gap = 1e9f;
                for (uint32_t v = 0; v < r->vertex_count; ++v) {
                    if (r->joints[v][0] != ja || r->weights[v][0] < 0.9f) continue;
                    for (uint32_t u = 0; u < r->vertex_count; ++u) {
                        if (r->joints[u][0] != jb || r->weights[u][0] < 0.9f) continue;
                        gap = fminf(gap, kly_v3_dist(r->positions[v], r->positions[u]));
                    }
                }
                KLY_EXPECT(gap > 0.0015f);
                if (!(gap > 0.0015f)) fprintf(stderr, "    gallery %d side %d fingers %d-%d: gap %.4f m\n", i, side, f, f + 1, gap);
            }
        }
        kly_char_fini(&c);
    }
    kly_char_baker_destroy(bk);
}

/* The thumb's root lies flat on every body: next to no skin near it is
 * folded over (a fold shows as a dark spike by the thumb, the inside of
 * the hand seen through the folded skin; a point half a millimetre out
 * along a folded triangle's normal is inside the body: the generalised
 * winding number of the skin round the hand there is 1 or -1, not 0),
 * and no triangle there is stretched across the hand (the fit projecting
 * the root through the palm onto its far side left edges of several
 * centimetres and sheets of folded skin, tens of square centimetres,
 * through the hand). A few square millimetres stay folded in the crease
 * on the palm's side of the web. Both hands, the gallery (a child among
 * them) and the extremes. */
static double solid_angle(KlyVec3 a, KlyVec3 b, KlyVec3 c) {
    double la = kly_v3_len(a), lb = kly_v3_len(b), lc = kly_v3_len(c);
    double det = kly_v3_dot(a, kly_v3_cross(b, c));
    double den = la * lb * lc + kly_v3_dot(a, b) * lc + kly_v3_dot(b, c) * la + kly_v3_dot(c, a) * lb;
    return 2.0 * atan2(det, den);
}

KLY_TEST(character_thumb_root_has_no_folds) {
    static const struct { const char *p; float v; } extremes[][2] = {
        { { "fat", 1 }, { "fat_arms", 1 } }, { { "muscle", 1 }, { "presentation", 1 } }, { { "presentation", -1 }, { "fat", 0 } },
        { { "presentation", 1 }, { "fat", 1 } },
    };
    KlyCharBaker *bk = kly_char_baker_create(shared_base());
    KlyCharBakeOptions o = bake_opts(false);
    o.gates.young_ages = true;
    int nbodies = GALLERY_COUNT + (int)KLY_ARRAY_COUNT(extremes);
    float worst_folded = 0;
    float worst_edge = 0;
    for (int i = 0; i < nbodies; ++i) {
        KlyCharacter c;
        KlyCharGates g = kly_char_gates_default();
        if (i < GALLERY_COUNT) {
            gallery_character(i, &c);
        } else {
            kly_char_init(&c);
            for (int k = 0; k < 2; ++k)
                kly_char_set(&c, (uint32_t)kly_char_param_find(extremes[i - GALLERY_COUNT][k].p), extremes[i - GALLERY_COUNT][k].v, &g);
        }
        c.garments.len = 0;
        kly_char_baker_update(bk, &c, &o);
        const KlyCharBake *r = kly_char_baker_result(bk);
        int32_t skin = kly_char_bake_find_material(r, "skin");
        for (int side = 0; side < 2; ++side) {
            int o2 = side ? J_SIDE_OFFSET : 0;
            if (c.limbs[side ? KLY_CHAR_ARM_RIGHT : KLY_CHAR_ARM_LEFT].cut) continue;
            KlyVec3 t1 = r->joints_desc[J_THUMB1_L + o2].position;
            float hand = kly_v3_dist(r->joints_desc[J_MIDDLE1_L + o2].position, r->joints_desc[J_HAND_L + o2].position);
            /* the skin round the hand (a cut far up the arm leaves a
             * hole whose solid angle from the hand is negligible) */
            KlyVec(uint32_t) tris = { 0 }, near = { 0 };
            for (uint32_t s = 0; s < r->submesh_count; ++s) {
                if ((int32_t)r->submeshes[s].material != skin) continue;
                for (uint32_t t = r->submeshes[s].first_index; t + 2 < r->submeshes[s].first_index + r->submeshes[s].index_count; t += 3) {
                    KlyVec3 m = kly_v3_scale(kly_v3_add(kly_v3_add(r->positions[r->indices[t]], r->positions[r->indices[t + 1]]),
                                                        r->positions[r->indices[t + 2]]),
                                             1.0f / 3.0f);
                    float d = kly_v3_dist(m, t1);
                    if (d < 5.0f * hand) kly_vec_push(&tris, t);
                    if (d < 0.4f * hand) kly_vec_push(&near, t);
                }
            }
            float folded = 0; /* m^2 */
            float edge = 0;
            for (uint32_t k = 0; k < near.len; ++k) {
                const uint32_t *ix = &r->indices[near.data[k]];
                KlyVec3 a = r->positions[ix[0]], b = r->positions[ix[1]], cc = r->positions[ix[2]];
                edge = fmaxf(edge, fmaxf(kly_v3_dist(a, b), fmaxf(kly_v3_dist(b, cc), kly_v3_dist(cc, a))));
                KlyVec3 n = kly_v3_cross(kly_v3_sub(b, a), kly_v3_sub(cc, a));
                if (kly_v3_len2(n) < 1e-14f) continue;
                KlyVec3 q = kly_v3_add(kly_v3_scale(kly_v3_add(kly_v3_add(a, b), cc), 1.0f / 3.0f), kly_v3_scale(kly_v3_norm(n), 0.0005f));
                double w = 0;
                for (uint32_t u = 0; u < tris.len; ++u) {
                    const uint32_t *jx = &r->indices[tris.data[u]];
                    w += solid_angle(kly_v3_sub(r->positions[jx[0]], q), kly_v3_sub(r->positions[jx[1]], q), kly_v3_sub(r->positions[jx[2]], q));
                }
                if (fabs(w / (4.0 * KLY_PI)) > 0.5) folded += 0.5f * kly_v3_len(n);
            }
            /* (12 square millimetres on a hand 97 mm long) */
            float allow = 12e-6f * (hand / 0.097f) * (hand / 0.097f);
            if (folded > allow || edge > 0.25f * hand)
                fprintf(stderr, "    body %d side %d: %.1f mm2 by the thumb's root folded over, longest edge %.1f mm (hand %.1f mm)\n", i, side,
                        (double)folded * 1e6, (double)edge * 1e3, (double)hand * 1e3);
            KLY_EXPECT(folded <= allow);
            KLY_EXPECT(edge < 0.25f * hand);
            worst_folded = fmaxf(worst_folded, folded);
            worst_edge = fmaxf(worst_edge, edge / hand);
            kly_vec_free(&tris);
            kly_vec_free(&near);
        }
        kly_char_fini(&c);
    }
    fprintf(stderr, "    note: thumb roots: at most %.1f mm2 folded, longest edge %.2f of the hand's length\n", (double)worst_folded * 1e6,
            (double)worst_edge);
    kly_char_baker_destroy(bk);
}

KLY_TEST(character_bake_gallery) {
    KlyCharBaker *bk = kly_char_baker_create(shared_base());
    KlyCharBakeOptions o = bake_opts(true);
    o.gates.young_ages = true;
    for (int i = 0; i < GALLERY_COUNT; ++i) {
        KlyCharacter c;
        gallery_character(i, &c);
        kly_char_baker_update(bk, &c, &o);
        const KlyCharBake *r = kly_char_baker_result(bk);
        check_bake(r);
        char name[32];
        snprintf(name, sizeof name, "gallery%d", i);
        dump_bake(name, r, NULL);
        kly_char_fini(&c);
    }
    kly_char_baker_destroy(bk);
}

/* ---- joints ---- */

/* Area of the skin's section by the plane through c with normal a, within
 * reach of c (pos: the skin's vertex positions, NULL for the rest). The
 * section's boundary runs counter-clockwise about a (each triangle's
 * segment oriented by its outward normal), so loops around c add their
 * area. */
static int top_joint(const KlyCharBake *r, uint32_t v) {
    int best = 0;
    for (int k = 1; k < 4; ++k)
        if (r->weights[v][k] > r->weights[v][best]) best = k;
    return r->joints[v][best];
}

/* (bones: only triangles with a vertex whose strongest bone is one of
 * them, so a finger's section leaves its neighbours out; NULL = any) */
static float section_area(const KlyCharBake *r, const KlyVec3 *pos, KlyVec3 c, KlyVec3 a, float reach, const int *bones) {
    if (!pos) pos = r->positions;
    int32_t skin = kly_char_bake_find_material(r, "skin");
    double area = 0;
    for (uint32_t s = 0; s < r->submesh_count; ++s) {
        if ((int32_t)r->submeshes[s].material != skin) continue;
        const uint32_t *ix = r->indices + r->submeshes[s].first_index;
        for (uint32_t t = 0; t + 2 < r->submeshes[s].index_count; t += 3) {
            KlyVec3 p[3];
            float d[3];
            for (int k = 0; k < 3; ++k) p[k] = pos[ix[t + k]], d[k] = kly_v3_dot(kly_v3_sub(p[k], c), a);
            KlyVec3 x[2];
            int n = 0;
            for (int k = 0; k < 3 && n < 2; ++k) {
                float d0 = d[k], d1 = d[(k + 1) % 3];
                if ((d0 < 0) == (d1 < 0)) continue;
                x[n++] = kly_v3_lerp(p[k], p[(k + 1) % 3], d0 / (d0 - d1));
            }
            if (n < 2 || kly_v3_dist(x[0], c) > reach || kly_v3_dist(x[1], c) > reach) continue;
            bool mine = !bones;
            for (int k = 0; k < 3 && !mine; ++k)
                for (const int *bb = bones; *bb >= 0 && !mine; ++bb) mine = top_joint(r, ix[t + k]) == *bb;
            if (!mine) continue;
            KlyVec3 nf = kly_v3_cross(kly_v3_sub(p[1], p[0]), kly_v3_sub(p[2], p[0]));
            KlyVec3 seg = kly_v3_sub(x[1], x[0]);
            if (kly_v3_dot(seg, kly_v3_cross(a, nf)) < 0) seg = kly_v3_neg(seg), x[0] = x[1];
            area += 0.5 * kly_v3_dot(a, kly_v3_cross(kly_v3_sub(x[0], c), seg));
        }
    }
    return (float)fabs(area); /* loops share one orientation (the winding's) */
}

static float ring_radius(const KlyCharBake *r, const KlyVec3 *pos, KlyVec3 c, KlyVec3 a, float reach, const int *bones) {
    float ar = section_area(r, pos, c, kly_v3_norm(a), reach, bones);
    return ar > 0 ? sqrtf(ar / KLY_PI) : 0.0f;
}

/* A joint between two bones (from -> at -> to, joint indices; to < 0: the
 * bone's tail) and how far either side its neighbouring rings are, as a
 * fraction of each bone's length. */
typedef struct JointRing {
    const char *name;
    int from, at, to;
    float near, reach;
    float lo, hi; /* the ratio's bounds */
    int bones[6]; /* the skin measured: these bones', -1 ended */
} JointRing;

static KlyVec3 bake_joint(const KlyCharBake *r, int j) { return r->joints_desc[j].position; }
static KlyVec3 bake_tail(const KlyCharBake *r, int j) {
    return kly_v3_add(r->joints_desc[j].position, r->joints_desc[j].tail);
}

/* The ring at the joint (in the plane bisecting the two bones) over the
 * mean of its neighbours' (perpendicular to each bone, `near` of its
 * length away); radii out. */
static float joint_ring_ratio(const KlyCharBake *r, const KlyVec3 *pos, const JointRing *jr, float out[3]) {
    KlyVec3 a = bake_joint(r, jr->from), j = bake_joint(r, jr->at), b = jr->to >= 0 ? bake_joint(r, jr->to) : bake_tail(r, jr->at);
    KlyVec3 u = kly_v3_norm(kly_v3_sub(j, a)), w = kly_v3_norm(kly_v3_sub(b, j));
    float lu = kly_v3_dist(a, j), lw = kly_v3_dist(j, b);
    float r0 = ring_radius(r, pos, kly_v3_sub(j, kly_v3_scale(u, jr->near * lu)), u, jr->reach, jr->bones);
    float r1 = ring_radius(r, pos, j, kly_v3_add(u, w), jr->reach, jr->bones);
    float r2 = ring_radius(r, pos, kly_v3_add(j, kly_v3_scale(w, jr->near * lw)), w, jr->reach, jr->bones);
    if (out) out[0] = r0, out[1] = r1, out[2] = r2;
    return r1 / (0.5f * (r0 + r2));
}

/* Within 5% of the neighbours, except: a knee may sit up to 8% under
 * them where a full thigh tapers into it (a waist, not a knob), and the
 * finger knuckles may stand up to 8% proud (a landmark). */
static const JointRing joint_rings[] = {
    { "elbow", J_ARM_L, J_FOREARM_L, J_HAND_L, 0.2f, 0.08f, 0.95f, 1.05f, { J_ARM_L, J_ARM_TWIST_L, J_FOREARM_L, J_FOREARM_TWIST_L, -1 } },
    { "wrist", J_FOREARM_L, J_HAND_L, -1, 0.2f, 0.06f, 0.95f, 1.05f, { J_FOREARM_L, J_FOREARM_TWIST_L, J_HAND_L, -1 } },
    { "knee", J_UPLEG_L, J_LEG_L, J_FOOT_L, 0.2f, 0.10f, 0.92f, 1.05f, { J_UPLEG_L, J_UPLEG_TWIST_L, J_LEG_L, -1 } },
    { "index knuckle", J_INDEX1_L, J_INDEX2_L, J_INDEX3_L, 0.35f, 0.014f, 0.95f, 1.08f, { J_INDEX1_L, J_INDEX2_L, J_INDEX3_L, -1 } },
    { "middle knuckle", J_MIDDLE1_L, J_MIDDLE2_L, J_MIDDLE3_L, 0.35f, 0.014f, 0.95f, 1.08f, { J_MIDDLE1_L, J_MIDDLE2_L, J_MIDDLE3_L, -1 } },
    { "ring knuckle", J_RING1_L, J_RING2_L, J_RING3_L, 0.35f, 0.013f, 0.95f, 1.08f, { J_RING1_L, J_RING2_L, J_RING3_L, -1 } },
    { "pinky knuckle", J_PINKY1_L, J_PINKY2_L, J_PINKY3_L, 0.35f, 0.012f, 0.95f, 1.08f, { J_PINKY1_L, J_PINKY2_L, J_PINKY3_L, -1 } },
};

/* Bodies across the extremes of the parameters that move the limbs. */
static void ring_body(int i, KlyCharacter *c, const KlyCharGates *g) {
    kly_char_init(c);
    c->hair.style = KLY_CHAR_HAIR_BALD;
    static const struct { const char *p; float v; } set[][3] = {
        { { NULL, 0 } },
        { { "presentation", -1 } },
        { { "presentation", 1 } },
        { { "muscle", 1 } },
        { { "muscle", 0 } },
        { { "fat", 1 } },
        { { "fat", 0 } },
        { { "age", 90 } },
        { { "age", 8 } },
        { { "presentation", 1 }, { "muscle", 1 }, { "fat", 0.6f } },
        { { "presentation", -1 }, { "fat", 1 }, { "fat_arms", 1 } },
        { { "presentation", -1 }, { "muscle", 0.1f }, { "fat", 0 } },
    };
    for (int k = 0; k < 3 && set[i][k].p; ++k) kly_char_set(c, (uint32_t)kly_char_param_find(set[i][k].p), set[i][k].v, g);
}
#define RING_BODIES 12

/* Joints don't bulge: at rest the ring at each elbow, wrist, knee and
 * finger knuckle is within 5% of its neighbours' mean, on bodies across
 * the extremes (smooth limbs; the kneecap and the elbow point are small
 * features to one side). Area-equivalent radii of the skin's sections. */
KLY_TEST(character_joint_rings_are_smooth) {
    KlyCharBaker *bk = kly_char_baker_create(shared_base());
    KlyCharBakeOptions o = bake_opts(false);
    o.gates.young_ages = true;
    float worst[KLY_ARRAY_COUNT(joint_rings)];
    for (size_t k = 0; k < KLY_ARRAY_COUNT(joint_rings); ++k) worst[k] = 1.0f;
    for (int i = 0; i < RING_BODIES; ++i) {
        KlyCharacter c;
        ring_body(i, &c, &o.gates);
        kly_char_baker_update(bk, &c, &o);
        const KlyCharBake *r = kly_char_baker_result(bk);
        for (size_t k = 0; k < KLY_ARRAY_COUNT(joint_rings); ++k) {
            float rr[3];
            float q = joint_ring_ratio(r, NULL, &joint_rings[k], rr);
            if (getenv("KLY_CHAR_RINGS"))
                fprintf(stderr, "    body %d %-15s %.1f / %.1f / %.1f mm  ratio %.3f\n", i, joint_rings[k].name, rr[0] * 1000, rr[1] * 1000,
                        rr[2] * 1000, q);
            if (fabsf(q - 1) > fabsf(worst[k] - 1)) worst[k] = q;
            KLY_EXPECT(q >= joint_rings[k].lo && q <= joint_rings[k].hi);
        }
        kly_char_fini(&c);
    }
    for (size_t k = 0; k < KLY_ARRAY_COUNT(joint_rings); ++k)
        fprintf(stderr, "    note: %s ring over its neighbours', worst of %d bodies: %.3f\n", joint_rings[k].name, RING_BODIES, worst[k]);
    kly_char_baker_destroy(bk);
}

/* The resting gaze turns each eyeball down about its joint (the iris's
 * pole lower by the gaze's share of CHAR_GAZE_DOWN), every vertex at the
 * same distance from the joint, and nothing else. */
KLY_TEST(character_resting_gaze_lowers_the_eyes) {
    const CharBase *b = (const CharBase *)shared_base();
    const CharBody *bd = &b->body0;
    CharPose ps = { b, b->v0, NULL, bd->joint, bd->land, bd->eye_radius, 1.0f };
    CharPartVec level = { 0 }, low = { 0 };
    parts_eyes(&ps, 0.0f, &level);
    parts_eyes(&ps, 1.0f, &low);
    KLY_REQUIRE(level.len == 1 && low.len == 1);
    const CharPart *a = &level.data[0], *c = &low.data[0];
    KLY_REQUIRE(a->p.len == c->p.len && a->p.len > 0);
    KlyVec3 e = bd->joint[J_EYE_L];
    KlyVec3 pole_a = kly_v3_sub(a->p.data[0], e), pole_c = kly_v3_sub(c->p.data[0], e); /* the left eye's front pole */
    float down = cm_atan2(-pole_c.y, pole_c.z) - cm_atan2(-pole_a.y, pole_a.z);
    KLY_EXPECT(fabsf(down - CHAR_GAZE_DOWN) < 1e-3f);
    KLY_EXPECT(fabsf(pole_c.x - pole_a.x) < 1e-6f);
    float worst = 0;
    for (uint32_t v = 0; v < a->p.len; ++v) {
        KlyVec3 j = bd->joint[a->p.data[v].x >= 0 ? J_EYE_L : J_EYE_R];
        worst = fmaxf(worst, fabsf(kly_v3_dist(a->p.data[v], j) - kly_v3_dist(c->p.data[v], j)));
    }
    KLY_EXPECT(worst < 1e-6f);
    part_free(&level.data[0]);
    part_free(&low.data[0]);
    kly_vec_free(&level);
    kly_vec_free(&low);
}

/* ---- .kchar files, components, saves ---- */

KLY_TEST(character_kchar_round_trip) {
    KlyCharGates g = kly_char_gates_default();
    g.young_ages = true;
    for (int i = 0; i < GALLERY_COUNT; ++i) {
        KlyCharacter c, d;
        gallery_character(i, &c);
        kly_char_sanitize(&c, &g);
        KlyStrBuf a = { 0 }, b2 = { 0 }, warn = { 0 };
        kly_char_write_kdl(&c, &a);
        kly_char_init(&d);
        KLY_EXPECT(kly_char_read_kdl(&d, kly_sb_str(&a), &g, &warn));
        if (warn.len) fprintf(stderr, "    %s", kly_sb_cstr(&warn));
        KLY_EXPECT(warn.len == 0);
        KLY_EXPECT(kly_char_equal(&c, &d));
        kly_char_write_kdl(&d, &b2);
        KLY_EXPECT(a.len == b2.len && memcmp(a.data, b2.data, a.len) == 0);
        if (i == 1) KLY_EXPECT(strstr(kly_sb_cstr(&a), "kind=\"skirt\"") != NULL);
        kly_sb_free(&a);
        kly_sb_free(&b2);
        kly_sb_free(&warn);
        kly_char_fini(&c);
        kly_char_fini(&d);
    }
    /* readers gate: a young body never keeps anatomy, young ages need the gate */
    const char *text = "kchar version=1\ncharacter nudity=#true {\n shape age=12.0\n anatomy chest_size=0.9 genitals=\"vulva\"\n}\n";
    KlyCharacter c;
    kly_char_init(&c);
    KlyStrBuf warn = { 0 };
    KLY_EXPECT(kly_char_read_kdl(&c, kly_str(text), &g, &warn));
    KLY_EXPECT(c.shape.age == 12.0f && c.anatomy.chest_size == 0 && c.anatomy.genitals == 0 && !c.nudity);
    KlyCharGates adult_only = kly_char_gates_default();
    KLY_EXPECT(kly_char_read_kdl(&c, kly_str(text), &adult_only, &warn));
    KLY_EXPECT(c.shape.age == KLY_CHAR_ADULT_AGE && c.anatomy.chest_size == 0);
    KLY_EXPECT(!kly_char_read_kdl(&c, kly_str("kchar version=99\ncharacter\n"), &g, &warn));
    KLY_EXPECT(!kly_char_read_kdl(&c, kly_str("character {"), &g, &warn));
    kly_sb_free(&warn);
    kly_char_fini(&c);
}

KLY_TEST(character_kchar_fuzz) {
    KlyCharacter c;
    gallery_character(2, &c);
    KlyStrBuf good = { 0 }, mut = { 0 }, warn = { 0 };
    kly_char_write_kdl(&c, &good);
    KlyCharGates g = kly_char_gates_default();
    FuzzRng r = fuzz_rng(77);
    uint32_t accepted = 0;
    for (int i = 0; i < 1500; ++i) {
        fuzz_mutate(&r, good.data, good.len, &mut);
        KlyCharacter d;
        kly_char_init(&d);
        kly_sb_clear(&warn);
        if (kly_char_read_kdl(&d, kly_sb_str(&mut), &g, &warn)) accepted++;
        /* whatever was read is a valid, sanitised description */
        KLY_EXPECT_EQ_INT(kly_char_sanitize(&d, &g), 0);
        kly_char_fini(&d);
    }
    KLY_EXPECT(accepted > 100);
    kly_sb_free(&good);
    kly_sb_free(&mut);
    kly_sb_free(&warn);
    kly_char_fini(&c);
}

KLY_TEST(character_component_and_save_data) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyId id = kly_char_register(ecs);
    KLY_EXPECT(id != 0 && kly_char_register(ecs) == id);
    KlyEntity e = kly_entity_new(ecs);
    KlyCharacter *c = kly_ensure_id(ecs, e, id);
    KlyCharacter def;
    kly_char_init(&def);
    KLY_EXPECT(kly_char_equal(c, &def)); /* the component starts at the defaults */
    c->shape.hip_width = 0.4f;
    kly_char_add_garment(c, KLY_CHAR_GARMENT_COAT, kly_v3(0.3f, 0.2f, 0.1f));
    /* saves store the description through reflection: parameters, not meshes */
    KlyTypeRegistry *types = kly_ecs_types(ecs);
    KlyTypeId t = kly_types_find(types, "KlyCharacter");
    KlySerialCtx ctx = kly_serial_ctx(types);
    KlyBinWriter w = { 0 };
    kly_serial_write_bin(&ctx, t, c, NULL, &w);
    fprintf(stderr, "    note: a character's save record is %u bytes\n", w.bytes.len);
    KLY_EXPECT(w.bytes.len < 4096);
    KlyCharacter back;
    kly_char_init(&back);
    KlyBinReader r = kly_bin_reader(w.bytes.data, w.bytes.len);
    KLY_EXPECT(kly_serial_read_bin(&ctx, t, &back, &r));
    KLY_EXPECT(kly_char_equal(c, &back));
    /* a delta against the defaults holds only what changed */
    KlyBinWriter dw = { 0 };
    uint32_t fields = kly_serial_write_bin(&ctx, t, c, &def, &dw);
    KLY_EXPECT(fields >= 1 && dw.bytes.len < w.bytes.len);
    kly_bin_free(&w);
    kly_bin_free(&dw);
    kly_char_fini(&back);
    kly_char_fini(&def);
    kly_ecs_destroy(ecs);
}

/* ---- base files ---- */

KLY_TEST(character_base_files_round_trip_and_reject_corruption) {
    const KlyCharBase *base = shared_base();
    KlyCharBytes core = { 0 }, anat = { 0 };
    KLY_REQUIRE(kly_char_base_save(base, &core, &anat));
    KLY_EXPECT(core.len > 100000 && anat.len > 100);
    fprintf(stderr, "    note: base files %u KB core, %u KB anatomy, hash %016llx\n", core.len / 1024, anat.len / 1024,
            (unsigned long long)kly_char_base_hash(base));
    KlyCharBase *loaded = kly_char_base_load(core.data, core.len);
    KLY_REQUIRE(loaded != NULL);
    KLY_EXPECT_EQ_U64(kly_char_base_hash(loaded), kly_char_base_hash(base));
    KLY_EXPECT(!kly_char_base_has_anatomy(loaded));
    KLY_EXPECT(kly_char_base_load_anatomy(loaded, anat.data, anat.len));
    KLY_EXPECT(kly_char_base_has_anatomy(loaded));
    /* identical bakes from the generated and the loaded base */
    KlyCharBaker *a = kly_char_baker_create(base), *b = kly_char_baker_create(loaded);
    KlyCharacter c;
    gallery_character(1, &c);
    KlyCharBakeOptions o = bake_opts(true);
    kly_char_baker_update(a, &c, &o);
    kly_char_baker_update(b, &c, &o);
    KLY_EXPECT_EQ_U64(kly_char_bake_hash(kly_char_baker_result(a)), kly_char_bake_hash(kly_char_baker_result(b)));
    kly_char_fini(&c);
    kly_char_baker_destroy(a);
    kly_char_baker_destroy(b);
    kly_char_base_free(loaded);
    /* truncations and byte flips fail cleanly */
    FuzzRng r = fuzz_rng(9);
    for (int i = 0; i < 60; ++i) {
        size_t n = fuzz_below(&r, core.len);
        KlyCharBase *x = kly_char_base_load(core.data, n);
        KLY_EXPECT(x == NULL);
        kly_char_base_free(x);
    }
    KlyCharBytes copy = { 0 };
    kly_vec_resize(&copy, core.len);
    for (int i = 0; i < 60; ++i) {
        memcpy(copy.data, core.data, core.len);
        for (int k = 0; k < 4; ++k) copy.data[fuzz_below(&r, core.len)] ^= (uint8_t)(1u << fuzz_below(&r, 8));
        KlyCharBase *x = kly_char_base_load(copy.data, copy.len);
        kly_char_base_free(x); /* may load if the flips hit harmless bytes; must not crash */
    }
    /* anatomy only loads onto its own core */
    KlyCharBase *other = kly_char_base_load(core.data, core.len);
    anat.data[20] ^= 0x40;
    KLY_EXPECT(!kly_char_base_load_anatomy(other, anat.data, anat.len));
    kly_char_base_free(other);
    kly_vec_free(&copy);
    kly_vec_free(&core);
    kly_vec_free(&anat);
}

/* Same seed and version, same bytes; the seed only matters with variation. */
KLY_TEST_SLOW(character_base_generation_is_deterministic) {
    KlyCharBase *a = kly_char_base_generate(&(KlyCharBaseDesc){ .seed = 7, .variation = 0.8f });
    KlyCharBase *b = kly_char_base_generate(&(KlyCharBaseDesc){ .seed = 7, .variation = 0.8f });
    KlyCharBase *c = kly_char_base_generate(&(KlyCharBaseDesc){ .seed = 8, .variation = 0.8f });
    KLY_EXPECT_EQ_U64(kly_char_base_hash(a), kly_char_base_hash(b));
    KLY_EXPECT(kly_char_base_hash(a) != kly_char_base_hash(c));
    KlyCharBytes ba = { 0 }, bb = { 0 };
    kly_char_base_save(a, &ba, NULL);
    kly_char_base_save(b, &bb, NULL);
    KLY_EXPECT(ba.len == bb.len && memcmp(ba.data, bb.data, ba.len) == 0);
    /* the default base is identical to the shared one generated earlier */
    KlyCharBase *d = kly_char_base_generate(&(KlyCharBaseDesc){ .anatomy = true });
    KLY_EXPECT_EQ_U64(kly_char_base_hash(d), kly_char_base_hash(shared_base()));
    kly_vec_free(&ba);
    kly_vec_free(&bb);
    kly_char_base_free(a);
    kly_char_base_free(b);
    kly_char_base_free(c);
    kly_char_base_free(d);
}

/* ---- clothing, limb differences, expressions ---- */

/* Distance from a point to the body's skin triangles (uniform grid). */
typedef struct SkinGrid {
    const KlyCharBake *r;
    KlyMap cells;
    KlyVec(uint32_t) list; /* pairs: next + 1, triangle */
} SkinGrid;

static uint64_t sg_key(int x, int y, int z) {
    return ((uint64_t)(uint32_t)(x + 4096) << 40) ^ ((uint64_t)(uint32_t)(y + 4096) << 20) ^ (uint64_t)(uint32_t)(z + 4096);
}

static void skin_grid(SkinGrid *g, const KlyCharBake *r, int32_t skin_mat) {
    memset(g, 0, sizeof *g);
    g->r = r;
    for (uint32_t s = 0; s < r->submesh_count; ++s) {
        if ((int32_t)r->submeshes[s].material != skin_mat) continue;
        for (uint32_t i = r->submeshes[s].first_index; i < r->submeshes[s].first_index + r->submeshes[s].index_count; i += 3) {
            KlyVec3 a = r->positions[r->indices[i]], b = r->positions[r->indices[i + 1]], c = r->positions[r->indices[i + 2]];
            KlyVec3 m = kly_v3_scale(kly_v3_add(kly_v3_add(a, b), c), 1.0f / 3.0f);
            uint64_t k = sg_key((int)floorf(m.x / 0.04f), (int)floorf(m.y / 0.04f), (int)floorf(m.z / 0.04f));
            uint64_t *h = kly_map_get_ptr(&g->cells, k);
            kly_vec_push(&g->list, h ? (uint32_t)*h : 0u);
            kly_vec_push(&g->list, i);
            uint32_t entry = g->list.len / 2;
            if (h) *h = entry;
            else kly_map_set(&g->cells, k, entry);
        }
    }
}

static float tri_signed(KlyVec3 p, KlyVec3 a, KlyVec3 b, KlyVec3 c, KlyVec3 na, KlyVec3 nb, KlyVec3 nc) {
    /* closest point by sampling the triangle (test helper: coarse but robust) */
    float best = 1e9f;
    KlyVec3 bn = kly_v3(0, 1, 0), bq = a;
    for (int i = 0; i <= 6; ++i)
        for (int j = 0; i + j <= 6; ++j) {
            float u = (float)i / 6, v = (float)j / 6;
            KlyVec3 q = kly_v3_add(kly_v3_add(kly_v3_scale(a, 1 - u - v), kly_v3_scale(b, u)), kly_v3_scale(c, v));
            float d = kly_v3_len2(kly_v3_sub(p, q));
            if (d < best) {
                best = d, bq = q;
                bn = kly_v3_add(kly_v3_add(kly_v3_scale(na, 1 - u - v), kly_v3_scale(nb, u)), kly_v3_scale(nc, v));
            }
        }
    float d = sqrtf(best);
    return kly_v3_dot(kly_v3_sub(p, bq), bn) < 0 ? -d : d;
}

static float skin_distance(const SkinGrid *g, KlyVec3 p) {
    const KlyCharBake *r = g->r;
    int cx = (int)floorf(p.x / 0.04f), cy = (int)floorf(p.y / 0.04f), cz = (int)floorf(p.z / 0.04f);
    float best = 1e9f, sd = 1e9f;
    for (int z = cz - 1; z <= cz + 1; ++z)
        for (int y = cy - 1; y <= cy + 1; ++y)
            for (int x = cx - 1; x <= cx + 1; ++x) {
                uint64_t h;
                if (!kly_map_get(&g->cells, sg_key(x, y, z), &h)) continue;
                for (uint32_t e = (uint32_t)h; e; e = g->list.data[2 * (e - 1)]) {
                    uint32_t i = g->list.data[2 * (e - 1) + 1];
                    uint32_t ia = r->indices[i], ib = r->indices[i + 1], ic = r->indices[i + 2];
                    KlyVec3 a = r->positions[ia], b = r->positions[ib], c = r->positions[ic];
                    KlyVec3 m = kly_v3_scale(kly_v3_add(kly_v3_add(a, b), c), 1.0f / 3.0f);
                    if (kly_v3_dist(m, p) > best + 0.03f) continue;
                    float d = tri_signed(p, a, b, c, r->normals[ia], r->normals[ib], r->normals[ic]);
                    if (fabsf(d) < best) best = fabsf(d), sd = d;
                }
            }
    return sd;
}

/* Inside the closed skin (body, caps, mouth and sockets), by ray parity. */
static bool inside_skin(const KlyCharBake *r, const int32_t *mats, int nm, KlyVec3 p) {
    KlyVec3 d = kly_v3_norm(kly_v3(1.0f, 0.0013f, 0.0007f));
    uint32_t hits = 0;
    for (uint32_t s = 0; s < r->submesh_count; ++s) {
        bool want = false;
        for (int m = 0; m < nm; ++m) want = want || (int32_t)r->submeshes[s].material == mats[m];
        if (!want) continue;
        for (uint32_t i = r->submeshes[s].first_index; i < r->submeshes[s].first_index + r->submeshes[s].index_count; i += 3) {
            KlyVec3 a = r->positions[r->indices[i]], b = r->positions[r->indices[i + 1]], c = r->positions[r->indices[i + 2]];
            if (fmaxf(a.y, fmaxf(b.y, c.y)) < p.y - 0.002f || fminf(a.y, fminf(b.y, c.y)) > p.y + 0.002f) continue;
            if (fmaxf(a.z, fmaxf(b.z, c.z)) < p.z - 0.002f || fminf(a.z, fminf(b.z, c.z)) > p.z + 0.002f) continue;
            KlyVec3 e1 = kly_v3_sub(b, a), e2 = kly_v3_sub(c, a), h = kly_v3_cross(d, e2);
            float det = kly_v3_dot(e1, h);
            if (fabsf(det) < 1e-12f) continue;
            float f = 1.0f / det;
            KlyVec3 sv = kly_v3_sub(p, a);
            float u = f * kly_v3_dot(sv, h);
            if (u < 0 || u > 1) continue;
            KlyVec3 q = kly_v3_cross(sv, e1);
            float v = f * kly_v3_dot(d, q);
            if (v < 0 || u + v > 1) continue;
            if (f * kly_v3_dot(e2, q) > 0) hits++;
        }
    }
    return (hits & 1) != 0;
}

KLY_TEST_SLOW(character_clothing_fits_every_body) {
    KlyCharBaker *bk = kly_char_baker_create(shared_base());
    KlyCharBakeOptions o = bake_opts(false);
    KlyRng rng = kly_rng_seed(42, 1);
    float worst = 1;
    uint32_t checked = 0;
    for (int i = 0; i < 6; ++i) {
        KlyCharacter c;
        random_character(&rng, &c, &o.gates);
        c.hair.style = KLY_CHAR_HAIR_SHORT;
        c.hair.facial = KLY_CHAR_FACIAL_NONE;
        c.anatomy.chest_size = kly_rng_f32(&rng);
        /* heavy thighs touch, and the two thigh surfaces then overlap (each leg
         * is fitted on its own): inside/outside is undefined there */
        c.shape.fat = fminf(c.shape.fat, 0.55f);
        c.shape.fat_thighs = fminf(c.shape.fat_thighs, 0.3f);
        c.shape.hip_width = fminf(c.shape.hip_width, 0.5f);
        static const KlyCharGarmentKind outfits[3][3] = {
            { KLY_CHAR_GARMENT_TSHIRT, KLY_CHAR_GARMENT_PANTS, KLY_CHAR_GARMENT_SHOES },
            { KLY_CHAR_GARMENT_LONGSLEEVE, KLY_CHAR_GARMENT_SKIRT, KLY_CHAR_GARMENT_COAT },
            { KLY_CHAR_GARMENT_TOP, KLY_CHAR_GARMENT_SHORTS, KLY_CHAR_GARMENT_BRIEFS },
        };
        for (int k = 0; k < 3; ++k) kly_char_add_garment(&c, outfits[i % 3][k], kly_v3(0.5f, 0.5f, 0.5f));
        kly_char_baker_update(bk, &c, &o);
        const KlyCharBake *r = kly_char_baker_result(bk);
        SkinGrid g;
        skin_grid(&g, r, kly_char_bake_find_material(r, "skin"));
        int32_t skin_mats[2] = { kly_char_bake_find_material(r, "skin"), kly_char_bake_find_material(r, "mouth") };
        for (uint32_t s = 0; s < r->submesh_count; ++s) {
            const char *name = r->materials[r->submeshes[s].material].name;
            if (strncmp(name, "garment.", 8) != 0) continue;
            for (uint32_t k = r->submeshes[s].first_index; k < r->submeshes[s].first_index + r->submeshes[s].index_count; k += 7) {
                KlyVec3 gp = r->positions[r->indices[k]];
                /* the crotch crease, where the thighs meet, is a known limitation */
                if (fabsf(gp.x) < 0.035f && gp.y < r->joints_desc[J_HIPS].position.y && gp.y > r->joints_desc[J_LEG_L].position.y) continue;
                float d = fabsf(skin_distance(&g, gp));
                if (d < 0.02f && inside_skin(r, skin_mats, 2, gp)) d = -d;
                if (d > 0.5f) continue; /* far from any skin (skirt hem) */
                if (d < -0.0005f && getenv("KLY_CHAR_DEBUG")) { KlyVec3 q = r->positions[r->indices[k]]; fprintf(stderr, "    pen %s %.4f at %.3f %.3f %.3f\n", name, d, q.x, q.y, q.z); }
                worst = fminf(worst, d);
                checked++;
            }
        }
        kly_map_free(&g.cells);
        kly_vec_free(&g.list);
        kly_char_fini(&c);
    }
    fprintf(stderr, "    note: %u garment vertices checked, closest to the skin %.2f mm\n", checked, worst * 1000.0f);
    KLY_EXPECT(checked > 1000);
    /* tolerance: the generated foot surface still has small folds at the toes
     * (documented in docs/known-issues.md) */
    KLY_EXPECT(worst > -0.004f);
    kly_char_baker_destroy(bk);
}

/* Welds by position and checks that every edge has exactly two triangles. */
static uint32_t open_edges(const KlyCharBake *r, uint32_t first_sub, uint32_t nsub, const int32_t *mats, int nm) {
    KlyMap weld = { 0 }, edges = { 0 };
    uint32_t *id = kly_alloc(sizeof(uint32_t) * r->vertex_count);
    for (uint32_t v = 0; v < r->vertex_count; ++v) {
        KlyVec3 p = r->positions[v];
        uint64_t key = sg_key((int)lroundf(p.x * 2e4f), (int)lroundf(p.y * 2e4f), (int)lroundf(p.z * 2e4f)) * 31u +
                       (uint64_t)(int64_t)lroundf(p.x * 2e4f);
        uint64_t got;
        if (!kly_map_get(&weld, key, &got)) {
            got = v;
            kly_map_set(&weld, key, got);
        }
        id[v] = (uint32_t)got;
    }
    for (uint32_t s = first_sub; s < first_sub + nsub; ++s) {
        bool want = false;
        for (int m = 0; m < nm; ++m) want = want || (int32_t)r->submeshes[s].material == mats[m];
        if (!want) continue;
        for (uint32_t i = r->submeshes[s].first_index; i < r->submeshes[s].first_index + r->submeshes[s].index_count; i += 3)
            for (int k = 0; k < 3; ++k) {
                uint32_t a = id[r->indices[i + (uint32_t)k]], b = id[r->indices[i + (uint32_t)(k + 1) % 3]];
                if (a == b) continue;
                uint64_t key = a < b ? ((uint64_t)a << 32 | b) : ((uint64_t)b << 32 | a);
                uint64_t *c = kly_map_get_ptr(&edges, key);
                if (c) (*c)++;
                else kly_map_set(&edges, key, 1);
            }
    }
    uint32_t open = 0;
    for (uint32_t i = 0; i < edges.count; ++i) {
        if (edges.values[i] == 2) continue;
        /* (where the first few are, for the next run's reader) */
        if (open < 6) {
            uint64_t k = edges.keys[i];
            KlyVec3 a = r->positions[(uint32_t)(k >> 32)], c = r->positions[(uint32_t)k];
            fprintf(stderr, "    open edge (%u faces) at (%.3f, %.3f, %.3f), %.2f mm long\n", (unsigned)edges.values[i], (double)(0.5f * (a.x + c.x)),
                    (double)(0.5f * (a.y + c.y)), (double)(0.5f * (a.z + c.z)), (double)kly_v3_dist(a, c) * 1e3);
            /* its triangles: their own (unwelded) vertices and submesh,
             * so a duplicated face reads apart from two sheets that meet */
            if (open < 2)
                for (uint32_t sm = first_sub; sm < first_sub + nsub; ++sm)
                    for (uint32_t t = r->submeshes[sm].first_index; t < r->submeshes[sm].first_index + r->submeshes[sm].index_count; t += 3)
                        for (uint32_t e = 0; e < 3; ++e) {
                            uint32_t ra = r->indices[t + e], rb = r->indices[t + (e + 1) % 3], wa = id[ra], wb = id[rb];
                            if ((wa < wb ? ((uint64_t)wa << 32 | wb) : ((uint64_t)wb << 32 | wa)) != k) continue;
                            fprintf(stderr, "      triangle (%u %u %u) in %s, edge %u-%u\n", (unsigned)r->indices[t], (unsigned)r->indices[t + 1],
                                    (unsigned)r->indices[t + 2], r->materials[r->submeshes[sm].material].name, (unsigned)ra, (unsigned)rb);
                        }
        }
        open++;
    }
    kly_free(id);
    kly_map_free(&weld);
    kly_map_free(&edges);
    return open;
}

KLY_TEST(character_limb_differences_stay_watertight) {
    KlyCharBaker *bk = kly_char_baker_create(shared_base());
    KlyCharBakeOptions o = bake_opts(false);
    for (int cut = 0; cut < KLY_CHAR_LIMB_CUT_COUNT; ++cut) {
        KlyCharacter c;
        kly_char_init(&c);
        c.hair.style = KLY_CHAR_HAIR_BALD;
        for (int l = 0; l < KLY_CHAR_LIMB_COUNT; ++l) c.limbs[l].cut = (l + cut) % KLY_CHAR_LIMB_CUT_COUNT;
        c.limbs[KLY_CHAR_LEG_LEFT].prosthetic = true;
        kly_char_baker_update(bk, &c, &o);
        const KlyCharBake *r = kly_char_baker_result(bk);
        check_bake(r);
        int32_t mats[2] = { kly_char_bake_find_material(r, "skin"), kly_char_bake_find_material(r, "mouth") };
        uint32_t open = open_edges(r, 0, r->submesh_count, mats, 2);
        if (open) fprintf(stderr, "    cut pattern %d: %u open edges\n", cut, open);
        KLY_EXPECT_EQ_INT(open, 0);
        KLY_EXPECT((kly_char_bake_find_material(r, "prosthetic.leg_left") >= 0) == (c.limbs[KLY_CHAR_LEG_LEFT].cut != 0));
        kly_char_fini(&c);
    }
    kly_char_baker_destroy(bk);
}

/* ---- FACS expressions on the template ---- */

/* Dense deltas of a sum of expression targets (weights by name). */
/* Expression deltas of the base for named shapes at weights, with the
 * expression correctives they drive (in-betweens, combinations) unless
 * `linear`. */
static void expr_deltas_ex(const CharBase *b, const char *const *names, const float *w, int n, KlyVec3 *out, bool linear) {
    memset(out, 0, sizeof(KlyVec3) * b->nv);
    for (uint32_t t = 0; t < b->nt; ++t) {
        const CharTarget *tg = &b->targets[t];
        float wt = 0;
        if (tg->kind == TK_EXPRESSION) {
            for (int k = 0; k < n; ++k)
                if (!strcmp(tg->name, names[k])) wt += w[k];
        } else if (tg->kind == TK_CORRECTIVE && !linear) {
            wt = 1;
            for (uint32_t k = 0; k < tg->drv_n; ++k) {
                float x = 0;
                for (int q = 0; q < n; ++q)
                    if (!strcmp(kly_char_expression_name((uint32_t)tg->drv[k]), names[q])) x += w[q];
                x = x < 0 ? 0 : x > 1 ? 1 : x;
                float lo = tg->drv_lo[k], pk = tg->drv_peak[k], hi = tg->drv_hi[k] > 0 ? tg->drv_hi[k] : 1.0f;
                if (pk != 0) x = x <= lo || x >= hi ? 0 : x < pk ? (x - lo) / (pk - lo) : (hi - x) / (hi - pk);
                wt *= x;
            }
        }
        if (wt == 0) continue;
        for (uint32_t i = 0; i < tg->count; ++i) {
            uint32_t v = b->t_idx.data[tg->first + i];
            out[v] = kly_v3_add(out[v], kly_v3_scale(b->t_d.data[tg->first + i], wt));
        }
    }
}

static void expr_deltas(const CharBase *b, const char *const *names, const float *w, int n, KlyVec3 *out) {
    expr_deltas_ex(b, names, w, n, out, false);
}

static const CharTarget *expr_target(const CharBase *b, const char *name) {
    for (uint32_t t = 0; t < b->nt; ++t)
        if (b->targets[t].kind == TK_EXPRESSION && !strcmp(b->targets[t].name, name)) return &b->targets[t];
    return NULL;
}

static uint16_t *vertex_flags(const CharBase *b) {
    uint16_t *fl = kly_calloc(b->nv, sizeof(uint16_t));
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k) fl[b->quads[4 * f + k]] |= b->ftag[f].flags;
    return fl;
}

/* The lips' seams as continuous curves: per lip the envelope of its mesh
 * edges seen from the front (at any x the lowest point of the upper lip's
 * edges spanning it, the highest of the lower lip's). The worst crossing
 * (metres, > 0 = through) of one lip through the other is each lip vertex
 * against the other lip's seam: between the vertices the difference of
 * the two piecewise linear envelopes is convex, so its maximum is at one
 * of them. Vertices beyond 0.85 of the mouth's half width (the corners,
 * where the lips meet) are not checked. */
typedef struct LipSeams {
    const CharBase *b;
    U32Vec v[2], e[2]; /* upper, lower: the vertices, the edges (two each) */
} LipSeams;
static LipSeams g_lip_seams;

static int cmp_u64_asc(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static const LipSeams *lip_seams(const CharBase *b, const uint16_t *fl) {
    LipSeams *s = &g_lip_seams;
    if (s->b == b) return s;
    for (int k = 0; k < 2; ++k) kly_vec_clear(&s->v[k]), kly_vec_clear(&s->e[k]);
    s->b = b;
    const CharBody *bd = &b->body0;
    float half = 0.85f * (bd->land[L_MOUTH_L].x - bd->land[L_MOUTH].x);
    for (uint32_t v = 0; v < b->nv; ++v) {
        bool up = (fl[v] & FL_LIP_UPPER) && !(fl[v] & FL_LIP_LOWER), lo = (fl[v] & FL_LIP_LOWER) && !(fl[v] & FL_LIP_UPPER);
        if ((up || lo) && fabsf(b->v0[v].x) <= half) kly_vec_push(&s->v[up ? 0 : 1], v);
    }
    KlyVec(uint64_t) keys[2] = { { 0 }, { 0 } };
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int c = 0; c < 4; ++c) {
            uint32_t a = b->quads[4 * f + c], e = b->quads[4 * f + (c + 1) % 4];
            for (int k = 0; k < 2; ++k) {
                uint16_t mine = k ? FL_LIP_LOWER : FL_LIP_UPPER, other = k ? FL_LIP_UPPER : FL_LIP_LOWER;
                if ((fl[a] & mine) && !(fl[a] & other) && (fl[e] & mine) && !(fl[e] & other))
                    kly_vec_push(&keys[k], a < e ? (uint64_t)a << 32 | e : (uint64_t)e << 32 | a);
            }
        }
    for (int k = 0; k < 2; ++k) {
        qsort(keys[k].data, keys[k].len, sizeof(uint64_t), cmp_u64_asc);
        for (uint32_t i = 0; i < keys[k].len; ++i) {
            if (i && keys[k].data[i] == keys[k].data[i - 1]) continue;
            kly_vec_push(&s->e[k], (uint32_t)(keys[k].data[i] >> 32));
            kly_vec_push(&s->e[k], (uint32_t)keys[k].data[i]);
        }
        kly_vec_free(&keys[k]);
    }
    return s;
}

typedef struct SeamSeg {
    float x0, y0, x1, y1;
} SeamSeg;

static int cmp_seam_seg(const void *a, const void *b) {
    float x = ((const SeamSeg *)a)->x0, y = ((const SeamSeg *)b)->x0;
    return x < y ? -1 : x > y;
}

static float lip_overlap(const CharBase *b, const uint16_t *fl, const KlyVec3 *d) {
    const LipSeams *s = lip_seams(b, fl);
    SeamSeg *seg[2];
    float span[2] = { 0, 0 };
    for (int k = 0; k < 2; ++k) {
        uint32_t n = s->e[k].len / 2;
        seg[k] = kly_alloc(sizeof(SeamSeg) * (n ? n : 1));
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t va = s->e[k].data[2 * i], vb = s->e[k].data[2 * i + 1];
            KlyVec3 pa = kly_v3_add(b->v0[va], d[va]), pb = kly_v3_add(b->v0[vb], d[vb]);
            if (pb.x < pa.x) {
                KlyVec3 t = pa;
                pa = pb, pb = t;
            }
            seg[k][i] = (SeamSeg){ pa.x, pa.y, pb.x, pb.y };
            span[k] = fmaxf(span[k], pb.x - pa.x);
        }
        qsort(seg[k], n, sizeof(SeamSeg), cmp_seam_seg);
    }
    float worst = -1e9f;
    for (int k = 0; k < 2; ++k) {
        const SeamSeg *o = seg[1 - k];
        uint32_t no = s->e[1 - k].len / 2;
        bool other_upper = k == 1;
        for (uint32_t i = 0; i < s->v[k].len; ++i) {
            uint32_t v = s->v[k].data[i];
            KlyVec3 p = kly_v3_add(b->v0[v], d[v]);
            /* the other lip's segments starting at or left of p.x, back as far as the longest reaches */
            uint32_t lo = 0, hi = no;
            while (lo < hi) {
                uint32_t mid = (lo + hi) / 2;
                if (o[mid].x0 <= p.x) lo = mid + 1;
                else hi = mid;
            }
            float best = other_upper ? 1e9f : -1e9f;
            bool any = false;
            for (uint32_t j = lo; j-- > 0 && o[j].x0 >= p.x - span[1 - k];) {
                const SeamSeg *g = &o[j];
                if (p.x > g->x1) continue;
                float y = g->x1 > g->x0 ? g->y0 + (g->y1 - g->y0) * ((p.x - g->x0) / (g->x1 - g->x0)) : other_upper ? fminf(g->y0, g->y1) : fmaxf(g->y0, g->y1);
                best = other_upper ? fminf(best, y) : fmaxf(best, y);
                any = true;
            }
            if (!any) continue;
            worst = fmaxf(worst, k == 0 ? best - p.y : p.y - best);
        }
    }
    kly_free(seg[0]);
    kly_free(seg[1]);
    return worst;
}

/* Same for the left eye's lids (upper below lower), and the closest any lid
 * vertex comes to the eyeball centre in eye radii. */
static float lid_overlap(const CharBase *b, const uint16_t *fl, const KlyVec3 *d, float *closest) {
    const CharBody *bd = &b->body0;
    KlyVec3 e = bd->joint[J_EYE_L];
    float r = bd->eye_radius;
    enum { NB = 24 };
    float lo_max[NB], up_min[NB];
    for (int i = 0; i < NB; ++i) lo_max[i] = -1e9f, up_min[i] = 1e9f;
    *closest = 1e9f;
    for (uint32_t v = 0; v < b->nv; ++v) {
        bool up = (fl[v] & FL_LID_UPPER) && !(fl[v] & FL_LID_LOWER), lo = (fl[v] & FL_LID_LOWER) && !(fl[v] & FL_LID_UPPER);
        if ((!up && !lo) || b->v0[v].x <= 0) continue;
        KlyVec3 p = kly_v3_add(b->v0[v], d[v]), q = kly_v3_sub(p, e);
        if (kly_v3_len(kly_v3_sub(b->v0[v], e)) > 1.6f * r || q.z < 0) continue;
        *closest = fminf(*closest, kly_v3_len(q) / r);
        if (fabsf(q.x) > 0.75f * r) continue; /* the corners, where the lids meet */
        int bin = (int)floorf((q.x / r + 0.75f) / 1.5f * NB);
        if (bin < 0 || bin >= NB) continue;
        if (up) up_min[bin] = fminf(up_min[bin], p.y);
        else lo_max[bin] = fmaxf(lo_max[bin], p.y);
    }
    float worst = -1e9f;
    for (int i = 0; i < NB; ++i)
        if (up_min[i] < 1e8f && lo_max[i] > -1e8f) worst = fmaxf(worst, lo_max[i] - up_min[i]);
    return worst;
}

typedef struct ExprCombo {
    const char *n[2];
    float w[2];
} ExprCombo;

KLY_TEST(character_expressions_facs) {
    const CharBase *b = (const CharBase *)shared_base();
    const CharBody *bd = &b->body0;
    uint16_t *fl = vertex_flags(b);
    KlyVec3 *d = kly_alloc(sizeof(KlyVec3) * b->nv), *d2 = kly_alloc(sizeof(KlyVec3) * b->nv);
    /* sparsity is measured by the skin's area (each vertex a quarter of
     * its faces'), so a face modelled with more rings round the eyes and
     * the lips counts as the same skin */
    uint32_t head = 0;
    double head_area = 0;
    float *varea = kly_calloc(b->nv, sizeof(float));
    for (uint32_t f = 0; f < b->nf; ++f) {
        const uint32_t *q = &b->quads[4 * f];
        float a = 0.5f * kly_v3_len(kly_v3_cross(kly_v3_sub(b->v0[q[2]], b->v0[q[0]]), kly_v3_sub(b->v0[q[3]], b->v0[q[1]])));
        for (int k = 0; k < 4; ++k) varea[q[k]] += 0.25f * a;
        if (b->ftag[f].part == G_HEAD) head++, head_area += a;
    }
    float er = bd->eye_radius;
    KlyVec3 eye = bd->joint[J_EYE_L];
    uint32_t worst_count = 0;
    double worst_share = 0;
    const char *worst_name = "", *worst_share_name = "";
    const float one = 1.0f;
    for (uint32_t e = 0; e < KLY_CHAR_EXPRESSION_COUNT; ++e) {
        const char *name = kly_char_expression_name(e);
        const CharTarget *t = expr_target(b, name);
        KLY_REQUIRE(t != NULL);
        KLY_EXPECT(t->count > 0);
        if (t->count > worst_count) worst_count = t->count, worst_name = name;
        expr_deltas(b, &name, &one, 1, d);
        /* symmetry: a Left shape mirrors its Right one exactly; a shape with
         * no side is its own mirror */
        size_t len = strlen(name);
        bool left = len > 4 && !strcmp(name + len - 4, "Left"), right = len > 5 && !strcmp(name + len - 5, "Right");
        float asym = 0;
        if (left) {
            char other[64];
            snprintf(other, sizeof other, "%.*sRight", (int)(len - 4), name);
            const char *on = other;
            expr_deltas(b, &on, &one, 1, d2);
            for (uint32_t v = 0; v < b->nv; ++v) {
                KlyVec3 m = d[b->mirror[v]];
                asym = fmaxf(asym, kly_v3_dist(d2[v], kly_v3(-m.x, m.y, m.z)));
            }
        } else if (!right) {
            for (uint32_t v = 0; v < b->nv; ++v) {
                KlyVec3 m = d[b->mirror[v]];
                asym = fmaxf(asym, kly_v3_dist(d[v], kly_v3(-m.x, m.y, m.z)));
            }
        }
        if (asym > 1e-6f) fprintf(stderr, "    asymmetric %s: %.6f\n", name, asym);
        KLY_EXPECT(asym <= 1e-6f);
        /* sparsity and locality: a shape moves only its region */
        bool brow = !strncmp(name, "brow", 4), eyes = !strncmp(name, "eye", 3), mouth = !strncmp(name, "mouth", 5);
        bool sided = (left || right) && strncmp(name, "jaw", 3) && strcmp(name, "mouthLeft") && strcmp(name, "mouthRight");
        uint32_t outside = 0;
        for (uint32_t i = 0; i < t->count; ++i) {
            KlyVec3 p = b->v0[b->t_idx.data[t->first + i]];
            if (brow && p.y < bd->land[L_NOSE_BRIDGE].y - 0.012f) outside++;
            if (eyes && kly_v3_dist(kly_v3(fabsf(p.x), p.y, p.z), eye) > 2.7f * er) outside++;
            if (mouth && p.y > eye.y - 1.2f * er) outside++; /* the lower face (a smile lifts the cheeks) */
            if (sided && (left ? p.x < -0.008f : p.x > 0.008f)) outside++;
        }
        if (outside) fprintf(stderr, "    %s: %u of %u vertices outside its region\n", name, outside, t->count);
        KLY_EXPECT_EQ_INT(outside, 0);
        double area = 0;
        for (uint32_t i = 0; i < t->count; ++i) area += varea[b->t_idx.data[t->first + i]];
        if (area > worst_share * head_area) worst_share = area / head_area, worst_share_name = name;
        KLY_EXPECT(area < (strncmp(name, "jaw", 3) ? head_area / 6 : head_area / 3));
    }
    fprintf(stderr, "    note: largest expression support %s, %u vertices (head faces %u); largest share of the head's skin %s, %.1f%%\n",
            worst_name, worst_count, head, worst_share_name, worst_share * 100.0);
    kly_free(varea);
    /* lips never cross, alone or in the usual combinations */
    static const ExprCombo lips[] = {
        { { "jawOpen", NULL }, { 1, 0 } },
        { { "jawOpen", "mouthClose" }, { 1, 1 } },
        { { "mouthFunnel", NULL }, { 1, 0 } },
        { { "mouthPucker", NULL }, { 1, 0 } },
        { { "mouthSmileLeft", "mouthSmileRight" }, { 1, 1 } },
        { { "mouthFrownLeft", "mouthFrownRight" }, { 1, 1 } },
        { { "mouthPressLeft", "mouthPressRight" }, { 1, 1 } },
        { { "mouthRollLower", NULL }, { 1, 0 } },
        { { "mouthRollUpper", NULL }, { 1, 0 } },
        { { "mouthShrugLower", NULL }, { 1, 0 } },
        { { "mouthShrugUpper", NULL }, { 1, 0 } },
        { { "mouthStretchLeft", "mouthStretchRight" }, { 1, 1 } },
        { { "mouthLeft", NULL }, { 1, 0 } },
        { { "mouthDimpleLeft", "mouthDimpleRight" }, { 1, 1 } },
        { { "mouthUpperUpLeft", "mouthLowerDownLeft" }, { 1, 1 } },
        { { "jawOpen", "mouthFunnel" }, { 1, 1 } },
        { { "cheekPuff", NULL }, { 1, 0 } },
        { { "tongueOut", "jawOpen" }, { 1, 1 } },
    };
    memset(d, 0, sizeof(KlyVec3) * b->nv);
    float rest = lip_overlap(b, fl, d), worst_lip = -1;
    for (size_t i = 0; i < KLY_ARRAY_COUNT(lips); ++i) {
        expr_deltas(b, lips[i].n, lips[i].w, lips[i].n[1] ? 2 : 1, d);
        float o = lip_overlap(b, fl, d);
        if (o > 0.0002f)
            fprintf(stderr, "    lips cross under %s %s by %.2f mm\n", lips[i].n[0], lips[i].n[1] ? lips[i].n[1] : "", o * 1000);
        worst_lip = fmaxf(worst_lip, o);
    }
    /* lids: never through each other or into the eyeball */
    static const ExprCombo lids[] = {
        { { "eyeBlinkLeft", NULL }, { 1, 0 } },
        { { "eyeBlinkLeft", "eyeLookDownLeft" }, { 1, 1 } },
        { { "eyeBlinkLeft", "eyeWideLeft" }, { 1, 1 } },
        { { "eyeSquintLeft", "cheekSquintLeft" }, { 1, 1 } },
        { { "eyeWideLeft", NULL }, { 1, 0 } },
        { { "eyeLookUpLeft", NULL }, { 1, 0 } },
        { { "eyeBlinkLeft", "eyeLookUpLeft" }, { 1, 1 } },
        { { "eyeBlinkLeft", "eyeSquintLeft" }, { 1, 1 } },
        { { "eyeBlinkLeft", "eyeSquintLeft" }, { 0.5f, 1 } },
        { { "eyeBlinkLeft", "eyeSquintLeft" }, { 0.5f, 0.5f } },
    };
    float worst_lid = -1, closest = 1e9f, c, rest_closest;
    memset(d, 0, sizeof(KlyVec3) * b->nv);
    lid_overlap(b, fl, d, &rest_closest);
    for (size_t i = 0; i < KLY_ARRAY_COUNT(lids); ++i) {
        expr_deltas(b, lids[i].n, lids[i].w, lids[i].n[1] ? 2 : 1, d);
        float o = lid_overlap(b, fl, d, &c);
        if (o > 0.0002f)
            fprintf(stderr, "    lids cross under %s %s by %.2f mm\n", lids[i].n[0], lids[i].n[1] ? lids[i].n[1] : "", o * 1000);
        worst_lid = fmaxf(worst_lid, o);
        /* turns about the eyeball (the combination correctives compose a
         * blink and another lid shape into one turn): never into it */
        if (c < 1.0f) fprintf(stderr, "    lids into the eye under %s %s: %.3f r\n", lids[i].n[0], lids[i].n[1] ? lids[i].n[1] : "", c);
        closest = fminf(closest, c);
    }
    /* partial blinks: the in-betweens keep the lid on its arc */
    float partial = 1e9f, partial_linear = 1e9f;
    const char *bl = "eyeBlinkLeft";
    for (int k = 1; k < 20; ++k) {
        float wk = 0.05f * (float)k;
        expr_deltas(b, &bl, &wk, 1, d);
        lid_overlap(b, fl, d, &c);
        partial = fminf(partial, c);
        expr_deltas_ex(b, &bl, &wk, 1, d, true);
        lid_overlap(b, fl, d, &c);
        partial_linear = fminf(partial_linear, c);
    }
    fprintf(stderr, "    note: partial blinks: lids within %.3f r of the eye's centre (%.3f r without the in-betweens)\n", partial,
            partial_linear);
    KLY_EXPECT(partial > 1.0f); /* outside the eyeball (between the in-betweens a few hundredths of r closer than at rest) */
    /* correctives are exact mirrors left to right, and symmetric ones symmetric */
    float casym = 0;
    for (uint32_t t = 0; t < b->nt; ++t) {
        const CharTarget *tg = &b->targets[t];
        if (tg->kind != TK_CORRECTIVE) continue;
        char other[64], swapped[64];
        const char *l = strstr(tg->name, "Left");
        bool sym = !l && !strstr(tg->name, "Right");
        if (!l && !sym) continue;
        /* the mirror: Left and Right swapped (a pair's halves in either order) */
        size_t o = 0;
        for (const char *q = tg->name; *q && o + 6 < sizeof other;) {
            if (!strncmp(q, "Left", 4)) memcpy(other + o, "Right", 5), o += 5, q += 4;
            else if (!strncmp(q, "Right", 5)) memcpy(other + o, "Left", 4), o += 4, q += 5;
            else other[o++] = *q++;
        }
        other[o] = 0;
        swapped[0] = 0;
        const char *sep = strpbrk(other, "+*&<>~^");
        char flip = !sep ? 0 : *sep == '<' ? '>' : *sep == '>' ? '<' : *sep;
        const char *at = sep && (*sep == '~' || *sep == '^') ? strchr(sep, '@') : NULL;
        if (at && strlen(at) == 3) /* a lattice node "a~c@ij" (or an eighth's, '^'): c~a@ji */
            snprintf(swapped, sizeof swapped, "%.*s%c%.*s@%c%c", (int)(at - sep - 1), sep + 1, *sep, (int)(sep - other), other, at[2], at[1]);
        else if (sep) snprintf(swapped, sizeof swapped, "%s%c%.*s", sep + 1, flip, (int)(sep - other), other);
        const CharTarget *rt = NULL;
        for (uint32_t u = 0; u < b->nt && !rt; ++u)
            if (b->targets[u].kind == TK_CORRECTIVE && (!strcmp(b->targets[u].name, other) || !strcmp(b->targets[u].name, swapped)))
                rt = &b->targets[u];
        if (!rt) fprintf(stderr, "    no mirror for %s\n", tg->name);
        KLY_REQUIRE(rt != NULL);
        memset(d, 0, sizeof(KlyVec3) * b->nv);
        memset(d2, 0, sizeof(KlyVec3) * b->nv);
        for (uint32_t i = 0; i < tg->count; ++i) d[b->t_idx.data[tg->first + i]] = b->t_d.data[tg->first + i];
        for (uint32_t i = 0; i < rt->count; ++i) d2[b->t_idx.data[rt->first + i]] = b->t_d.data[rt->first + i];
        for (uint32_t v = 0; v < b->nv; ++v) {
            KlyVec3 m = d[b->mirror[v]];
            casym = fmaxf(casym, kly_v3_dist(d2[v], kly_v3(-m.x, m.y, m.z)));
        }
    }
    KLY_EXPECT(casym <= 1e-6f);
    /* a blink closes the eye: the lids come within a millimetre */
    const char *blink_name = "eyeBlinkLeft";
    expr_deltas(b, &blink_name, &one, 1, d);
    float blink = lid_overlap(b, fl, d, &c);
    const float half = 0.5f;
    float half_closest;
    expr_deltas(b, &blink_name, &half, 1, d);
    lid_overlap(b, fl, d, &half_closest);
    fprintf(stderr, "    note: half a blink: lids come within %.3f r of the eye's centre\n", half_closest);
    fprintf(stderr,
            "    note: lips at rest %.2f mm apart, worst overlap %.2f mm; lids worst %.2f mm, blink gap %.2f mm, closest %.3f r (rest %.3f r)\n",
            -rest * 1000, worst_lip * 1000, worst_lid * 1000, -blink * 1000, closest, rest_closest);
    KLY_EXPECT(worst_lip <= 0.0002f);
    KLY_EXPECT(worst_lid <= 0.0002f);
    KLY_EXPECT(blink > -0.0012f);
    KLY_EXPECT(closest > 1.0f);
    kly_free(fl);
    kly_free(d);
    kly_free(d2);
}

/* Every pair of lip shapes and of one eye's lid shapes, at full, half
 * and uneven weights: with the combination correctives the lips never
 * cross, nor the lids, and no lid comes nearer the eye's centre than it
 * is at rest (without them: how many pairs did). */
KLY_TEST(character_expressions_every_pair) {
    const CharBase *b = (const CharBase *)shared_base();
    uint16_t *fl = vertex_flags(b);
    KlyVec3 *d = kly_alloc(sizeof(KlyVec3) * b->nv);
    static const float ws[][2] = { { 1, 1 }, { 0.5f, 0.5f }, { 1, 0.5f }, { 0.5f, 1 }, { 0.25f, 0.75f }, { 0.75f, 0.75f } };
    memset(d, 0, sizeof(KlyVec3) * b->nv);
    float rest_closest;
    lid_overlap(b, fl, d, &rest_closest);
    float lip_rest = lip_overlap(b, fl, d);
    uint32_t pairs = 0, bad_sum = 0, bad = 0, correctives = 0, cross = 0, cross_bad_sum = 0, cross_bad = 0;
    float worst_lip = -1, worst_lid = -1, closest = 1e9f, worst_lip_sum = -1, worst_lid_sum = -1, closest_sum = 1e9f;
    uint32_t lid_corr = 0;
    for (uint32_t t = 0; t < b->nt; ++t) {
        correctives += b->targets[t].kind == TK_CORRECTIVE && b->targets[t].drv_n == 2;
        lid_corr += b->targets[t].kind == TK_CORRECTIVE && b->targets[t].drv_n == 2 && b->targets[t].drv[0] < 14;
    }
    for (int a = 0; a < KLY_CHAR_EXPRESSION_COUNT; ++a)
        for (int c = a + 1; c < KLY_CHAR_EXPRESSION_COUNT; ++c) {
            const char *n[2] = { kly_char_expression_name((uint32_t)a), kly_char_expression_name((uint32_t)c) };
            bool lid_a = a <= 6, lid_c = c <= 6; /* the left eye's lid shapes */
            bool lip_a = (a >= 14 && a <= 40) || a == 46 || a == 51, lip_c = (c >= 14 && c <= 40) || c == 46 || c == 51;
            /* across regions: the brows, cheeks and sneer with the lids, the
             * cheeks and sneer with the lips */
            bool lid_reach_c = (c >= 41 && c <= 45) || (c >= 47 && c <= 50), lip_reach_c = c >= 47 && c <= 50;
            bool across = (lid_a && lid_reach_c) || (lip_a && lip_reach_c);
            if (!(lid_a && lid_c) && !(lip_a && lip_c) && !across) continue;
            /* mouthClose is defined on an open jaw (ARKit): with jawOpen only */
            if ((a == 18 || c == 18) && a != 17 && c != 17) continue;
            pairs++;
            bool any_sum = false, any = false;
            for (size_t k = 0; k < KLY_ARRAY_COUNT(ws); ++k) {
                /* ARKit's mouthClose closes the lips over an open jaw: never more than jawOpen */
                if (a == 17 && c == 18 && ws[k][1] > ws[k][0]) continue;
                for (int lin = 0; lin < 2; ++lin) {
                    expr_deltas_ex(b, n, ws[k], 2, d, lin == 1);
                    float o, cl = 1e9f;
                    if (lid_a) o = lid_overlap(b, fl, d, &cl);
                    else o = lip_overlap(b, fl, d);
                    bool crossed = o > 0.0002f || cl < fminf(rest_closest, 1.0f) - 1e-3f;
                    if (lin) {
                        any_sum |= crossed;
                        if (lid_a) worst_lid_sum = fmaxf(worst_lid_sum, o), closest_sum = fminf(closest_sum, cl);
                        else worst_lip_sum = fmaxf(worst_lip_sum, o);
                    } else {
                        if (crossed)
                            fprintf(stderr, "    %s at %.2f + %s at %.2f: through by %.2f mm, lid at %.3f r\n", n[0], (double)ws[k][0], n[1],
                                    (double)ws[k][1], (double)o * 1e3, (double)cl);
                        any |= crossed;
                        if (lid_a) worst_lid = fmaxf(worst_lid, o), closest = fminf(closest, cl);
                        else worst_lip = fmaxf(worst_lip, o);
                    }
                }
            }
            bad_sum += any_sum, bad += any;
            cross += across, cross_bad_sum += across && any_sum, cross_bad += across && any;
            if (across && any_sum) fprintf(stderr, "    note: across regions, summed alone %s + %s cross\n", n[0], n[1]);
        }
    fprintf(stderr,
            "    note: %u pairs at %u weightings (%u pair correctives, %u of the lids): summed alone %u pairs cross (lips %.2f mm, lids %.2f mm, "
            "closest %.3f r); with the correctives %u (lips %.2f mm, lids %.2f mm, closest %.3f r; rest %.3f r, lips %.2f mm apart)\n",
            pairs, (unsigned)KLY_ARRAY_COUNT(ws), correctives, lid_corr, bad_sum, (double)worst_lip_sum * 1e3, (double)worst_lid_sum * 1e3,
            (double)closest_sum, bad, (double)worst_lip * 1e3, (double)worst_lid * 1e3, (double)closest, (double)rest_closest,
            (double)-lip_rest * 1e3);
    fprintf(stderr, "    note: of them %u pairs across regions (brows, cheeks, sneer with the lids; cheeks, sneer with the lips): %u cross summed alone, %u with the correctives\n",
            cross, cross_bad_sum, cross_bad);
    KLY_EXPECT(bad_sum > 0);
    KLY_EXPECT_EQ_INT(bad, 0);
    kly_free(fl);
    kly_free(d);
}

/* ---- pairs between their nodes ----
 * The expressions and every corrective they drive, summed for a few
 * shapes at given weights, over only the targets those shapes drive and
 * only the lip and lid vertices the overlap measures read (the same
 * values as expr_deltas and lip_overlap / lid_overlap, much faster). */
typedef struct ShapeSum {
    const CharBase *b;
    const uint16_t *fl;
    U32Vec lips, lids; /* the vertices lip_overlap and lid_overlap read */
    KlyVec3 *d;        /* dense, zero outside the last sum's supports */
    U32Vec touched;
    uint8_t *mark;
} ShapeSum;

static void shape_sum_init(ShapeSum *s, const CharBase *b, const uint16_t *fl) {
    memset(s, 0, sizeof *s);
    s->b = b, s->fl = fl;
    s->d = kly_calloc(b->nv, sizeof(KlyVec3));
    s->mark = kly_calloc(b->nv, 1);
    for (uint32_t v = 0; v < b->nv; ++v) {
        bool lu = (fl[v] & FL_LIP_UPPER) && !(fl[v] & FL_LIP_LOWER), ll = (fl[v] & FL_LIP_LOWER) && !(fl[v] & FL_LIP_UPPER);
        bool du = (fl[v] & FL_LID_UPPER) && !(fl[v] & FL_LID_LOWER), dl = (fl[v] & FL_LID_LOWER) && !(fl[v] & FL_LID_UPPER);
        if (lu || ll) kly_vec_push(&s->lips, v);
        if ((du || dl) && b->v0[v].x > 0) kly_vec_push(&s->lids, v);
    }
}

static void shape_sum_free(ShapeSum *s) {
    kly_free(s->d);
    kly_free(s->mark);
    kly_vec_free(&s->lips);
    kly_vec_free(&s->lids);
    kly_vec_free(&s->touched);
}

/* The weight a target takes for expressions e[0..n) at weights w (0: not
 * driven by them; correctives through their hats, as the mesh drives them). */
static float shape_target_weight(const CharTarget *tg, const int *e, const float *w, int n, bool linear) {
    if (tg->kind == TK_EXPRESSION) {
        int32_t x = kly_char_expression_find(tg->name);
        float s = 0;
        for (int k = 0; k < n; ++k) s += x == e[k] ? w[k] : 0.0f;
        return s;
    }
    if (tg->kind != TK_CORRECTIVE || linear) return 0;
    float wt = 1;
    for (uint32_t k = 0; k < tg->drv_n; ++k) {
        float x = 0;
        for (int q = 0; q < n; ++q) x += tg->drv[k] == e[q] ? w[q] : 0.0f;
        x = x < 0 ? 0 : x > 1 ? 1 : x;
        float lo = tg->drv_lo[k], pk = tg->drv_peak[k], hi = tg->drv_hi[k] > 0 ? tg->drv_hi[k] : 1.0f;
        if (pk != 0) x = x <= lo || x >= hi ? 0 : x < pk ? (x - lo) / (pk - lo) : (hi - x) / (hi - pk);
        wt *= x;
    }
    return wt;
}

/* The targets expressions e[0..n) can drive (expressions themselves and the
 * correctives whose drivers are all among them). */
static void shape_targets(const CharBase *b, const int *e, int n, U32Vec *out) {
    kly_vec_clear(out);
    for (uint32_t t = 0; t < b->nt; ++t) {
        const CharTarget *tg = &b->targets[t];
        bool in = false;
        if (tg->kind == TK_EXPRESSION) {
            int32_t x = kly_char_expression_find(tg->name);
            for (int k = 0; k < n; ++k) in = in || x == e[k];
        } else if (tg->kind == TK_CORRECTIVE) {
            in = tg->drv_n > 0;
            for (uint32_t k = 0; k < tg->drv_n; ++k) {
                bool found = false;
                for (int q = 0; q < n; ++q) found = found || tg->drv[k] == e[q];
                in = in && found;
            }
        }
        if (in) kly_vec_push(out, t);
    }
}

static void shape_sum(ShapeSum *s, const U32Vec *targets, const int *e, const float *w, int n, bool linear) {
    const CharBase *b = s->b;
    for (uint32_t i = 0; i < s->touched.len; ++i) s->d[s->touched.data[i]] = kly_v3(0, 0, 0), s->mark[s->touched.data[i]] = 0;
    kly_vec_clear(&s->touched);
    for (uint32_t i = 0; i < targets->len; ++i) {
        const CharTarget *tg = &b->targets[targets->data[i]];
        float wt = shape_target_weight(tg, e, w, n, linear);
        if (wt == 0) continue;
        for (uint32_t k = 0; k < tg->count; ++k) {
            uint32_t v = b->t_idx.data[tg->first + k];
            if (!s->mark[v]) {
                s->mark[v] = 1;
                kly_vec_push(&s->touched, v);
            }
            s->d[v] = kly_v3_add(s->d[v], kly_v3_scale(b->t_d.data[tg->first + k], wt));
        }
    }
}

/* lip_overlap of the sum (the same value). */
static float shape_lip_overlap(const ShapeSum *s) { return lip_overlap(s->b, s->fl, s->d); }

/* lid_overlap over the left eye's lid vertices only (the same values). */
static float shape_lid_overlap(const ShapeSum *s, float *closest) {
    const CharBase *b = s->b;
    const CharBody *bd = &b->body0;
    KlyVec3 e = bd->joint[J_EYE_L];
    float r = bd->eye_radius;
    enum { NB = 24 };
    float lo_max[NB], up_min[NB];
    for (int i = 0; i < NB; ++i) lo_max[i] = -1e9f, up_min[i] = 1e9f;
    *closest = 1e9f;
    for (uint32_t i = 0; i < s->lids.len; ++i) {
        uint32_t v = s->lids.data[i];
        bool up = (s->fl[v] & FL_LID_UPPER) != 0;
        KlyVec3 p = kly_v3_add(b->v0[v], s->d[v]), q = kly_v3_sub(p, e);
        if (kly_v3_len(kly_v3_sub(b->v0[v], e)) > 1.6f * r || q.z < 0) continue;
        *closest = fminf(*closest, kly_v3_len(q) / r);
        if (fabsf(q.x) > 0.75f * r) continue;
        int bin = (int)floorf((q.x / r + 0.75f) / 1.5f * NB);
        if (bin < 0 || bin >= NB) continue;
        if (up) up_min[bin] = fminf(up_min[bin], p.y);
        else lo_max[bin] = fmaxf(lo_max[bin], p.y);
    }
    float worst = -1e9f;
    for (int i = 0; i < NB; ++i)
        if (up_min[i] < 1e8f && lo_max[i] > -1e8f) worst = fmaxf(worst, lo_max[i] - up_min[i]);
    return worst;
}

/* Every pair character_expressions_every_pair tests, on a dense grid of
 * weights (tenths of both, mouthClose never above jawOpen): with the
 * correctives no lid pair crosses between its nodes or sinks into the
 * eyeball (their nodes cover the quarter lattice, eighths where the lids'
 * turns bend away from it), and no lip pair crosses either, those that
 * shift the mouth sideways (the jaw's and the mouth's sideways shapes, the
 * smile's corners with a funnel, pucker or stretch) included: the guard
 * compares the seams as continuous curves, so its correction follows the
 * shift instead of jumping as a vertex crosses from one column of x to
 * the next (lip_overlap measures the same way: with the column guard 59
 * pairs crossed between their nodes, by up to 1.1 mm). */
KLY_TEST_SLOW(character_expressions_pairs_between_nodes) {
    const CharBase *b = (const CharBase *)shared_base();
    uint16_t *fl = vertex_flags(b);
    ShapeSum s;
    shape_sum_init(&s, b, fl);
    float rest_closest;
    shape_lid_overlap(&s, &rest_closest);
    U32Vec targets = { 0 };
    uint32_t pairs = 0, bad = 0, bad_sum = 0, points = 0, bad_lid = 0, bad_lid_sum = 0;
    float worst_lip = -1, worst_lid = -1, closest = 1e9f;
    for (int a = 0; a < KLY_CHAR_EXPRESSION_COUNT; ++a)
        for (int c = a + 1; c < KLY_CHAR_EXPRESSION_COUNT; ++c) {
            bool lid_a = a <= 6, lid_c = c <= 6;
            bool lip_a = (a >= 14 && a <= 40) || a == 46 || a == 51, lip_c = (c >= 14 && c <= 40) || c == 46 || c == 51;
            bool lid_reach_c = (c >= 41 && c <= 45) || (c >= 47 && c <= 50), lip_reach_c = c >= 47 && c <= 50;
            bool across = (lid_a && lid_reach_c) || (lip_a && lip_reach_c);
            if (!(lid_a && lid_c) && !(lip_a && lip_c) && !across) continue;
            if ((a == 18 || c == 18) && a != 17 && c != 17) continue;
            pairs++;
            int e[2] = { a, c };
            shape_targets(b, e, 2, &targets);
            bool any = false, any_sum = false;
            for (int i = 1; i <= 10; ++i)
                for (int j = 1; j <= 10; ++j) {
                    float w[2] = { 0.1f * (float)i, 0.1f * (float)j };
                    if (a == 17 && c == 18 && w[1] > w[0]) continue;
                    for (int lin = 0; lin < 2; ++lin) {
                        shape_sum(&s, &targets, e, w, 2, lin == 1);
                        float o, cl = 1e9f;
                        if (lid_a) o = shape_lid_overlap(&s, &cl);
                        else o = shape_lip_overlap(&s);
                        bool crossed = o > 0.0002f || cl < fminf(rest_closest, 1.0f) - 1e-3f;
                        if (lin) {
                            any_sum |= crossed;
                            continue;
                        }
                        points++;
                        if (crossed && !any)
                            fprintf(stderr, "    %s at %.1f + %s at %.1f: through by %.2f mm, lid at %.3f r\n", kly_char_expression_name((uint32_t)a),
                                    (double)w[0], kly_char_expression_name((uint32_t)c), (double)w[1], (double)o * 1e3, (double)cl);
                        any |= crossed;
                        if (lid_a) worst_lid = fmaxf(worst_lid, o), closest = fminf(closest, cl);
                        else worst_lip = fmaxf(worst_lip, o);
                    }
                }
            bad += any, bad_sum += any_sum;
            if (lid_a) bad_lid += any, bad_lid_sum += any_sum;
        }
    fprintf(stderr,
            "    note: %u pairs on a 10x10 grid of weights (%u points): summed alone %u pairs cross; with the correctives %u (lips %.2f mm, "
            "lids %.2f mm, closest %.3f r; rest %.3f r); of the lids' pairs %u cross summed alone, %u with the correctives\n",
            pairs, points, bad_sum, bad, (double)worst_lip * 1e3, (double)worst_lid * 1e3, (double)closest, (double)rest_closest, bad_lid_sum,
            bad_lid);
    KLY_EXPECT(bad_lid_sum > 0);
    KLY_EXPECT_EQ_INT(bad_lid, 0);
    KLY_EXPECT_EQ_INT(bad, 0);
    KLY_EXPECT(worst_lip <= 0.0002f);
    kly_vec_free(&targets);
    shape_sum_free(&s);
    kly_free(fl);
}

/* How far apart the lips are: the widest opening of the seam over the
 * middle of the mouth (the upper lip's lowest point less the lower lip's
 * highest within 2.5 mm; < 0 where they press into each other). */
static float shape_lip_gap(const ShapeSum *s) {
    const CharBase *b = s->b;
    const CharBody *bd = &b->body0;
    float half = 0.6f * (bd->land[L_MOUTH_L].x - bd->land[L_MOUTH].x);
    enum { NB = 400 };
    float up[NB], lo[NB], widest = -1e9f;
    for (int i = 0; i < NB; ++i) up[i] = 1e9f, lo[i] = -1e9f;
    for (uint32_t i = 0; i < s->lips.len; ++i) {
        uint32_t v = s->lips.data[i];
        KlyVec3 p = kly_v3_add(b->v0[v], s->d[v]);
        int c = (int)floorf((p.x + 0.05f) / 0.00025f);
        if (c < 0 || c >= NB) continue;
        if (s->fl[v] & FL_LIP_UPPER) up[c] = fminf(up[c], p.y);
        else lo[c] = fmaxf(lo[c], p.y);
    }
    /* the seam between filled columns interpolated, as the overlap reads it */
    for (int side = 0; side < 2; ++side) {
        float *env = side ? lo : up;
        int last = -1;
        for (int i = 0; i < NB; ++i) {
            if (side ? env[i] < -1e8f : env[i] > 1e8f) continue;
            if (last >= 0)
                for (int k = last + 1; k < i; ++k) env[k] = env[last] + (env[i] - env[last]) * (float)(k - last) / (float)(i - last);
            last = i;
        }
    }
    /* over 2.5 mm of the seam either side (a column of its own may only see
     * the lip above or below it) */
    for (int c = 0; c < NB; ++c) {
        float x = -0.05f + ((float)c + 0.5f) * 0.00025f, u = 1e9f, l = -1e9f;
        if (fabsf(x - bd->land[L_MOUTH].x) > half || up[c] > 1e8f || lo[c] < -1e8f) continue;
        for (int k = c - 10; k <= c + 10; ++k)
            if (k >= 0 && k < NB) u = fminf(u, up[k]), l = fmaxf(l, lo[k]);
        widest = fmaxf(widest, u - l);
    }
    return widest;
}

/* ARKit's mouthClose closes the lips over an open jaw (never more than
 * jawOpen). With the other lip shapes on top (funnel, pucker, rolls,
 * presses, shrugs) the lips never cross, and a close at the jaw's weight
 * leaves the mouth no more open than the other shape does on a closed jaw. */
KLY_TEST(character_expressions_mouth_close_with_others) {
    const CharBase *b = (const CharBase *)shared_base();
    uint16_t *fl = vertex_flags(b);
    ShapeSum s;
    shape_sum_init(&s, b, fl);
    float rest_gap = shape_lip_gap(&s);
    U32Vec targets = { 0 };
    {
        /* the jaw open, and closed over by mouthClose */
        int e2[2] = { 17, 18 };
        float w2[2] = { 1.0f, 0.0f };
        shape_targets(b, e2, 2, &targets);
        shape_sum(&s, &targets, e2, w2, 2, false);
        float open = shape_lip_gap(&s);
        w2[1] = 1.0f;
        shape_sum(&s, &targets, e2, w2, 2, false);
        float sealed = shape_lip_gap(&s);
        fprintf(stderr, "    note: the seam's widest gap: at rest %.2f mm, jawOpen %.2f mm, with mouthClose %.2f mm\n", (double)rest_gap * 1e3,
                (double)open * 1e3, (double)sealed * 1e3);
    }
    /* every lip shape but those that open the lips themselves (mouthLowerDown, mouthUpperUp), the jaw's own and tongueOut */
    static const int others[] = { 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 46 };
    float worst_cross = -1, worst_open = -1, worst_cross_sum = -1, worst_open_sum = -1;
    uint32_t points = 0, bad = 0, bad_sum = 0;
    for (size_t k = 0; k < KLY_ARRAY_COUNT(others); ++k) {
        int e[3] = { 17, 18, others[k] };
        shape_targets(b, e, 3, &targets);
        for (int i = 1; i <= 10; ++i)
            for (int j = 0; j <= i; ++j)
                for (int q = 1; q <= 10; ++q) {
                    float w[3] = { 0.1f * (float)i, 0.1f * (float)j, 0.1f * (float)q };
                    for (int lin = 0; lin < 2; ++lin) {
                        shape_sum(&s, &targets, e, w, 3, lin == 1);
                        float cross = shape_lip_overlap(&s), open = -1e9f;
                        if (j == i) {
                            /* sealed over the jaw: no wider than the shape alone on a closed jaw */
                            float wx = w[2];
                            shape_sum(&s, &targets, e + 2, &wx, 1, lin == 1);
                            float alone = fmaxf(shape_lip_gap(&s), rest_gap);
                            shape_sum(&s, &targets, e, w, 3, lin == 1);
                            open = shape_lip_gap(&s) - alone;
                        }
                        bool wrong = cross > 0.0002f || open > 0.0005f;
                        if (lin) {
                            bad_sum += wrong;
                            worst_cross_sum = fmaxf(worst_cross_sum, cross), worst_open_sum = fmaxf(worst_open_sum, open);
                            continue;
                        }
                        points++;
                        if (wrong && bad < 12)
                            fprintf(stderr, "    jawOpen %.1f, mouthClose %.1f, %s %.1f: lips through by %.2f mm, open %.2f mm too wide\n",
                                    (double)w[0], (double)w[1], kly_char_expression_name((uint32_t)e[2]), (double)w[2], (double)cross * 1e3,
                                    (double)open * 1e3);
                        bad += wrong;
                        worst_cross = fmaxf(worst_cross, cross), worst_open = fmaxf(worst_open, open);
                    }
                }
    }
    fprintf(stderr,
            "    note: jawOpen + mouthClose (at most jawOpen) + one of %u other lip shapes, %u weightings: summed alone %u wrong (lips through "
            "%.2f mm, sealed mouth %.2f mm too open); with the correctives %u (%.2f mm, %.2f mm; lips at rest %.2f mm apart)\n",
            (unsigned)KLY_ARRAY_COUNT(others), points, bad_sum, (double)worst_cross_sum * 1e3, (double)worst_open_sum * 1e3, bad,
            (double)worst_cross * 1e3, (double)worst_open * 1e3, (double)rest_gap * 1e3);
    KLY_EXPECT(bad_sum > 0);
    KLY_EXPECT_EQ_INT(bad, 0);
    kly_vec_free(&targets);
    shape_sum_free(&s);
    kly_free(fl);
}

/* The action units' masks fall off smoothly everywhere: the shapes made
 * of one unit's mask times a fixed move (the brows, the cheek raiser, the
 * nose wrinkler, the cheek blow) change across no edge of the head's skin
 * by more than the mask's smooth bump allows over that edge (its steepest
 * slope, 1.54 per unit radius, plus a little), away from the labels that
 * gate a unit off (lids, sockets, lips, the mouth's interior). Where the
 * skin between goes round a gap or fold, the distance along the skin
 * takes over from the straight one gradually, not at a threshold. Masks
 * stay sparse (each shape's support a small part of the head) and the
 * symmetric ones symmetric (character_expressions_facs). */
KLY_TEST(character_expression_masks_are_smooth) {
    const CharBase *b = (const CharBase *)shared_base();
    uint16_t *fl = vertex_flags(b);
    uint8_t *head = kly_calloc(b->nv, 1);
    uint32_t head_n = 0;
    for (uint32_t f = 0; f < b->nf; ++f)
        if (b->ftag[f].part == G_HEAD)
            for (int k = 0; k < 4; ++k) head[b->quads[4 * f + k]] = 1;
    for (uint32_t v = 0; v < b->nv; ++v) head_n += head[v];
    /* the shapes, their unit's radius along its widest axis (m) */
    static const struct { const char *name; float radius; } shapes[] = {
        { "browInnerUp", 0.020f }, { "browOuterUpLeft", 0.022f }, { "browDownLeft", 0.020f },
        { "cheekSquintLeft", 0.020f }, { "noseSneerLeft", 0.014f }, { "cheekPuff", 0.030f },
    };
    KlyVec3 *d = kly_alloc(sizeof(KlyVec3) * b->nv);
    float worst = 0;
    const char *worst_name = "";
    uint32_t widest = 0;
    for (size_t s = 0; s < KLY_ARRAY_COUNT(shapes); ++s) {
        const CharTarget *t = expr_target(b, shapes[s].name);
        KLY_REQUIRE(t != NULL);
        memset(d, 0, sizeof(KlyVec3) * b->nv);
        float top = 0;
        for (uint32_t i = 0; i < t->count; ++i) {
            d[b->t_idx.data[t->first + i]] = b->t_d.data[t->first + i];
            top = fmaxf(top, kly_v3_len(b->t_d.data[t->first + i]));
        }
        KLY_REQUIRE(top > 0);
        widest = t->count > widest ? t->count : widest;
        const uint16_t gated = FL_LID_UPPER | FL_LID_LOWER | FL_EYE_SOCKET | FL_LIP_UPPER | FL_LIP_LOWER | FL_MOUTH_IN | FL_LIP_INNER;
        float slope = 0;
        for (uint32_t f = 0; f < b->nf; ++f)
            for (int k = 0; k < 4; ++k) {
                uint32_t u = b->quads[4 * f + k], v = b->quads[4 * f + (k + 1) % 4];
                if (!head[u] || !head[v] || (fl[u] & gated) || (fl[v] & gated)) continue;
                float len = kly_v3_dist(b->v0[u], b->v0[v]);
                if (len < 1e-5f) continue;
                float jump = fabsf(kly_v3_len(d[u]) - kly_v3_len(d[v])) / top;
                slope = fmaxf(slope, jump / (len / shapes[s].radius));
            }
        fprintf(stderr, "    note: %s: %u vertices, steepest falloff %.2f per unit radius\n", shapes[s].name, t->count, (double)slope);
        if (slope > worst) worst = slope, worst_name = shapes[s].name;
    }
    fprintf(stderr, "    note: action-unit masks: steepest falloff %.2f per unit radius (%s; the bump's own 1.54), widest support %u of %u head vertices\n",
            (double)worst, worst_name, widest, head_n);
    KLY_EXPECT(worst < 2.0f);
    KLY_EXPECT(widest < head_n / 6);
    kly_free(d);
    kly_free(head);
    kly_free(fl);
}

KLY_TEST(character_expressions_move_the_face) {
    KlyCharBaker *bk = kly_char_baker_create(shared_base());
    KlyCharBakeOptions o = bake_opts(false);
    KlyCharacter c;
    kly_char_init(&c);
    kly_char_baker_update(bk, &c, &o);
    const KlyCharBake *r = kly_char_baker_result(bk);
    float *w = kly_calloc(r->morph_count, sizeof(float));
    KlyVec3 *p = kly_alloc(sizeof(KlyVec3) * r->vertex_count);
    /* jawOpen lowers the chin and the lower teeth */
    int32_t jaw = kly_char_bake_find_morph(r, "jawOpen"), teeth = kly_char_bake_find_material(r, "teeth");
    KLY_REQUIRE(jaw >= 0 && teeth >= 0);
    w[jaw] = 1;
    kly_char_bake_apply_morphs(r, w, p);
    KlyVec3 chin = r->joints_desc[J_JAW].position;
    float lowest_before = 1e9f, lowest_after = 1e9f;
    for (uint32_t s = 0; s < r->submesh_count; ++s)
        if ((int32_t)r->submeshes[s].material == teeth)
            for (uint32_t i = r->submeshes[s].first_index; i < r->submeshes[s].first_index + r->submeshes[s].index_count; ++i) {
                lowest_before = fminf(lowest_before, r->positions[r->indices[i]].y);
                lowest_after = fminf(lowest_after, p[r->indices[i]].y);
            }
    KLY_EXPECT(lowest_after < lowest_before - 0.004f);
    KLY_UNUSED(chin);
    /* blink closes the left lids only; every expression's right side mirrors its left */
    w[jaw] = 0;
    int32_t bl = kly_char_bake_find_morph(r, "eyeBlinkLeft"), br = kly_char_bake_find_morph(r, "eyeBlinkRight");
    KLY_REQUIRE(bl >= 0 && br >= 0);
    float maxl = 0, maxr = 0;
    for (uint32_t k = 0; k < r->morphs[bl].count; ++k) {
        KlyVec3 v = r->positions[r->morphs[bl].indices[k]], d = r->morphs[bl].positions[k];
        if (v.x > 0) maxl = fmaxf(maxl, -d.y);
        else maxr = fmaxf(maxr, kly_v3_len(d));
    }
    KLY_EXPECT(maxl > 0.006f && maxr < 1e-5f);
    KLY_EXPECT(r->morphs[bl].count == r->morphs[br].count);
    kly_free(w);
    kly_free(p);
    kly_char_fini(&c);
    kly_char_baker_destroy(bk);
}

/* Live morphs: shape targets leave the rest mesh and come back as weights. */
KLY_TEST(character_live_shape_morphs) {
    KlyCharBaker *a = kly_char_baker_create(shared_base()), *b = kly_char_baker_create(shared_base());
    KlyCharBakeOptions o = bake_opts(false);
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_BALD;
    c.shape.nose_width = 0.8f;
    c.shape.fat = 0.7f;
    kly_char_baker_update(a, &c, &o);
    c.live_morphs = true;
    kly_char_baker_update(b, &c, &o);
    const KlyCharBake *ra = kly_char_baker_result(a), *rb = kly_char_baker_result(b);
    int32_t nose = kly_char_bake_find_morph(rb, "nose_width+");
    KLY_REQUIRE(nose >= 0);
    KLY_EXPECT_NEAR(rb->morphs[nose].weight, 0.8, 1e-6);
    KLY_EXPECT(kly_char_bake_find_morph(rb, "height+") < 0 && kly_char_bake_find_morph(rb, "leg_length+") < 0);
    /* applying the live weights reproduces the baked rest mesh */
    KLY_EXPECT_EQ_INT(ra->vertex_count, rb->vertex_count);
    KlyVec3 *p = kly_alloc(sizeof(KlyVec3) * rb->vertex_count);
    kly_char_bake_apply_morphs(rb, NULL, p);
    float worst = 0;
    for (uint32_t v = 0; v < rb->vertex_count; ++v) worst = fmaxf(worst, kly_v3_dist(p[v], ra->positions[v]));
    KLY_EXPECT(worst < 0.002f);
    kly_free(p);
    kly_char_fini(&c);
    kly_char_baker_destroy(a);
    kly_char_baker_destroy(b);
}


/* A bake fits the character's height by the top of the head, the head
 * joint's tip: a function of the skeleton. Live shapes are the parameters
 * that move no joint, so none moves the head top and a re-bake's scale
 * never depends on them (no stature to follow): checked over every target
 * that can be live, and the live mesh (the garments in creases re-pushed),
 * the strand rig's rest and the colliders against re-bakes of shapes that
 * change the head (a longer or shorter face, a fuller body). */
KLY_TEST(character_live_shapes_keep_the_stature) {
    const CharBase *base = (const CharBase *)shared_base();
    uint32_t live = 0, movers = 0;
    for (uint32_t t = 0; t < base->nt + base->nt_anatomy; ++t) {
        const CharTarget *tg = &base->targets[t];
        bool can = tg->kind == TK_ANATOMY_CHEST || tg->kind == TK_ANATOMY_SHAPE;
        if (tg->kind == TK_SHAPE && tg->param >= 0 && tg->param < SP_SHAPE_COUNT) {
            uint32_t fl = kly_char_param_info((uint32_t)tg->param)->flags;
            can = (fl & KLY_CHAR_PARAM_MORPH) && !(fl & KLY_CHAR_PARAM_SKELETAL);
        }
        if (!can) continue;
        live++;
        movers += tg->dl[L_HEAD_TOP].x != 0 || tg->dl[L_HEAD_TOP].y != 0 || tg->dl[L_HEAD_TOP].z != 0;
        for (int j = 0; j < J_COUNT; ++j) movers += tg->dj[j].x != 0 || tg->dj[j].y != 0 || tg->dj[j].z != 0;
    }
    KLY_EXPECT(live > 30);
    KLY_EXPECT_EQ_INT(movers, 0);
    static const float cases[3][3] = { { 1.0f, 0.0f, 0.3f }, { -1.0f, 0.5f, 0.3f }, { 0.6f, 1.0f, 0.8f } }; /* face length, fat, muscle */
    float worst = 0, worst_j = 0, worst_c = 0, worst_other = 0;
    for (int k = 0; k < 3; ++k) {
        KlyCharacter c;
        kly_char_init(&c);
        c.hair.style = KLY_CHAR_HAIR_LONG;
        c.hair.length = 1.0f;
        kly_char_add_garment(&c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.4f, 0.5f, 0.6f));
        kly_char_add_garment(&c, KLY_CHAR_GARMENT_PANTS, kly_v3(0.2f, 0.2f, 0.3f));
        KlyCharBakeOptions o = bake_opts(false);
        KlyCharBaker *lb = kly_char_baker_create(shared_base()), *rb = kly_char_baker_create(shared_base());
        c.live_morphs = true;
        kly_char_baker_update(lb, &c, &o);
        /* the sliders, live: weights only */
        c.shape.face_length = cases[k][0], c.shape.fat = cases[k][1], c.shape.muscle = cases[k][2];
        KLY_EXPECT_EQ_INT(kly_char_baker_update(lb, &c, &o) & ~(uint32_t)KLY_CHAR_DIRTY_CREASES, KLY_CHAR_DIRTY_MORPH_WEIGHTS);
        c.live_morphs = false;
        kly_char_baker_update(rb, &c, &o);
        const KlyCharBake *l = kly_char_baker_result(lb), *r = kly_char_baker_result(rb);
        KLY_REQUIRE(l->vertex_count == r->vertex_count && l->joint_count == r->joint_count && l->collider_count == r->collider_count);
        /* the same scale: the standard skeleton is the re-bake's */
        for (uint32_t j = 0; j < J_COUNT; ++j)
            KLY_EXPECT(kly_v3_dist(l->joints_desc[j].position, r->joints_desc[j].position) < 1e-6f);
        KlyVec3 *p = kly_alloc(sizeof(KlyVec3) * l->vertex_count);
        kly_char_bake_apply_morphs(l, NULL, p);
        float d = 0;
        /* the skin and the garments, and apart from them the other parts
         * (the eyes, teeth and tongue placed again from the displaced
         * landmarks, the hair cap pushed out again with the weight edit,
         * the strands' cards) */
        float dother = 0;
        const char *other_name = "";
        for (uint32_t sm = 0; sm < l->submesh_count; ++sm) {
            const char *mn = l->materials[l->submeshes[sm].material].name;
            bool body = !strcmp(mn, "skin") || !strncmp(mn, "garment.", 8);
            for (uint32_t i = l->submeshes[sm].first_index; i < l->submeshes[sm].first_index + l->submeshes[sm].index_count; ++i) {
                uint32_t v = l->indices[i];
                float dd = kly_v3_dist(p[v], r->positions[v]);
                if (body) d = fmaxf(d, dd);
                else if (dd > dother) dother = dd, other_name = mn;
            }
        }
        /* the strand rig's rest and the colliders, blended as the secondary motion blends them */
        float dj = 0, dc = 0;
        for (uint32_t j = J_COUNT; j < l->joint_count; ++j) {
            KlyVec3 q = l->joints_desc[j].position;
            for (uint32_t m = 0; m < l->morph_count; ++m)
                if (l->morphs[m].joint_deltas) q = kly_v3_add(q, kly_v3_scale(l->morphs[m].joint_deltas[j], l->morphs[m].weight));
            dj = fmaxf(dj, kly_v3_dist(q, r->joints_desc[j].position));
        }
        for (uint32_t ci = 0; ci < l->collider_count; ++ci) {
            KlyVec3 a = l->colliders[ci].a;
            for (uint32_t m = 0; m < l->morph_count; ++m)
                if (l->morphs[m].collider_deltas) a = kly_v3_add(a, kly_v3_scale(l->morphs[m].collider_deltas[ci].a, l->morphs[m].weight));
            dc = fmaxf(dc, kly_v3_dist(a, r->colliders[ci].a));
        }
        fprintf(stderr,
                "    note: live face length %.1f, fat %.1f, muscle %.1f: skin and garments %.2f mm from a re-bake (other parts %.2f, %s), "
                "strand rig %.2f mm, colliders %.2f mm\n",
                (double)cases[k][0], (double)cases[k][1], (double)cases[k][2], (double)d * 1e3, (double)dother * 1e3, other_name,
                (double)dj * 1e3, (double)dc * 1e3);
        worst = fmaxf(worst, d), worst_j = fmaxf(worst_j, dj), worst_c = fmaxf(worst_c, dc);
        worst_other = fmaxf(worst_other, dother);
        kly_free(p);
        kly_char_baker_destroy(lb);
        kly_char_baker_destroy(rb);
        kly_char_fini(&c);
    }
    fprintf(stderr, "    note: %u targets can be live, none moves the head top or a joint; live vs re-bake: skin and garments %.2f mm, other parts %.2f mm, strand rig %.2f mm, colliders %.2f mm\n",
            live, (double)worst * 1e3, (double)worst_other * 1e3, (double)worst_j * 1e3, (double)worst_c * 1e3);
    KLY_EXPECT(worst < 0.002f);
    KLY_EXPECT(worst_other < 0.0005f);
    KLY_EXPECT(worst_j < 0.001f);
    KLY_EXPECT(worst_c < 0.001f);
}

/* The parts placed from the body (eyes, teeth, tongue, glasses, hearing
 * aids) and the hair cap follow live shapes the way a re-bake places them:
 * every live face target at both ends of its range, and a fuller body
 * and face, against re-bakes of the same character. Rigid parts stay
 * rigid (a part's own distances are kept: the eyes, the tongue, glasses
 * and hearing aids only move). */
static float part_rigidity(const KlyCharBake *l, const KlyVec3 *p, const KlyCharBake *r, int32_t mat) {
    /* the largest change of a distance between two of the part's vertices
     * (a few pairs per vertex) */
    float worst = 0;
    for (uint32_t s = 0; s < l->submesh_count; ++s) {
        if ((int32_t)l->submeshes[s].material != mat) continue;
        uint32_t i0 = l->submeshes[s].first_index, n = l->submeshes[s].index_count;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t a = l->indices[i0 + i], b = l->indices[i0 + (i * 7 + 13) % n];
            float d0 = kly_v3_dist(r->positions[a], r->positions[b]), d1 = kly_v3_dist(p[a], p[b]);
            worst = fmaxf(worst, fabsf(d1 - d0));
        }
    }
    return worst;
}

KLY_TEST(character_live_shapes_place_the_parts) {
    static const char *const groups[] = { "teeth", "tongue", "eyes", "hair", "glasses_frame", "hearing_aid" };
    enum { NG = 6 };
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_LONG;
    c.hair.length = 1.0f;
    c.accessories.glasses = KLY_CHAR_GLASSES_ROUND;
    c.accessories.hearing_aids = KLY_CHAR_HEARING_BOTH;
    c.live_morphs = true;
    KlyCharBakeOptions o = bake_opts(false);
    KlyCharBaker *lb = kly_char_baker_create(shared_base());
    kly_char_baker_update(lb, &c, &o);
    float worst[NG] = { 0 }, worst_morph[NG] = { 0 }, worst_rigid = 0;
    double edit_ms = 0;
    const char *worst_morph_case[NG] = { "", "", "", "", "", "" };
    float worst_sum = 0;
    const char *worst_case[NG] = { "", "", "", "", "", "" };
    char names[96][48];
    uint32_t ncase = 0;
    /* every live face shape at both ends, then fuller and leaner bodies and faces */
    for (uint32_t i = 0; i < kly_char_param_count() + 2; ++i) {
        KlyCharacter k;
        kly_char_init(&k);
        kly_char_copy(&k, &c);
        if (i < kly_char_param_count()) {
            const KlyCharParamInfo *pi = kly_char_param_info(i);
            bool face = pi->group >= KLY_CHAR_GROUP_FACE && pi->group <= KLY_CHAR_GROUP_CHEEKS;
            face = face || !strcmp(pi->id, "fat_face");
            if (!face || !(pi->flags & KLY_CHAR_PARAM_MORPH) || (pi->flags & KLY_CHAR_PARAM_SKELETAL)) {
                kly_char_fini(&k);
                continue;
            }
        }
        for (int end = 0; end < 2; ++end) {
            if (i < kly_char_param_count()) {
                const KlyCharParamInfo *pi = kly_char_param_info(i);
                kly_char_set(&k, i, end ? pi->max : pi->min, &o.gates);
                snprintf(names[ncase % 96], sizeof names[0], "%s %s", pi->id, end ? "max" : "min");
            } else {
                bool full = i == kly_char_param_count();
                k.shape.fat = full ? (end ? 1.0f : 0.8f) : 0.0f;
                k.shape.muscle = full ? 0.8f : (end ? 1.0f : 0.0f);
                k.shape.fat_face = full ? 1.0f : -1.0f;
                k.shape.face_length = end ? 0.6f : -0.6f;
                k.shape.cheek_fullness = full ? 1.0f : -1.0f;
                snprintf(names[ncase % 96], sizeof names[0], "%s body and face %d", full ? "fuller" : "leaner", end);
            }
            const char *name = names[ncase % 96];
            ncase++;
            uint64_t t0 = kly_time_ns(); // determinism: test timing only
            KLY_EXPECT_EQ_INT(kly_char_baker_update(lb, &k, &o), KLY_CHAR_DIRTY_MORPH_WEIGHTS | KLY_CHAR_DIRTY_CREASES);
            edit_ms += (double)(kly_time_ns() - t0) / 1e6; // determinism: test timing only
            k.live_morphs = false;
            KlyCharBaker *rb = kly_char_baker_create(shared_base());
            kly_char_baker_update(rb, &k, &o);
            k.live_morphs = true;
            const KlyCharBake *l = kly_char_baker_result(lb), *r = kly_char_baker_result(rb);
            KLY_REQUIRE(l->vertex_count == r->vertex_count);
            KlyVec3 *p = kly_alloc(sizeof(KlyVec3) * l->vertex_count), *pm = kly_alloc(sizeof(KlyVec3) * l->vertex_count);
            kly_char_bake_apply_morphs(l, NULL, p);
            /* the morphs alone (explicit weights: without the weight edit's re-push) */
            float *mw = kly_alloc(sizeof(float) * (l->morph_count + 1));
            for (uint32_t m = 0; m < l->morph_count; ++m) mw[m] = l->morphs[m].weight;
            kly_char_bake_apply_morphs(l, mw, pm);
            kly_free(mw);
            for (int g = 0; g < NG; ++g) {
                int32_t mat = kly_char_bake_find_material(l, groups[g]);
                KLY_REQUIRE(mat >= 0);
                float d = 0, dm = 0;
                for (uint32_t s = 0; s < l->submesh_count; ++s) {
                    if ((int32_t)l->submeshes[s].material != mat) continue;
                    for (uint32_t x = l->submeshes[s].first_index; x < l->submeshes[s].first_index + l->submeshes[s].index_count; ++x) {
                        d = fmaxf(d, kly_v3_dist(p[l->indices[x]], r->positions[l->indices[x]]));
                        dm = fmaxf(dm, kly_v3_dist(pm[l->indices[x]], r->positions[l->indices[x]]));
                    }
                }
                if (d > worst[g]) worst[g] = d, worst_case[g] = name;
                /* one shape at full weight: its morph is the re-bake's;
                 * summed shapes (where pushes in creases don't add up) leave
                 * that to the weight edit's re-push */
                bool single = i < kly_char_param_count();
                if (single && dm > worst_morph[g]) worst_morph[g] = dm, worst_morph_case[g] = name;
                if (!single) worst_sum = fmaxf(worst_sum, dm);
                /* rigid: the eyes, the tongue, glasses and hearing aids keep their shape */
                if (g == 1 || g == 2 || g == 4 || g == 5) worst_rigid = fmaxf(worst_rigid, part_rigidity(l, p, r, mat));
            }
            kly_free(p);
            kly_free(pm);
            kly_char_baker_destroy(rb);
        }
        kly_char_fini(&k);
    }
    for (int g = 0; g < NG; ++g)
        fprintf(stderr, "    note: live vs re-bake over %u cases: %s %.3f mm (worst: %s; one shape's morphs alone %.3f mm, %s)\n", ncase, groups[g],
                (double)worst[g] * 1e3, worst_case[g], (double)worst_morph[g] * 1e3, worst_morph_case[g]);
    fprintf(stderr, "    note: summed shapes, the morphs alone: %.3f mm; a weight edit (the hair cap pushed out again with it) %.2f ms on one thread\n",
            (double)worst_sum * 1e3, edit_ms / (double)ncase);
    fprintf(stderr, "    note: rigid parts' own distances change by at most %.4f mm\n", (double)worst_rigid * 1e3);
    for (int g = 0; g < NG; ++g) KLY_EXPECT(worst[g] <= 0.0005f && worst_morph[g] <= 0.0005f);
    KLY_EXPECT(worst_rigid <= 0.0001f);
    kly_char_baker_destroy(lb);
    kly_char_fini(&c);
}

/* Normals of the skin, welded by position, from the bake's triangles. */
static void welded_skin_normals(const KlyCharBake *r, const KlyVec3 *p, KlyVec3 *out) {
    int32_t skin = kly_char_bake_find_material(r, "skin");
    memset(out, 0, sizeof(KlyVec3) * r->vertex_count);
    for (uint32_t s = 0; s < r->submesh_count; ++s) {
        if ((int32_t)r->submeshes[s].material != skin) continue;
        for (uint32_t i = r->submeshes[s].first_index; i + 2 < r->submeshes[s].first_index + r->submeshes[s].index_count; i += 3) {
            const uint32_t *t = &r->indices[i];
            KlyVec3 n = kly_v3_cross(kly_v3_sub(p[t[1]], p[t[0]]), kly_v3_sub(p[t[2]], p[t[0]]));
            for (int k = 0; k < 3; ++k) out[t[k]] = kly_v3_add(out[t[k]], n);
        }
    }
    /* weld seam copies (same rest position) */
    KlyMap seen = { 0 };
    for (uint32_t v = 0; v < r->vertex_count; ++v) {
        uint64_t key = kly_hash_bytes(&r->positions[v], sizeof(KlyVec3), 5), first;
        if (kly_map_get(&seen, key, &first)) {
            out[first] = kly_v3_add(out[first], out[v]);
            out[v] = kly_v3(0, 0, 0);
        } else {
            kly_map_set(&seen, key, v);
        }
    }
    for (uint32_t v = 0; v < r->vertex_count; ++v) {
        uint64_t key = kly_hash_bytes(&r->positions[v], sizeof(KlyVec3), 5), first = v;
        kly_map_get(&seen, key, &first);
        out[v] = kly_v3_norm(out[first]);
    }
    kly_map_free(&seen);
}

/* Expression normal deltas are those of each body's own surface: on two
 * very different faces the morphed normals follow the morphed shape (the
 * change of the reference normal, against the bake's delta). */
KLY_TEST(character_expression_normals_follow_each_face) {
    float worst_mean = 0;
    for (int k = 0; k < 2; ++k) {
        KlyCharacter c;
        kly_char_init(&c);
        c.hair.style = KLY_CHAR_HAIR_BALD;
        c.shape.face_width = k ? 1.0f : -1.0f;
        c.shape.jaw_width = k ? 1.0f : -1.0f;
        c.shape.fat_face = k ? 1.0f : -1.0f;
        c.shape.face_length = k ? -1.0f : 1.0f;
        KlyCharBaker *bk = kly_char_baker_create(shared_base());
        KlyCharBakeOptions o = bake_opts(false);
        kly_char_baker_update(bk, &c, &o);
        const KlyCharBake *r = kly_char_baker_result(bk);
        int32_t m = kly_char_bake_find_morph(r, "jawOpen");
        KLY_REQUIRE(m >= 0);
        uint32_t nv = r->vertex_count;
        KlyVec3 *p = kly_alloc(sizeof(KlyVec3) * nv), *n0 = kly_alloc(sizeof(KlyVec3) * nv), *n1 = kly_alloc(sizeof(KlyVec3) * nv);
        float *w = kly_calloc(r->morph_count, sizeof(float));
        w[m] = 1.0f;
        kly_char_bake_apply_morphs(r, w, p);
        welded_skin_normals(r, r->positions, n0);
        welded_skin_normals(r, p, n1);
        const KlyCharMorph *mo = &r->morphs[m];
        double err = 0, base = 0;
        uint32_t cnt = 0;
        for (uint32_t i = 0; i < mo->count; ++i) {
            uint32_t v = mo->indices[i];
            KlyVec3 want = kly_v3_sub(n1[v], n0[v]);
            if (kly_v3_len(want) < 0.05f || kly_v3_len(n0[v]) == 0) continue; /* where the shading really changes */
            err += kly_v3_len(kly_v3_sub(mo->normals[i], want));
            base += kly_v3_len(want);
            cnt++;
        }
        float mean = cnt ? (float)(err / base) : 0;
        fprintf(stderr, "    note: face %d: jawOpen normal delta error %.1f%% of the change over %u vertices\n", k, 100.0 * mean, cnt);
        KLY_EXPECT(cnt > 50);
        worst_mean = fmaxf(worst_mean, mean);
        kly_free(p);
        kly_free(n0);
        kly_free(n1);
        kly_free(w);
        kly_char_baker_destroy(bk);
        kly_char_fini(&c);
    }
    KLY_EXPECT(worst_mean < 0.35f);
}

/* The pair correctives carry normal deltas: with a pair at the weights of
 * a corrective's node, the morphed normals over the corrective's vertices
 * are nearer the shape's own (welded) normals with its normal deltas than
 * without them. */
KLY_TEST(character_pair_correctives_reshade) {
    KlyCharBaker *bk = kly_char_baker_create(shared_base());
    KlyCharBakeOptions o = bake_opts(false);
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_BALD;
    kly_char_baker_update(bk, &c, &o);
    const KlyCharBake *r = kly_char_baker_result(bk);
    uint32_t nv = r->vertex_count, tested = 0, with_normals = 0, verts = 0;
    double err_with = 0, err_without = 0;
    KlyVec3 *p = kly_alloc(sizeof(KlyVec3) * nv), *nref = kly_alloc(sizeof(KlyVec3) * nv), *nm = kly_alloc(sizeof(KlyVec3) * nv);
    float *w = kly_calloc(r->morph_count, sizeof(float));
    for (uint32_t m = 0; m < r->morph_count; ++m) {
        const KlyCharMorph *cm = &r->morphs[m];
        if (cm->kind != KLY_CHAR_MORPH_CORRECTIVE || cm->driver_count != 2 || !strpbrk(cm->name, "*&<>~^")) continue;
        bool any_n = false;
        for (uint32_t k = 0; k < cm->count && !any_n; ++k) any_n = kly_v3_len(cm->normals[k]) > 0;
        with_normals += any_n;
        if (cm->count < 40) continue;
        /* the drivers at the node's weights */
        memset(w, 0, sizeof(float) * r->morph_count);
        for (int k = 0; k < 2; ++k) w[cm->drivers[k]] = cm->driver_peak[k] != 0 ? cm->driver_peak[k] : 1.0f;
        kly_char_bake_apply_morphs(r, w, p);
        welded_skin_normals(r, p, nref);
        for (int pass = 0; pass < 2; ++pass) {
            for (uint32_t v = 0; v < nv; ++v) nm[v] = r->normals[v];
            for (uint32_t i = 0; i < r->morph_count; ++i) {
                if (pass && i == m) continue;
                float wi = kly_char_bake_morph_weight(r, w, i);
                if (wi == 0) continue;
                for (uint32_t k = 0; k < r->morphs[i].count; ++k)
                    nm[r->morphs[i].indices[k]] = kly_v3_add(nm[r->morphs[i].indices[k]], kly_v3_scale(r->morphs[i].normals[k], wi));
            }
            double e = 0;
            for (uint32_t k = 0; k < cm->count; ++k) {
                uint32_t v = cm->indices[k];
                if (kly_v3_len(nref[v]) == 0) continue;
                e += kly_v3_len(kly_v3_sub(kly_v3_norm(nm[v]), nref[v]));
                verts += !pass;
            }
            if (pass) err_without += e;
            else err_with += e;
        }
        tested++;
    }
    fprintf(stderr,
            "    note: %u pair correctives carry normal deltas; over %u of them at their nodes (%u vertices) the morphed normals are %.4f "
            "from the shape's own on average with them, %.4f without\n",
            with_normals, tested, verts, err_with / (double)(verts ? verts : 1), err_without / (double)(verts ? verts : 1));
    KLY_EXPECT(with_normals > 50);
    KLY_EXPECT(tested > 10);
    KLY_EXPECT(err_with < err_without);
    kly_free(p);
    kly_free(nref);
    kly_free(nm);
    kly_free(w);
    kly_char_fini(&c);
    kly_char_baker_destroy(bk);
}
/* ---- sculpted hair and the strand rig ---- */

/* The sculpted hair's mass is a field meshed in 3D, not a height field:
 * a short cut's designed front lock rises off the mass and rolls under at
 * its end, so rays out of the scalp under it leave the hair, cross a gap
 * and enter it again (a lock passing over another or over the mass), and
 * the mesh has surfaces facing back down towards the scalp (the lock's
 * underside), which a height field over the scalp can't have. */
KLY_TEST(character_hair_locks_overhang) {
    const CharBase *b = (const CharBase *)shared_base();
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_SHORT;
    c.hair.fringe = 0.8f;
    c.hair.top = 0.6f;
    HairSculpt sc;
    memset(&sc, 0, sizeof sc);
    KLY_REQUIRE(hair_sculpt_build(b, &c.hair, NULL, &sc));
    KLY_REQUIRE(sc.designed.len > 0);
    KlyVec3 hc = b->body0.land[L_HEAD_CENTER], o = kly_v3(hc.x, hc.y - 0.01f, hc.z - 0.01f);
    /* rays from inside the head through the designed locks' rings: count
     * the stretches outside the hair between two inside it */
    uint32_t rays = 0, gapped = 0;
    float widest = 0;
    for (uint32_t k = 0; k < sc.designed.len; ++k) {
        const SculptLock *L = &sc.designed.data[k];
        for (int i = 0; i < L->n; ++i, ++rays) {
            KlyVec3 d = kly_v3_norm(kly_v3_sub(L->P[i], o));
            bool in = true, was_in = false;
            float gap0 = 0;
            for (float t = 0.06f; t < 0.2f; t += 0.0004f) {
                bool now = hair_sculpt_field(&sc, kly_v3_add(o, kly_v3_scale(d, t))) < 0;
                if (in && !now) gap0 = t, was_in = true;
                if (!in && now && was_in && t - gap0 > 0.001f) {
                    gapped++;
                    widest = fmaxf(widest, t - gap0);
                    break;
                }
                in = now;
            }
        }
    }
    /* the mesh's faces turned back towards the scalp */
    uint32_t under = 0, faces = sc.mass.tri.len / 3;
    for (uint32_t t = 0; t < faces; ++t) {
        const KlyVec3 *P = sc.mass.p.data;
        uint32_t a = sc.mass.tri.data[3 * t], bb = sc.mass.tri.data[3 * t + 1], cc = sc.mass.tri.data[3 * t + 2];
        KlyVec3 fn = kly_v3_cross(kly_v3_sub(P[bb], P[a]), kly_v3_sub(P[cc], P[a]));
        KlyVec3 mid = kly_v3_scale(kly_v3_add(P[a], kly_v3_add(P[bb], P[cc])), 1.0f / 3.0f);
        if (kly_v3_len2(fn) > 0 && kly_v3_dot(kly_v3_norm(fn), kly_v3_norm(kly_v3_sub(mid, o))) < -0.3f) under++;
    }
    fprintf(stderr, "    note: short hair: %u of %u rays through its designed locks cross a gap (widest %.1f mm); %u of %u faces turned to the scalp\n",
            gapped, rays, (double)widest * 1e3, under, faces);
    KLY_EXPECT(gapped >= 3);
    KLY_EXPECT(widest > 0.002f);
    KLY_EXPECT(under > 20);
    hair_sculpt_free(&sc);
    kly_char_fini(&c);
}

/* A cut's designed locks are its own (the recipe shapes them: the
 * parting's side mirrors them) and the growth field's streamlines give
 * way to them: the mass's strands over a designed lock run along it. */
KLY_TEST(character_hair_lock_layouts) {
    const CharBase *b = (const CharBase *)shared_base();
    KlyCharacter c;
    kly_char_init(&c);
    static const int styles[3] = { KLY_CHAR_HAIR_SHORT, KLY_CHAR_HAIR_LONG, KLY_CHAR_HAIR_COILY };
    static const uint32_t want[3] = { 3, 2, 0 };
    float hcx = b->body0.land[L_HEAD_CENTER].x;
    for (int k = 0; k < 3; ++k) {
        c.hair.style = styles[k];
        float tip_x[2] = { 0, 0 };
        for (int side = 0; side < 2; ++side) {
            c.hair.part = side ? -0.8f : 0.8f;
            HairSculpt sc;
            memset(&sc, 0, sizeof sc);
            KLY_REQUIRE(hair_sculpt_build(b, &c.hair, NULL, &sc));
            KLY_EXPECT_EQ_INT(sc.designed.len, want[k]);
            if (sc.designed.len) {
                const SculptLock *L = &sc.designed.data[0];
                tip_x[side] = L->P[L->n / 2].x - hcx;
                /* in the mass along its length */
                uint32_t inside = 0;
                for (int i = 0; i < L->n; ++i) inside += hair_sculpt_field(&sc, L->P[i]) < 0;
                KLY_EXPECT(inside * 10 >= (uint32_t)L->n * 9);
                /* the mass's strands over its middle follow it */
                int i = L->n / 3;
                KlyVec3 T = kly_v3_norm(kly_v3_sub(L->P[i + 1], L->P[i - 1]));
                KlyVec3 top = kly_v3_add(L->P[i], kly_v3_scale(L->U[i], L->ht[i]));
                uint32_t near = 0, along = 0;
                for (uint32_t v = 0; v < sc.mass.p.len; ++v) {
                    if (kly_v3_dist(sc.mass.p.data[v], top) > 0.004f) continue;
                    near++;
                    along += fabsf(kly_v3_dot(sc.mass.dir.data[v], T)) > 0.85f;
                }
                fprintf(stderr, "    note: style %d, parting %+.1f: designed lock's middle at x %+.1f mm, %u of %u strands over it along it\n",
                        styles[k], (double)c.hair.part, (double)tip_x[side] * 1e3, along, near);
                KLY_EXPECT(near > 0 && along * 4 >= near * 3);
            }
            hair_sculpt_free(&sc);
        }
        /* (mirrored by the parting's side) */
        if (want[k]) KLY_EXPECT(tip_x[0] * tip_x[1] < 0);
    }
    kly_char_fini(&c);
}

/* What leaves the mass grows out of it: every free lock's first rings are
 * strokes of the mass's field, its sweep starting inside the mass where
 * the two surfaces are one (no crease seam): the sweep's first ring lies
 * inside the field, and its rings up to the join on the field's surface.
 * A ponytail's tail grows out of the hair pulled into it the same way. */
KLY_TEST(character_hair_tips_merge_into_the_mass) {
    const CharBase *b = (const CharBase *)shared_base();
    KlyCharacter c;
    kly_char_init(&c);
    static const int styles[4] = { KLY_CHAR_HAIR_SHORT, KLY_CHAR_HAIR_LONG, KLY_CHAR_HAIR_CURLY, KLY_CHAR_HAIR_PONYTAIL };
    for (int k = 0; k < 4; ++k) {
        c.hair.style = styles[k];
        HairSculpt sc;
        memset(&sc, 0, sizeof sc);
        KLY_REQUIRE(hair_sculpt_build(b, &c.hair, NULL, &sc));
        const SculptLockVec *lists[3] = { &sc.locks, &sc.tips, &sc.hanging };
        uint32_t locks = 0, joined = 0, inside = 0, on = 0, surf = 0, ring_pts = 0;
        for (int l = 0; l < 3; ++l)
            for (uint32_t i = 0; i < lists[l]->len; ++i) {
                const SculptLock *L = &lists[l]->data[i];
                locks++;
                if (L->join <= 0) continue;
                joined++;
                inside += hair_sculpt_field(&sc, L->P[sculpt_lock_first(L)]) < 0;
                /* the sweep's vertices on the joining ring */
                KlyVec3 pts[SCULPT_PTS * SCULPT_SIDES + 2];
                sculpt_lock_points(L, pts);
                int r = L->join - sculpt_lock_first(L);
                /* (on the field's surface or inside the mass: where the
                 * mass covers part of the joining ring the sweep is hidden
                 * there; outside it would be a step) */
                for (int s = 0; s < SCULPT_SIDES; ++s, ++ring_pts) {
                    float fv = hair_sculpt_field(&sc, pts[r * SCULPT_SIDES + s]);
                    on += fv < 0.0015f;
                    surf += fabsf(fv) < 0.0015f;
                }
            }
        if (styles[k] == KLY_CHAR_HAIR_PONYTAIL) {
            KlyVec3 g[HAIR_PTS];
            SculptLock tail[HAIR_TAIL_LOCKS];
            float gs[HAIR_TAIL_LOCKS][SCULPT_PTS];
            KLY_REQUIRE(hair_ponytail_guide(&b->rest0, b->field0, &c.hair, g));
            hair_tail_shapes(g, hair_tail_radius(&c.hair), tail, gs);
            for (int t = 0; t < HAIR_TAIL_LOCKS; ++t, ++locks, ++joined) inside += hair_sculpt_field(&sc, tail[t].P[sculpt_lock_first(&tail[t])]) < 0;
        }
        fprintf(stderr, "    note: style %d: %u of %u free locks join the mass, %u start inside it; of %u joining ring points %u on its surface, %u on it or inside\n",
                styles[k], joined, locks, inside, ring_pts, surf, on);
        KLY_EXPECT(locks > 0 && joined * 10 >= locks * 9);
        KLY_EXPECT(inside * 10 >= joined * 9);
        KLY_EXPECT(on * 10 >= ring_pts * 9);
        hair_sculpt_free(&sc);
    }
    kly_char_fini(&c);
}

/* A full beard's underside is modelled from below: under the chin its
 * mass has faces turned down (rising back to the throat), not a single
 * surface hanging over the neck; and it keeps out of the chest. */
KLY_TEST(character_beard_underside) {
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.facial = KLY_CHAR_FACIAL_FULL_BEARD;
    c.hair.style = KLY_CHAR_HAIR_BALD;
    KlyCharBaker *bk = kly_char_baker_create(shared_base());
    KlyCharBakeOptions o = bake_opts(true);
    kly_char_baker_update(bk, &c, &o);
    const KlyCharBake *b = kly_char_baker_result(bk);
    int32_t lm = kly_char_bake_find_material(b, "hair.locks"), jaw = -1;
    for (uint32_t j = 0; j < b->joint_count; ++j)
        if (!strcmp(b->joints_desc[j].name, "Jaw")) jaw = (int32_t)j;
    KLY_REQUIRE(lm >= 0 && jaw >= 0);
    float chin_y = b->joints_desc[jaw].position.y;
    uint32_t below = 0, down = 0;
    for (uint32_t sm = 0; sm < b->submesh_count; ++sm) {
        if ((int32_t)b->submeshes[sm].material != lm) continue;
        for (uint32_t i = b->submeshes[sm].first_index; i < b->submeshes[sm].first_index + b->submeshes[sm].index_count; ++i) {
            uint32_t v = b->indices[i];
            if (b->positions[v].y > chin_y) continue;
            below++;
            down += b->normals[v].y < -0.6f;
        }
    }
    fprintf(stderr, "    note: full beard: %u of its %u corners below the jaw face down\n", down, below);
    KLY_EXPECT(below > 0 && down * 8 >= below);
    /* (on the template: none of its mass inside the chest) */
    const CharBase *tb = (const CharBase *)shared_base();
    CharAttach a;
    KLY_REQUIRE(attach_facial_locks(tb, KLY_CHAR_FACIAL_FULL_BEARD, &a));
    uint32_t in_chest = 0;
    for (uint32_t i = 0; i < a.p.len; ++i) in_chest += body_sdf(&tb->body0, a.p.data[i], GB(G_TORSO) | GB(G_CHEST)) < -0.0005f;
    KLY_EXPECT_EQ_INT(in_chest, 0);
    attach_free(&a);
    kly_char_baker_destroy(bk);
    kly_char_fini(&c);
}

KLY_TEST(character_hair_sculpted_and_strand_rig) {
    KlyCharBaker *bk = kly_char_baker_create(shared_base()), *fresh = kly_char_baker_create(shared_base());
    KlyCharBakeOptions o = bake_opts(true);
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_LONG;
    c.hair.length = 0.9f;
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.4f, 0.5f, 0.6f));
    kly_char_baker_update(bk, &c, &o);
    const KlyCharBake *r = kly_char_baker_result(bk);
    check_bake(r);
    /* the sculpted hanging locks: closed forms shaded from their
     * vertices' data (no texture, single-sided) */
    int32_t cards = kly_char_bake_find_material(r, "hair.hanging");
    KLY_REQUIRE(cards >= 0);
    const KlyCharMaterial *cm = &r->materials[cards];
    KLY_EXPECT((cm->desc.flags & KLY_RENDER_MATERIAL_HAIR) && !(cm->desc.flags & KLY_RENDER_MATERIAL_DOUBLE_SIDED));
    KLY_EXPECT(cm->texture < 0);
    KLY_REQUIRE(r->colors != NULL);
    /* the rig: strands of chained joints under Head */
    KLY_EXPECT(r->strand_count >= 4);
    KLY_EXPECT_EQ_INT(r->joint_count, J_COUNT + r->strand_count * 4);
    for (uint32_t s = 0; s < r->strand_count; ++s) {
        const KlyCharStrand *st = &r->strands[s];
        KLY_EXPECT_EQ_INT(r->joints_desc[st->first_joint].parent, J_HEAD);
        for (uint32_t k = 1; k < st->joint_count; ++k)
            KLY_EXPECT_EQ_INT(r->joints_desc[st->first_joint + k].parent, (int32_t)(st->first_joint + k - 1));
        /* the strand hangs down from the head and rests outside the colliders */
        const KlyCharJoint *last = &r->joints_desc[st->first_joint + st->joint_count - 1];
        KLY_EXPECT(last->position.y < r->joints_desc[st->first_joint].position.y);
        for (uint32_t k = 0; k < st->joint_count; ++k) {
            KlyVec3 p = r->joints_desc[st->first_joint + k].position;
            for (uint32_t ci = 0; ci < r->collider_count; ++ci) {
                const KlyCharCollider *cc = &r->colliders[ci];
                if (cc->kind != KLY_CHAR_COLLIDER_HAIR || k == 0) continue;
                KlyChainCollider kc = { cc->a, cc->b, cc->ra, cc->rb };
                KLY_EXPECT(kly_chain_collider_distance(&kc, p, NULL) > -0.001f);
            }
        }
    }
    /* hanging lock vertices follow the head where they start and the rig
     * below, never the body; dark under and between the locks, open on them */
    uint32_t card_verts = 0, off_rig = 0, hang_rig = 0, dark = 0, open = 0;
    for (uint32_t s = 0; s < r->submesh_count; ++s) {
        if ((int32_t)r->submeshes[s].material != cards) continue;
        for (uint32_t i = r->submeshes[s].first_index; i < r->submeshes[s].first_index + r->submeshes[s].index_count; ++i) {
            uint32_t v = r->indices[i];
            card_verts++;
            bool rig = false;
            for (int k = 0; k < 4; ++k) {
                if (r->weights[v][k] > 0 && r->joints[v][k] < J_COUNT && r->joints[v][k] != J_HEAD) off_rig++;
                rig = rig || (r->weights[v][k] > 0.5f && r->joints[v][k] >= J_COUNT);
            }
            hang_rig += rig;
            dark += r->colors[v].x < 0.7f;
            open += r->colors[v].x > 0.95f;
        }
    }
    KLY_EXPECT(card_verts > 500 && off_rig == 0 && hang_rig > card_verts / 3);
    KLY_EXPECT(dark > 0 && open > 0);
    /* colliders: head, neck, shoulders, back; the arms and hands; thighs,
     * shins, feet and toes */
    uint32_t hair_c = 0, leg_c = 0, arm_c = 0;
    for (uint32_t ci = 0; ci < r->collider_count; ++ci) {
        hair_c += r->colliders[ci].kind == KLY_CHAR_COLLIDER_HAIR;
        leg_c += r->colliders[ci].kind == KLY_CHAR_COLLIDER_LEG;
        arm_c += r->colliders[ci].kind == KLY_CHAR_COLLIDER_ARM;
        KLY_EXPECT(r->colliders[ci].ra > 0.005f && r->colliders[ci].rb > 0.005f && r->colliders[ci].ra < 0.2f);
    }
    KLY_EXPECT(hair_c >= 4 && leg_c == 8 && arm_c == 6);
    /* the same bytes as a fresh bake */
    kly_char_baker_update(fresh, &c, &o);
    KLY_EXPECT_EQ_U64(kly_char_bake_hash(r), kly_char_bake_hash(kly_char_baker_result(fresh)));
    /* braids stay geometry (tubes) on the rig */
    c.hair.style = KLY_CHAR_HAIR_BRAIDS;
    kly_char_baker_update(bk, &c, &o);
    r = kly_char_baker_result(bk);
    check_bake(r);
    KLY_EXPECT_EQ_INT(r->strand_count, 2);
    KLY_EXPECT(kly_char_bake_find_material(r, "hair.hanging") < 0);
    /* a ponytail: one strand, its tail's locks bundled round it */
    c.hair.style = KLY_CHAR_HAIR_PONYTAIL;
    kly_char_baker_update(bk, &c, &o);
    r = kly_char_baker_result(bk);
    check_bake(r);
    KLY_EXPECT_EQ_INT(r->strand_count, 1);
    KLY_EXPECT(kly_char_bake_find_material(r, "hair.hanging") >= 0);
    /* shell styles: short guides with the cap's outer layer on them (a
     * spring shell); a bun on a guide of its own */
    static const int shells[4] = { KLY_CHAR_HAIR_SHORT, KLY_CHAR_HAIR_CURLY, KLY_CHAR_HAIR_COILY, KLY_CHAR_HAIR_BUN };
    static const char *const shell_names[4] = { "short", "curly", "coily", "bun" };
    for (int k = 0; k < 4; ++k) {
        c.hair.style = shells[k];
        kly_char_baker_update(bk, &c, &o);
        r = kly_char_baker_result(bk);
        check_bake(r);
        int32_t hm = kly_char_bake_find_material(r, "hair");
        uint32_t on_rig = 0, cap = 0;
        for (uint32_t sm = 0; sm < r->submesh_count; ++sm) {
            if ((int32_t)r->submeshes[sm].material != hm) continue;
            for (uint32_t i = r->submeshes[sm].first_index; i < r->submeshes[sm].first_index + r->submeshes[sm].index_count; ++i) {
                uint32_t v = r->indices[i];
                bool rig = false;
                for (int q = 0; q < 4; ++q) rig = rig || (r->weights[v][q] > 0 && r->joints[v][q] >= J_COUNT);
                on_rig += rig;
                cap++;
            }
        }
        fprintf(stderr, "    note: %s hair: %u strands, %.0f%% of the cap's corners on them\n", shell_names[k], r->strand_count,
                cap ? 100.0 * on_rig / cap : 0.0);
        KLY_EXPECT(r->strand_count == (shells[k] == KLY_CHAR_HAIR_BUN ? 1u : 9u));
        KLY_EXPECT(on_rig > 0 && on_rig < cap);
        /* no hanging locks, but the sculpted mass over the cap */
        KLY_EXPECT(kly_char_bake_find_material(r, "hair.hanging") < 0 && kly_char_bake_find_material(r, "hair.locks") >= 0 &&
                   find_texture(r, "hair.strands") >= 0);
    }
    /* every gallery body with a strand style gets its strands (a child too) */
    static const int with_strands[3] = { 1, 3, 4 };
    KlyCharBakeOptions oy = o;
    oy.gates.young_ages = true;
    for (int k = 0; k < 3; ++k) {
        KlyCharacter gc;
        gallery_character(with_strands[k], &gc);
        kly_char_baker_update(bk, &gc, &oy);
        KLY_EXPECT(kly_char_baker_result(bk)->strand_count > 0);
        kly_char_fini(&gc);
    }
    fprintf(stderr, "    note: long hair: %u hanging lock corners (%u on the rig), %u colliders\n", card_verts, hang_rig, r->collider_count);
    kly_char_fini(&c);
    kly_char_baker_destroy(bk);
    kly_char_baker_destroy(fresh);
}

/* Triangles and vertices of a material's submeshes. */
static uint32_t material_tris(const KlyCharBake *r, const char *name, uint32_t *verts) {
    int32_t m = kly_char_bake_find_material(r, name);
    uint32_t t = 0, lo = UINT32_MAX, hi = 0;
    for (uint32_t s = 0; m >= 0 && s < r->submesh_count; ++s) {
        if ((int32_t)r->submeshes[s].material != m) continue;
        t += r->submeshes[s].index_count / 3;
        for (uint32_t i = r->submeshes[s].first_index; i < r->submeshes[s].first_index + r->submeshes[s].index_count; ++i) {
            lo = KLY_MIN(lo, r->indices[i]);
            hi = KLY_MAX(hi, r->indices[i]);
        }
    }
    if (verts) *verts = t ? hi - lo + 1 : 0;
    return t;
}

/* The positions of the sculpted hair's vertices, hashed. */
static uint64_t locks_hash(const KlyCharBake *r) {
    int32_t m = kly_char_bake_find_material(r, "hair.locks");
    uint64_t h = 0;
    for (uint32_t s = 0; m >= 0 && s < r->submesh_count; ++s) {
        if ((int32_t)r->submeshes[s].material != m) continue;
        for (uint32_t i = r->submeshes[s].first_index; i < r->submeshes[s].first_index + r->submeshes[s].index_count; ++i)
            h = kly_hash_combine(h, kly_hash_bytes(&r->positions[r->indices[i]], sizeof(KlyVec3), 0));
    }
    return h;
}

/* Every style grows from its hair volume: the cap's edge feathered (its
 * texture's alpha), lock cards over it where the style has locks, the
 * scalp's own braids, knots and puffs, facial hair's locks; the hair's
 * coil, clump and shrinkage change only the hair. */
KLY_TEST(character_hair_volume_styles_and_locks) {
    KlyCharBaker *bk = kly_char_baker_create(shared_base()), *fresh = kly_char_baker_create(shared_base());
    KlyCharBakeOptions o = bake_opts(true);
    KlyCharacter c;
    kly_char_init(&c);
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.4f, 0.5f, 0.6f));
    for (int st = KLY_CHAR_HAIR_SHORT; st < KLY_CHAR_HAIR_COUNT; ++st) {
        c.hair.style = st;
        kly_char_baker_update(bk, &c, &o);
        const KlyCharBake *r = kly_char_baker_result(bk);
        check_bake(r);
        uint32_t cap_v = 0, lock_v = 0, card_v = 0;
        uint32_t cap_t = material_tris(r, "hair", &cap_v), lock_t = material_tris(r, "hair.locks", &lock_v),
                 card_t = material_tris(r, "hair.hanging", &card_v);
        fprintf(stderr, "    note: %-12s cap %5u tris, mass and locks %5u tris (%5u verts), hanging locks %5u tris, %2u strands\n",
                kly_char_choice_info((uint32_t)kly_char_choice_find("hair_style"))->options[st].label, cap_t, lock_t, lock_v, card_t, r->strand_count);
        KLY_EXPECT(cap_t > 0);
        bool locks = st == KLY_CHAR_HAIR_SHORT || st == KLY_CHAR_HAIR_LONG || st == KLY_CHAR_HAIR_CURLY || st == KLY_CHAR_HAIR_COILY ||
                     st == KLY_CHAR_HAIR_PONYTAIL || st == KLY_CHAR_HAIR_BUN || st == KLY_CHAR_HAIR_PUFFS;
        /* the sculpted styles' mass and locks (the protective styles are
         * their own forms on the cap); within the budget */
        KLY_EXPECT(locks ? lock_t > 1000u : true);
        /* (the sculpted mass is a surface in 3D now, its ridges, designed
         * locks and the free locks' fillets modelled: about twice the
         * height field's triangles; the cap is a little larger with the
         * head's ear patches) */
        KLY_EXPECT(cap_t + lock_t + card_t < (locks ? 26000u : 20000u));
        /* the cap's texture feathers its edge: partly covered texels */
        int32_t ti = find_texture(r, "hair.strands");
        KLY_REQUIRE(ti >= 0);
        const KlyCharTexture *tx = &r->textures[ti];
        uint32_t soft = 0;
        for (uint32_t i = 0; i < tx->width * tx->height; ++i) soft += tx->pixels[4 * i + 3] > 20 && tx->pixels[4 * i + 3] < 235;
        KLY_EXPECT(soft > 100);
        /* lock vertices follow the head (or the hair's guides), never a leg or a hand */
        int32_t lm = kly_char_bake_find_material(r, "hair.locks");
        for (uint32_t s = 0; lm >= 0 && s < r->submesh_count; ++s) {
            if ((int32_t)r->submeshes[s].material != lm) continue;
            uint32_t bad = 0;
            for (uint32_t i = r->submeshes[s].first_index; i < r->submeshes[s].first_index + r->submeshes[s].index_count; ++i) {
                uint32_t v = r->indices[i];
                for (int k = 0; k < 4; ++k) {
                    uint32_t j = r->joints[v][k];
                    bool limb = (j >= J_ARM_L && j <= J_PINKY3_L) || (j >= J_ARM_R && j <= J_PINKY3_R) || (j >= J_UPLEG_L && j < J_COUNT) ||
                                j == J_HIPS;
                    bad += r->weights[v][k] > 0.01f && limb;
                }
            }
            KLY_EXPECT_EQ_INT(bad, 0);
        }
        /* incremental == fresh */
        kly_char_baker_update(fresh, &c, &o);
        KLY_EXPECT_EQ_U64(kly_char_bake_hash(r), kly_char_bake_hash(kly_char_baker_result(fresh)));
    }
    /* facial hair: a sculpted mass over its shell (the moustache's masses
     * on it), following the jaw and the mouth's shapes; a full beard's the
     * biggest, hanging below the chin; the lips left clear */
    c.hair.style = KLY_CHAR_HAIR_BALD;
    uint32_t mass_tris[KLY_CHAR_FACIAL_COUNT] = { 0 };
    for (int f = KLY_CHAR_FACIAL_MUSTACHE; f < KLY_CHAR_FACIAL_COUNT; ++f) {
        c.hair.facial = f;
        kly_char_baker_update(bk, &c, &o);
        const KlyCharBake *r = kly_char_baker_result(bk);
        check_bake(r);
        uint32_t lv = 0, lt = material_tris(r, "hair.locks", &lv);
        mass_tris[f] = lt;
        KLY_EXPECT(lt > 300);
        /* on the jaw where it grows there, moved by the jaw's and the
         * mouth's shapes */
        int32_t lm = kly_char_bake_find_material(r, "hair.locks");
        uint32_t lo = UINT32_MAX, hi = 0, on_jaw = 0;
        for (uint32_t s = 0; s < r->submesh_count; ++s) {
            if ((int32_t)r->submeshes[s].material != lm) continue;
            for (uint32_t i = r->submeshes[s].first_index; i < r->submeshes[s].first_index + r->submeshes[s].index_count; ++i) {
                uint32_t v = r->indices[i];
                lo = KLY_MIN(lo, v), hi = KLY_MAX(hi, v);
                for (int k = 0; k < 4; ++k) on_jaw += r->joints[v][k] == J_JAW && r->weights[v][k] > 0.5f;
            }
        }
        if (f != KLY_CHAR_FACIAL_MUSTACHE) KLY_EXPECT(on_jaw > 0);
        uint32_t moved[2] = { 0, 0 };
        static const char *const shapes[2] = { "jawOpen", "mouthSmileLeft" };
        for (int k = 0; k < 2; ++k) {
            int32_t mi = kly_char_bake_find_morph(r, shapes[k]);
            KLY_REQUIRE(mi >= 0);
            for (uint32_t i = 0; i < r->morphs[mi].count; ++i) moved[k] += r->morphs[mi].indices[i] >= lo && r->morphs[mi].indices[i] <= hi;
        }
        /* (a moustache isn't on the jaw, a goatee not by the corners) */
        KLY_EXPECT(moved[0] > 0 || f == KLY_CHAR_FACIAL_MUSTACHE);
        KLY_EXPECT(moved[1] > 0 || f == KLY_CHAR_FACIAL_GOATEE);
        /* the lips' seam clear (a full moustache may cover the upper lip's
         * top): no part of the mass in front of the mouth's middle */
        /* (the template's mouth, at the bake's scale: the head joint's
         * height over the template's) */
        const CharBase *tb = (const CharBase *)shared_base();
        float sc = r->joints_desc[J_HEAD].position.y / tb->body0.joint[J_HEAD].y;
        KlyVec3 mouth = kly_v3_scale(tb->body0.land[L_MOUTH], sc);
        uint32_t over = 0;
        for (uint32_t v = lo; v <= hi && lo <= hi; ++v) {
            KlyVec3 p = r->positions[v];
            over += fabsf(p.x) < 0.01f && fabsf(p.y - mouth.y) < 0.002f && p.z > mouth.z - 0.02f;
        }
        KLY_EXPECT_EQ_INT(over, 0);
    }
    fprintf(stderr, "    note: facial hair's mass and locks: moustache %u, goatee %u, short beard %u, full beard %u triangles\n",
            mass_tris[KLY_CHAR_FACIAL_MUSTACHE], mass_tris[KLY_CHAR_FACIAL_GOATEE], mass_tris[KLY_CHAR_FACIAL_SHORT_BEARD],
            mass_tris[KLY_CHAR_FACIAL_FULL_BEARD]);
    KLY_EXPECT(mass_tris[KLY_CHAR_FACIAL_FULL_BEARD] > mass_tris[KLY_CHAR_FACIAL_SHORT_BEARD] &&
               mass_tris[KLY_CHAR_FACIAL_SHORT_BEARD] > mass_tris[KLY_CHAR_FACIAL_MUSTACHE]);
    /* independence: coil, clump and shrinkage change the hair and nothing else */
    c.hair.facial = KLY_CHAR_FACIAL_NONE;
    c.hair.style = KLY_CHAR_HAIR_COILY;
    kly_char_baker_update(bk, &c, &o);
    const KlyCharBake *r = kly_char_baker_result(bk);
    uint64_t skin = r->textures[find_texture(r, "skin")].hash;
    uint64_t h0 = locks_hash(r);
    c.hair.coil = 0.0f, c.hair.clump = 1.0f, c.hair.shrinkage = 0.0f;
    kly_char_baker_update(bk, &c, &o);
    r = kly_char_baker_result(bk);
    KLY_EXPECT(locks_hash(r) != h0);
    KLY_EXPECT_EQ_U64(r->textures[find_texture(r, "skin")].hash, skin);
    kly_char_fini(&c);
    kly_char_baker_destroy(bk);
    kly_char_baker_destroy(fresh);
}

/* Deepest garment vertex inside the skin in the crotch and under the arms
 * (positions: the bake's or morphed ones; metres, 0 = none inside). */
static float crease_penetration(const KlyCharBake *r, const KlyVec3 *pos, uint32_t *checked) {
    KlyCharBake m = *r;
    m.positions = pos;
    SkinGrid g;
    skin_grid(&g, &m, kly_char_bake_find_material(&m, "skin"));
    int32_t skin_mats[2] = { kly_char_bake_find_material(&m, "skin"), kly_char_bake_find_material(&m, "mouth") };
    KlyVec3 hips = r->joints_desc[J_HIPS].position, knee = r->joints_desc[J_LEG_L].position, arm = r->joints_desc[J_ARM_L].position;
    float worst = 0;
    for (uint32_t s = 0; s < m.submesh_count; ++s) {
        if (strncmp(m.materials[m.submeshes[s].material].name, "garment.", 8)) continue;
        for (uint32_t i = m.submeshes[s].first_index; i < m.submeshes[s].first_index + m.submeshes[s].index_count; i += 3) {
            KlyVec3 q = pos[m.indices[i]];
            bool crotch = fabsf(q.x) < 0.06f && q.y < hips.y && q.y > knee.y;
            bool pit = fabsf(fabsf(q.x) - fabsf(arm.x)) < 0.07f && q.y < arm.y + 0.02f && q.y > arm.y - 0.14f;
            if (!crotch && !pit) continue;
            float d = fabsf(skin_distance(&g, q));
            if (d < 0.03f && inside_skin(&m, skin_mats, 2, q)) worst = fmaxf(worst, d);
            (*checked)++;
        }
    }
    kly_map_free(&g.cells);
    kly_vec_free(&g.list);
    return worst;
}

/* Live shape morphs at full weight keep garments out of the body in the
 * creases (crotch, armpits) like a re-bake of the same body: the push-out
 * against the displaced body, the legs' contact and the turn of each
 * binding's frame go into the targets. */
KLY_TEST(character_live_morph_creases) {
    KlyCharBakeOptions o = bake_opts(false);
    float worst_live = 0, worst_bake = 0;
    uint32_t checked = 0;
    for (int k = 0; k < 6; ++k) {
        KlyCharacter c;
        kly_char_init(&c);
        c.hair.style = KLY_CHAR_HAIR_BALD;
        kly_char_add_garment(&c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.4f, 0.5f, 0.6f));
        kly_char_add_garment(&c, KLY_CHAR_GARMENT_PANTS, kly_v3(0.2f, 0.2f, 0.3f));
        float wl0 = worst_live, wb0 = worst_bake;
        switch (k) {
        case 0: c.shape.fat = 1.0f; break;
        case 1: c.shape.muscle = 1.0f; break;
        case 2: c.shape.fat_arms = 1.0f; c.shape.chest_width = 1.0f; break;
        case 3: c.anatomy.chest_size = 1.0f; break; /* into the sleeves: 2.6 mm deep without the correctives */
        case 4: c.shape.fat_hips = 1.0f; c.shape.fat_abdomen = 1.0f; break;
        default: c.shape.fat_thighs = 0.3f; c.shape.waist_width = 1.0f; break;
        }
        KlyCharBaker *ra = kly_char_baker_create(shared_base()), *rb = kly_char_baker_create(shared_base());
        kly_char_baker_update(ra, &c, &o);
        c.live_morphs = true;
        kly_char_baker_update(rb, &c, &o);
        const KlyCharBake *a = kly_char_baker_result(ra), *b = kly_char_baker_result(rb);
        KLY_REQUIRE(a->vertex_count == b->vertex_count);
        KlyVec3 *p = kly_alloc(sizeof(KlyVec3) * b->vertex_count);
        kly_char_bake_apply_morphs(b, NULL, p);
        worst_live = crease_penetration(b, p, &checked);
        worst_bake = crease_penetration(a, a->positions, &checked);
        /* no deeper than the re-bake of the same body */
        KLY_EXPECT(worst_live < worst_bake + 0.001f);
        worst_live = fmaxf(worst_live, wl0), worst_bake = fmaxf(worst_bake, wb0);
        kly_free(p);
        kly_char_baker_destroy(ra);
        kly_char_baker_destroy(rb);
        kly_char_fini(&c);
    }
    fprintf(stderr, "    note: garments in creases (%u checks): deepest inside the skin %.2f mm live, %.2f mm re-baked\n", checked,
            worst_live * 1000, worst_bake * 1000);
    KLY_EXPECT(checked > 500);
}

/* Several live shapes growing into the same crease at once (garments in
 * the crotch and under the arms): the morphed mesh matches a re-bake of
 * the same body there (the combination correctives the bake adds for
 * pairs of live shapes that meet in a crease). */
static uint32_t g_crease_over;
static float crease_diff(const KlyCharBake *a, const KlyVec3 *pa, const KlyVec3 *pb, uint32_t *checked) {
    KlyVec3 hips = a->joints_desc[J_HIPS].position, knee = a->joints_desc[J_LEG_L].position, arm = a->joints_desc[J_ARM_L].position;
    float worst = 0;
    for (uint32_t s = 0; s < a->submesh_count; ++s) {
        if (strncmp(a->materials[a->submeshes[s].material].name, "garment.", 8)) continue;
        for (uint32_t i = a->submeshes[s].first_index; i < a->submeshes[s].first_index + a->submeshes[s].index_count; ++i) {
            uint32_t v = a->indices[i];
            KlyVec3 q = pa[v];
            bool crotch = fabsf(q.x) < 0.06f && q.y < hips.y && q.y > knee.y;
            bool pit = fabsf(fabsf(q.x) - fabsf(arm.x)) < 0.07f && q.y < arm.y + 0.02f && q.y > arm.y - 0.14f;
            if (!crotch && !pit) continue;
            float dd = kly_v3_dist(pa[v], pb[v]);
            worst = fmaxf(worst, dd);
            g_crease_over += dd > 0.0005f;
            (*checked)++;
        }
    }
    return worst;
}

KLY_TEST(character_live_morph_creases_combined) {
    KlyCharBakeOptions o = bake_opts(false);
    float worst = 0, worst_single = 0;
    uint32_t checked = 0, correctives = 0;
    for (int k = 0; k < 5; ++k) {
        KlyCharacter c;
        kly_char_init(&c);
        c.hair.style = KLY_CHAR_HAIR_BALD;
        kly_char_add_garment(&c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.4f, 0.5f, 0.6f));
        kly_char_add_garment(&c, KLY_CHAR_GARMENT_PANTS, kly_v3(0.2f, 0.2f, 0.3f));
        switch (k) {
        case 0: c.shape.fat_thighs = 1.0f; c.shape.fat_hips = 1.0f; break;
        case 1: c.shape.fat = 1.0f; c.shape.muscle = 1.0f; break;
        case 2: c.shape.fat_arms = 1.0f; c.shape.chest_width = 1.0f; c.shape.muscle = 0.6f; break;
        case 3: c.shape.fat = 0.8f; c.shape.fat_thighs = 0.7f; c.shape.fat_hips = 0.9f; break;
        default: c.shape.fat_thighs = 1.0f; break; /* one shape: the reference */
        }
        KlyCharBaker *ra = kly_char_baker_create(shared_base()), *rb = kly_char_baker_create(shared_base());
        kly_char_baker_update(ra, &c, &o);
        c.live_morphs = true;
        kly_char_baker_update(rb, &c, &o);
        const KlyCharBake *a = kly_char_baker_result(ra), *b = kly_char_baker_result(rb);
        KLY_REQUIRE(a->vertex_count == b->vertex_count);
        for (uint32_t m = 0; m < b->morph_count; ++m) correctives += b->morphs[m].kind == KLY_CHAR_MORPH_CORRECTIVE && b->morphs[m].driver_count == 2 &&
                                                                    b->morphs[m].drivers[0] >= 0 && b->morphs[b->morphs[m].drivers[0]].kind == KLY_CHAR_MORPH_SHAPE;
        KlyVec3 *p = kly_alloc(sizeof(KlyVec3) * b->vertex_count);
        kly_char_bake_apply_morphs(b, NULL, p);
        float d = crease_diff(a, a->positions, p, &checked);
        fprintf(stderr, "    note: live shapes case %d: garments in creases %.2f mm from a re-bake (%u vertices over 0.5 mm)\n", k,
                (double)d * 1e3, g_crease_over);
        g_crease_over = 0;
        if (k < 4) worst = fmaxf(worst, d);
        else worst_single = d;
        if (k == 0) {
            /* slider drags away from the baked weights (weights only): the
             * garment vertices in creases pushed out again on the body at
             * the new weights (KlyCharBake.crease_rest), on one thread and
             * on four workers (the same bytes) */
            static const float drags[][2] = { { 0.7f, 1.0f }, { 0.9f, 1.0f }, { 0.55f, 1.0f }, { 0.3f, 1.0f }, { 1.0f, 0.7f },
                                              { 1.0f, 0.35f }, { 0.65f, 0.8f } };
            float worst_drag = 0, first = 0, sum_drag = 0;
            double edit_ms[2] = { 0, 0 };
            KlyJobSystem *js = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 4, .name = "char-crease-test" });
            KlyCharBaker *rw = kly_char_baker_create(shared_base());
            kly_char_baker_set_jobs(rw, js);
            c.shape.fat_thighs = 1.0f, c.shape.fat_hips = 1.0f;
            kly_char_baker_update(rw, &c, &o);
            for (size_t k2 = 0; k2 < KLY_ARRAY_COUNT(drags); ++k2) {
                c.shape.fat_thighs = drags[k2][0], c.shape.fat_hips = drags[k2][1];
                uint64_t t0 = kly_time_ns(); // determinism: test timing only
                KLY_EXPECT_EQ_INT(kly_char_baker_update(rb, &c, &o), KLY_CHAR_DIRTY_MORPH_WEIGHTS | KLY_CHAR_DIRTY_CREASES);
                uint64_t t1 = kly_time_ns(); // determinism: test timing only
                KLY_EXPECT_EQ_INT(kly_char_baker_update(rw, &c, &o), KLY_CHAR_DIRTY_MORPH_WEIGHTS | KLY_CHAR_DIRTY_CREASES);
                uint64_t t2 = kly_time_ns(); // determinism: test timing only
                edit_ms[0] += (double)(t1 - t0) / 1e6 / (double)KLY_ARRAY_COUNT(drags);
                edit_ms[1] += (double)(t2 - t1) / 1e6 / (double)KLY_ARRAY_COUNT(drags);
                const KlyCharBake *bw = kly_char_baker_result(rw);
                KLY_REQUIRE(bw->crease_count == b->crease_count && b->crease_count > 0);
                KLY_EXPECT(!memcmp(bw->crease_indices, b->crease_indices, sizeof(uint32_t) * b->crease_count) &&
                           !memcmp(bw->crease_rest, b->crease_rest, sizeof(KlyVec3) * b->crease_count));
                c.live_morphs = false;
                kly_char_baker_update(ra, &c, &o);
                c.live_morphs = true;
                kly_char_bake_apply_morphs(b, NULL, p);
                uint32_t ck = 0;
                float dd = crease_diff(a, a->positions, p, &ck);
                if (!k2) first = dd;
                fprintf(stderr, "    note: drag to thighs %.2f, hips %.2f (weights only): %.2f mm from a re-bake\n", (double)drags[k2][0],
                        (double)drags[k2][1], (double)dd * 1e3);
                worst_drag = fmaxf(worst_drag, dd);
                sum_drag += dd;
            }
            fprintf(stderr,
                    "    note: after a drag (full thighs 1 -> 0.7, weights only): %.2f mm from a re-bake; worst of %u drags %.2f mm (mean %.2f); "
                    "a weight edit with the crease re-push %.2f ms on one thread, %.2f ms on four workers (%u garment vertices)\n",
                    (double)first * 1e3, (unsigned)KLY_ARRAY_COUNT(drags), (double)worst_drag * 1e3,
                    (double)sum_drag / (double)KLY_ARRAY_COUNT(drags) * 1e3, edit_ms[0], edit_ms[1], b->crease_count);
            /* the fading corrective was 12 mm off at 0.7 and up to 12 mm over
             * these drags (a grid of samples 1.3 and 5.5 mm): the push is
             * discontinuous in the weights, only pushing again follows it */
            KLY_EXPECT(first < 0.001f);
            KLY_EXPECT(worst_drag < 0.001f);
            /* the mesh's part of a weight edit: its rest positions in place */
            KlyAnimMesh *am = kly_char_bake_anim_mesh(b, "character", 1);
            uint64_t m0 = kly_time_ns(); // determinism: test timing only
            KLY_EXPECT(kly_char_bake_apply_creases(b, am));
            double mesh_ms = (double)(kly_time_ns() - m0) / 1e6; // determinism: test timing only
            KlyAnimMeshRevision rv = kly_anim_mesh_revision(am);
            KLY_EXPECT(rv.rest == 1 && rv.morphs == 0);
            fprintf(stderr, "    note: writing them into the mesh: %.3f ms (%u vertices of %u)\n", mesh_ms, b->crease_count, b->vertex_count);
            kly_anim_mesh_destroy(am);
            kly_char_baker_destroy(rw);
            kly_jobs_destroy(js);
            c.shape.fat_thighs = 1.0f, c.shape.fat_hips = 1.0f;
        }
        kly_free(p);
        kly_char_baker_destroy(ra);
        kly_char_baker_destroy(rb);
        kly_char_fini(&c);
    }
    fprintf(stderr, "    note: combined live shapes in creases (%u checks, %u pair correctives): %.2f mm from a re-bake (one shape %.2f mm)\n",
            checked, correctives, (double)worst * 1e3, (double)worst_single * 1e3);
    KLY_EXPECT(worst < 0.0005f);
}

/* An interactive bake (a skeletal slider) leaves the live shapes' crease
 * push-out to its refinement; meanwhile it carries over the last refined
 * one, so a live shape slider moved before the refinement lands doesn't
 * sink the garments into the creases: against a re-bake of the final
 * description (crotch and armpits), a baker that was refined before stays
 * about as close as a full bake moved by the same weights (which has the
 * push-out of each shape, off only by how they combine), one that never
 * was refined sinks further (the behaviour without the carry). The
 * refinement then lands the full bake's bytes as always. */
KLY_TEST(character_interactive_bakes_carry_the_crease_push) {
    const KlyCharBase *base = shared_base();
    KlyCharBakeOptions o = bake_opts(false), oi = o;
    oi.interactive = true;
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_BALD;
    c.live_morphs = true;
    c.shape.fat_thighs = 0.3f, c.shape.fat = 0.3f;
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.4f, 0.5f, 0.6f));
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_PANTS, kly_v3(0.2f, 0.2f, 0.3f));
    KlyCharBaker *carried = kly_char_baker_create(base), *bare = kly_char_baker_create(base), *ref = kly_char_baker_create(base);
    KlyCharBaker *full = kly_char_baker_create(base);
    kly_char_baker_update(carried, &c, &o); /* a full bake (or a landed refinement) before */
    /* the skeletal slider: interactive on both */
    kly_char_set(&c, (uint32_t)kly_char_param_find("hip_width"), 0.3f, &o.gates);
    kly_char_baker_update(carried, &c, &oi);
    kly_char_baker_update(bare, &c, &oi);
    kly_char_baker_update(full, &c, &o);
    KLY_EXPECT(kly_char_baker_pending(carried) && kly_char_baker_pending(bare));
    /* then live shapes, before the refinement lands (weights only) */
    kly_char_set(&c, (uint32_t)kly_char_param_find("fat_thighs"), 1.0f, &o.gates);
    kly_char_set(&c, (uint32_t)kly_char_param_find("fat"), 0.9f, &o.gates);
    KLY_EXPECT_EQ_INT(kly_char_baker_update(carried, &c, &oi) & ~(uint32_t)KLY_CHAR_DIRTY_CREASES, KLY_CHAR_DIRTY_MORPH_WEIGHTS);
    KLY_EXPECT_EQ_INT(kly_char_baker_update(bare, &c, &oi) & ~(uint32_t)KLY_CHAR_DIRTY_CREASES, KLY_CHAR_DIRTY_MORPH_WEIGHTS);
    KLY_EXPECT_EQ_INT(kly_char_baker_update(full, &c, &o) & ~(uint32_t)KLY_CHAR_DIRTY_CREASES, KLY_CHAR_DIRTY_MORPH_WEIGHTS);
    /* the re-bake of that */
    c.live_morphs = false;
    kly_char_baker_update(ref, &c, &o);
    c.live_morphs = true;
    const KlyCharBake *r = kly_char_baker_result(ref), *a = kly_char_baker_result(carried), *b = kly_char_baker_result(bare);
    const KlyCharBake *fb = kly_char_baker_result(full);
    KLY_REQUIRE(r->vertex_count == a->vertex_count && r->vertex_count == b->vertex_count && r->vertex_count == fb->vertex_count);
    KlyVec3 *pa = kly_alloc(sizeof(KlyVec3) * a->vertex_count), *pb = kly_alloc(sizeof(KlyVec3) * b->vertex_count);
    KlyVec3 *pf = kly_alloc(sizeof(KlyVec3) * fb->vertex_count);
    /* the morphs alone (explicit weights: without the crease re-push of the weight edit) */
    float *mw = kly_alloc(sizeof(float) * (a->morph_count + b->morph_count + fb->morph_count + 1));
    for (uint32_t i = 0; i < a->morph_count; ++i) mw[i] = a->morphs[i].weight;
    kly_char_bake_apply_morphs(a, mw, pa);
    for (uint32_t i = 0; i < b->morph_count; ++i) mw[i] = b->morphs[i].weight;
    kly_char_bake_apply_morphs(b, mw, pb);
    for (uint32_t i = 0; i < fb->morph_count; ++i) mw[i] = fb->morphs[i].weight;
    kly_char_bake_apply_morphs(fb, mw, pf);
    uint32_t ca = 0, cb = 0, cf = 0;
    float da = crease_diff(r, r->positions, pa, &ca), db = crease_diff(r, r->positions, pb, &cb), df = crease_diff(r, r->positions, pf, &cf);
    /* and with it (what is drawn): the re-bake's either way */
    kly_char_bake_apply_morphs(a, NULL, pa);
    kly_char_bake_apply_morphs(b, NULL, pb);
    uint32_t cr = 0;
    float dra = crease_diff(r, r->positions, pa, &cr), drb = crease_diff(r, r->positions, pb, &cr);
    fprintf(stderr, "    note: with the weight edit's crease re-push: %.2f mm (carried), %.2f mm (not)\n", (double)dra * 1e3, (double)drb * 1e3);
    KLY_EXPECT(dra < 0.001f && drb < 0.001f);
    kly_free(mw);
    fprintf(stderr, "    note: interactive bake, live shapes moved before its refinement: %.2f mm from a re-bake in the creases with the "
                    "last refined push carried over, %.2f mm without (a full bake moved alike: %.2f mm)\n",
            (double)da * 1e3, (double)db * 1e3, (double)df * 1e3);
    KLY_EXPECT(ca > 0 && ca == cb && ca == cf);
    /* (the carry takes back at least two fifths of what a full bake has
     * over the bare one: the full bake's crease pushes follow the rest
     * body's push-out step for step, the carried ones are the last
     * refinement's, made at the weights before) */
    KLY_EXPECT(db - da > 0.4f * (db - df));
    /* refined: the full bake's bytes */
    KLY_EXPECT_EQ_INT(kly_char_baker_refine(carried, true), KLY_CHAR_DIRTY_MORPHS);
    KlyCharBaker *fresh = kly_char_baker_create(base);
    kly_char_baker_update(fresh, &c, &o);
    KLY_EXPECT_EQ_U64(kly_char_bake_hash(kly_char_baker_result(carried)), kly_char_bake_hash(kly_char_baker_result(fresh)));
    kly_char_baker_destroy(fresh);
    kly_free(pa);
    kly_free(pb);
    kly_free(pf);
    kly_char_baker_destroy(full);
    kly_char_baker_destroy(carried);
    kly_char_baker_destroy(bare);
    kly_char_baker_destroy(ref);
    kly_char_fini(&c);
}

/* ---- performance ---- */

KLY_TEST_SLOW(character_bake_timings) {
    const KlyCharBase *base = shared_base();
    KlyCharBaker *bk = kly_char_baker_create(base);
    KlyCharBakeOptions o = bake_opts(true);
    o.texture_size = 512;
    KlyCharacter c;
    gallery_character(0, &c);
    uint64_t t0 = kly_time_ns();
    kly_char_baker_update(bk, &c, &o);
    uint64_t t1 = kly_time_ns();
    int32_t p = kly_char_param_find("jaw_width");
    double slider = 0;
    for (int i = 0; i < 10; ++i) {
        kly_char_set(&c, (uint32_t)p, -0.5f + 0.1f * (float)i, &o.gates);
        uint64_t a = kly_time_ns();
        kly_char_baker_update(bk, &c, &o);
        slider += (double)(kly_time_ns() - a);
    }
    /* skeletal sliders (the whole body moves) with long hair, three
     * outfits, on the calling thread alone and on four workers: each
     * slider's mean and worst, and the incremental result byte for byte a
     * fresh single-threaded bake's (and the same on both) */
    static const int outfits[3][4] = { { KLY_CHAR_GARMENT_TSHIRT, KLY_CHAR_GARMENT_PANTS, KLY_CHAR_GARMENT_SHOES, -1 },
                                       { KLY_CHAR_GARMENT_LONGSLEEVE, KLY_CHAR_GARMENT_COAT, KLY_CHAR_GARMENT_PANTS, KLY_CHAR_GARMENT_SHOES },
                                       { KLY_CHAR_GARMENT_TSHIRT, KLY_CHAR_GARMENT_PANTS, KLY_CHAR_GARMENT_SKIRT, KLY_CHAR_GARMENT_SHOES } };
    /* each outfit without and then with live shape morphs (the editor's and
     * the in-game creators' bakes: the live targets, garment correctives
     * and hair rig and collider deltas on top). With them the drag's bakes
     * are interactive, each slider's last followed by its refinement, and
     * then a few full re-bakes are timed too */
    static const char *const outfit_names[3] = { "t-shirt and pants", "coat", "skirt over pants" };
    static const char *const skeletal[] = { "hip_width", "shoulder_width", "leg_length" };
    KlyJobSystem *js = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 4, .name = "char-bake-test" });
    for (int f = 0; f < 6; ++f) {
        uint64_t hashes[2][3] = { { 0 } };
        bool live = f >= 3;
        for (int w = 0; w < 2; ++w) {
            KlyCharacter hv;
            kly_char_init(&hv);
            hv.hair.style = KLY_CHAR_HAIR_LONG;
            hv.hair.length = 1.0f;
            hv.live_morphs = live;
            if (live) {
                /* a designed body and face away from the defaults (live
                 * shapes at weights other than 0: the garment corrective) */
                hv.shape.muscle = 0.5f, hv.shape.fat = 0.4f, hv.shape.waist_width = 0.3f, hv.shape.fat_thighs = 0.3f;
                hv.shape.nose_width = 0.4f, hv.shape.jaw_width = -0.3f, hv.shape.cheek_fullness = 0.3f;
            }
            for (int g = 0; g < 4; ++g)
                if (outfits[f % 3][g] >= 0) kly_char_add_garment(&hv, (KlyCharGarmentKind)outfits[f % 3][g], kly_v3(0.3f, 0.3f, 0.35f));
            KlyCharBaker *bh = kly_char_baker_create(base);
            kly_char_baker_set_jobs(bh, w ? js : NULL);
            kly_char_baker_update(bh, &hv, &o);
            KlyCharBakeOptions oi = o;
            oi.interactive = live;
            double mean[3] = { 0 }, worst[3] = { 0 }, best[3] = { 1e9, 1e9, 1e9 }, refine[3] = { 0 }, full[3] = { 0 };
            bool same = true;
            int edits = 6;
            for (int sl = 0; sl < 3; ++sl) {
                int32_t q = kly_char_param_find(skeletal[sl]);
                for (int i = 0; i < edits; ++i) {
                    kly_char_set(&hv, (uint32_t)q, -0.3f + 0.12f * (float)i, &o.gates);
                    uint64_t a = kly_time_ns(); // determinism: test timing only
                    kly_char_baker_update(bh, &hv, &oi);
                    double ms = (double)(kly_time_ns() - a) / 1e6; // determinism: test timing only
                    mean[sl] += ms / edits;
                    worst[sl] = ms > worst[sl] ? ms : worst[sl];
                    best[sl] = ms < best[sl] ? ms : best[sl];
                }
                KLY_EXPECT(kly_char_baker_pending(bh) == live);
                uint64_t a = kly_time_ns(); // determinism: test timing only
                uint32_t dirty = kly_char_baker_refine(bh, true);
                refine[sl] = (double)(kly_time_ns() - a) / 1e6; // determinism: test timing only
                KLY_EXPECT(live ? dirty == KLY_CHAR_DIRTY_MORPHS : dirty == 0);
                KLY_EXPECT(!kly_char_baker_pending(bh));
                KlyCharBaker *fresh_h = kly_char_baker_create(base);
                kly_char_baker_update(fresh_h, &hv, &o);
                hashes[w][sl] = kly_char_bake_hash(kly_char_baker_result(bh));
                same = same && hashes[w][sl] == kly_char_bake_hash(kly_char_baker_result(fresh_h));
                kly_char_baker_destroy(fresh_h);
            }
            /* full (not interactive) re-bakes of the same edits */
            for (int sl = 0; live && sl < 3; ++sl) {
                int32_t q = kly_char_param_find(skeletal[sl]);
                for (int i = 0; i < 2; ++i) {
                    kly_char_set(&hv, (uint32_t)q, 0.06f - 0.24f * (float)i, &o.gates);
                    uint64_t a = kly_time_ns(); // determinism: test timing only
                    kly_char_baker_update(bh, &hv, &o);
                    full[sl] += (double)(kly_time_ns() - a) / 1e6 / 2; // determinism: test timing only
                }
            }
            fprintf(stderr,
                    "    note: skeletal re-bake (%s%s, long hair, %s): %ship width %.2f ms (best %.2f, worst %.2f), shoulder width %.2f "
                    "(%.2f, %.2f), leg length %.2f (%.2f, %.2f)%s\n",
                    outfit_names[f % 3], live ? ", live shapes" : "", w ? "4 workers" : "1 thread", live ? "interactive " : "", mean[0],
                    best[0], worst[0], mean[1], best[1], worst[1], mean[2], best[2], worst[2], same ? "" : " NOT the fresh bake's bytes");
            if (live)
                fprintf(stderr, "          then its refinement %.1f / %.1f / %.1f ms; full re-bakes %.1f / %.1f / %.1f ms\n", refine[0], refine[1],
                        refine[2], full[0], full[1], full[2]);
            KLY_EXPECT(same);
            kly_char_baker_destroy(bh);
            kly_char_fini(&hv);
        }
        for (int sl = 0; sl < 3; ++sl) KLY_EXPECT(hashes[0][sl] == hashes[1][sl]);
    }
    /* hair sliders (a hair attachment parameter: the cap, the strand rig
     * and the locks made again) per style, one thread and four workers */
    {
        static const int hstyles[4] = { KLY_CHAR_HAIR_LONG, KLY_CHAR_HAIR_SHORT, KLY_CHAR_HAIR_COILY, KLY_CHAR_HAIR_BOX_BRAIDS };
        static const char *const hnames[4] = { "long", "short", "coily", "box braids" };
        for (int w = 0; w < 2; ++w)
            for (int k = 0; k < 4; ++k) {
                KlyCharBaker *bh = kly_char_baker_create(base);
                if (w) kly_char_baker_set_jobs(bh, js);
                KlyCharacter hv;
                gallery_character(1, &hv);
                hv.hair.style = hstyles[k];
                kly_char_baker_update(bh, &hv, &o);
                double sum = 0, worst = 0;
                for (int i = 0; i < 6; ++i) {
                    hv.hair.length = 0.4f + 0.05f * (float)i;
                    uint64_t a = kly_time_ns();
                    kly_char_baker_update(bh, &hv, &o);
                    double ms = (double)(kly_time_ns() - a) / 1e6;
                    sum += ms, worst = fmax(worst, ms);
                }
                fprintf(stderr, "    note: hair length drag (%s, %s): %.1f ms mean, %.1f worst\n", hnames[k], w ? "4 workers" : "1 thread",
                        sum / 6, worst);
                kly_char_baker_destroy(bh);
                kly_char_fini(&hv);
            }
    }
    kly_jobs_destroy(js);
    uint64_t g0 = kly_time_ns();
    KlyCharBase *fresh = kly_char_base_generate(&(KlyCharBaseDesc){ .anatomy = true });
    uint64_t g1 = kly_time_ns();
    fprintf(stderr, "    note: full bake %.1f ms (512^2 textures), slider re-bake %.2f ms, base generation %.0f ms\n",
            (double)(t1 - t0) / 1e6, slider / 10 / 1e6, (double)(g1 - g0) / 1e6);
    kly_char_base_free(fresh);
    kly_char_fini(&c);
    kly_char_baker_destroy(bk);
}
