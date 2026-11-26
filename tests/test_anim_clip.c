/* Clips: .kanim round trips, override layers, editing, vertex caches. */
#include "kly_test.h"
#include "fuzz_mutate.h"
#include "kly/anim.h"

#include <math.h>

static void build_clip(KlyClip *c) {
    kly_clip_init(c, "wave");
    c->guid = 0x51e3;
    c->fps = 30.0f;
    KlyChannel *ch = kly_clip_channel(c, "bone:upper_arm.L.rot", 2);
    ch->group = kly_strdup("upper_arm.L");
    kly_fcurve_insert(&ch->curve, kly_keyframe(0.0f, 0.0f));
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(1.0f, 0.7f, KLY_INTERP_BACK, KLY_EASE_OUT));
    KlyKeyframe k = kly_keyframe(2.0f, 0.1f);
    k.left_type = KLY_HANDLE_FREE;
    k.left_time = 1.6f, k.left_value = 0.3f;
    k.right_type = KLY_HANDLE_VECTOR;
    kly_fcurve_insert(&ch->curve, k);
    KlyFCurveMod nz = kly_fcurve_mod(KLY_FMOD_NOISE);
    nz.noise.strength = 0.05f;
    kly_fcurve_add_mod(&ch->curve, &nz);
    ch = kly_clip_channel(c, "loc", 1);
    ch->curve.extrapolation = KLY_EXTRAP_CYCLIC;
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(0.0f, 0.0f, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(2.0f, 1.0f, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    ch = kly_clip_channel(c, "Arm/Hand:euler", 0);
    ch->rotation_mode = KLY_ROT_ZXY;
    kly_fcurve_insert(&ch->curve, kly_keyframe(0.5f, 1.5f));
    ch = kly_clip_channel(c, "Light.color", 2);
    kly_fcurve_insert(&ch->curve, kly_keyframe(0.0f, 0.25f));
    kly_fcurve_insert(&ch->curve, kly_keyframe(1.0f, 1.0f));
    ch = kly_clip_channel(c, "flipbook", 0);
    ch->curve.flags |= KLY_FCURVE_DISCRETE;
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(0.0f, 0.0f, KLY_INTERP_CONSTANT, KLY_EASE_AUTO));
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(0.5f, 1.0f, KLY_INTERP_CONSTANT, KLY_EASE_AUTO));
    kly_vec_push(&c->flipbook, ((KlyFlipbookFrame){ 0x11, 0, 0, 0x21 }));
    kly_vec_push(&c->flipbook, ((KlyFlipbookFrame){ 0x11, 1, 0, 0x22 }));
    kly_clip_add_event(c, 1.0f, "wave_peak", "left", 1.0f);
    kly_clip_add_event(c, 0.25f, "start", NULL, 0.0f);
    kly_clip_add_marker(c, 1.5f, "contact");
    KlyVertexCache vc = { 0 };
    vc.name = kly_strdup("Cloth");
    vc.vertex_count = 2;
    vc.frame_count = 2;
    vc.fps = 10.0f;
    vc.positions = KLY_NEW_ARRAY(KlyVec3, 4);
    vc.positions[0] = kly_v3(0, 0, 0), vc.positions[1] = kly_v3(1, 0, 0);
    vc.positions[2] = kly_v3(0, 1, 0), vc.positions[3] = kly_v3(1, 2, 0);
    kly_vec_push(&c->caches, vc);
    kly_clip_fit_range(c);
}

KLY_TEST(anim_clip_text_round_trip) {
    KlyClip c;
    build_clip(&c);
    KLY_EXPECT_NEAR(c.start, 0.0, 0);
    KLY_EXPECT_NEAR(c.end, 2.0, 0);
    KLY_EXPECT_STR(c.events.data[0].name, "start");
    KlyStrBuf a = { 0 }, b = { 0 }, err = { 0 };
    kly_clip_to_text(&c, &a);
    KlyClip r;
    KLY_REQUIRE(kly_clip_from_text(kly_sb_str(&a), &r, &err));
    KLY_EXPECT(kly_clip_equal(&c, &r));
    kly_clip_to_text(&r, &b);
    KLY_EXPECT_STR(kly_sb_cstr(&a), kly_sb_cstr(&b));
    /* the evaluated curves are identical (auto handles recomputed on load) */
    for (uint32_t i = 0; i < c.channels.len; i++)
        for (float t = -0.5f; t < 3.0f; t += 0.05f)
            KLY_EXPECT(kly_fcurve_eval(&c.channels.data[i].curve, t) == kly_fcurve_eval(&r.channels.data[i].curve, t));
    /* free handle positions are kept, auto ones not written */
    KLY_EXPECT(strstr(kly_sb_cstr(&a), "lt=1.6") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&a), "interp=\"back\"") != NULL);
    KlyVec3 out[2];
    kly_vertex_cache_sample(&r.caches.data[0], 0.05f, out);
    KLY_EXPECT_NEAR(out[1].y, 1.0, 1e-5);
    KLY_EXPECT_NEAR(out[0].y, 0.5, 1e-5);
    kly_sb_free(&a);
    kly_sb_free(&b);
    kly_sb_free(&err);
    kly_clip_free(&r);
    kly_clip_free(&c);
}

KLY_TEST(anim_clip_read_errors) {
    const char *bad[] = {
        "kanim version=2 {}",
        "kanim { channel \"loc\" { key 0 } }",
        "kanim { channel \"loc\" { key 0 1 interp=\"wobble\" } }",
        "kanim { channel \"loc\" index=0 { key 0 1 }; channel \"loc\" index=0 { key 1 1 } }",
        "kanim { channel { key 0 1 } }",
        "kanim { channel \"loc\" { mod \"nope\" } }",
        "kanim { cache \"x\" vertices=2 { frame 1 2 3 } }",
        "kanim { event \"x\" }",
        "nothing",
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bad); i++) {
        KlyClip c;
        KlyStrBuf err = { 0 };
        KLY_EXPECT(!kly_clip_from_text(kly_str(bad[i]), &c, &err));
        KLY_EXPECT(err.len > 0);
        kly_clip_free(&c);
        kly_sb_free(&err);
    }
}

KLY_TEST(anim_clip_reader_fuzz) {
    KlyClip c;
    build_clip(&c);
    KlyStrBuf text = { 0 }, m = { 0 };
    kly_clip_to_text(&c, &text);
    kly_clip_free(&c);
    FuzzRng rng = fuzz_rng(0xa11e);
    uint32_t ok_count = 0;
    for (int i = 0; i < 1500; i++) {
        fuzz_mutate(&rng, text.data, text.len, &m);
        KlyClip r;
        if (kly_clip_from_text(kly_sb_str(&m), &r, NULL)) {
            ok_count++;
            /* anything accepted writes and re-reads to the same clip */
            KlyStrBuf w = { 0 };
            kly_clip_to_text(&r, &w);
            KlyClip r2;
            KLY_EXPECT(kly_clip_from_text(kly_sb_str(&w), &r2, NULL));
            KLY_EXPECT(kly_clip_equal(&r, &r2));
            for (uint32_t ci = 0; ci < r.channels.len; ci++) (void)kly_fcurve_eval(&r.channels.data[ci].curve, 0.7f);
            kly_clip_free(&r2);
            kly_sb_free(&w);
        }
        kly_clip_free(&r);
    }
    KLY_EXPECT(ok_count > 0);
    kly_sb_free(&text);
    kly_sb_free(&m);
}

static void import_source(KlyClip *src, float peak) {
    kly_clip_init(src, "imported");
    src->guid = 0xabc;
    src->flags = KLY_CLIP_READ_ONLY;
    KlyChannel *ch = kly_clip_channel(src, "bone:Arm.rot", 0);
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(0, 0, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(1, peak, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(2, 0, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    ch = kly_clip_channel(src, "bone:Leg.loc", 1);
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(0, 1, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    ch = kly_clip_channel(src, "morph:smile", 0);
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(0, 0, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(2, 1, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    src->end = 2.0f;
}

static float eval(const KlyClip *c, const char *path, uint32_t index, float t) {
    int32_t i = kly_clip_find_channel(c, path, index);
    return i < 0 ? NAN : kly_fcurve_eval(&c->channels.data[i].curve, t);
}

KLY_TEST(anim_clip_layers_survive_reimport) {
    KlyClip src;
    import_source(&src, 1.0f);
    KlyClip layer;
    kly_clip_layer_init(&layer, &src);
    KlyClipEdit *e = kly_clip_edit_layer(&src, &layer);
    KLY_EXPECT(kly_clip_edit_layered(e));
    /* read-only source can't be edited directly */
    KlyClipEdit *direct = kly_clip_edit_clip(&src);
    KLY_EXPECT(kly_clip_edit_set_key(direct, "bone:Arm.rot", 0, kly_keyframe(0.5f, 9)) < 0);
    kly_clip_edit_end(direct);
    /* add a key, move one, delete one, offset a channel, remove a channel */
    KLY_EXPECT(kly_clip_edit_set_key(e, "bone:Arm.rot", 0, kly_keyframe_interp(0.5f, 2.0f, KLY_INTERP_LINEAR, KLY_EASE_AUTO)) == 1);
    KLY_EXPECT(kly_clip_edit_move_key(e, "bone:Arm.rot", 0, 1.0f, 1.25f, 1.5f) >= 0);
    KLY_EXPECT(kly_clip_edit_delete_key(e, "bone:Arm.rot", 0, 2.0f));
    KLY_EXPECT(kly_clip_edit_offset(e, "morph:smile", 0, 0.5f));
    KLY_EXPECT(kly_clip_edit_remove_channel(e, "bone:Leg.loc", 1));
    KLY_EXPECT(kly_clip_edit_set_interp(e, "bone:Arm.rot", 0, 0.0f, KLY_INTERP_CONSTANT, KLY_EASE_AUTO));
    kly_clip_edit_add_event(e, 0.5f, "note", NULL, 0);
    const KlyClip *r = kly_clip_edit_result(e);
    const KlyChannel *arm = &r->channels.data[kly_clip_find_channel(r, "bone:Arm.rot", 0)];
    KLY_EXPECT_EQ_INT(arm->curve.key_count, 3); /* 0, 0.5, 1.25 */
    KLY_EXPECT_NEAR(arm->curve.keys[2].time, 1.25, 1e-6);
    KLY_EXPECT_NEAR(eval(r, "bone:Arm.rot", 0, 0.25f), 0.0, 1e-6); /* constant now */
    KLY_EXPECT_NEAR(eval(r, "morph:smile", 0, 1.0f), 1.0, 1e-5);   /* 0.5 + 0.5 */
    KLY_EXPECT(kly_clip_find_channel(r, "bone:Leg.loc", 1) < 0);
    KLY_EXPECT_EQ_INT(r->events.len, 1);
    /* the source is untouched */
    KLY_EXPECT_NEAR(eval(&src, "bone:Arm.rot", 0, 1.0f), 1.0, 1e-6);
    kly_clip_edit_end(e);

    /* the layer round-trips through text */
    KlyStrBuf t = { 0 };
    kly_clip_to_text(&layer, &t);
    KLY_EXPECT(strstr(kly_sb_cstr(&t), "source=") != NULL);
    KlyClip layer2;
    KLY_REQUIRE(kly_clip_from_text(kly_sb_str(&t), &layer2, NULL));
    KLY_EXPECT(kly_clip_equal(&layer, &layer2));

    /* re-import with a changed source: an untouched key (the morph's end)
     * follows the new source, edits stay */
    KlyClip src2;
    import_source(&src2, 3.0f);
    KlyChannel *sm = kly_clip_channel(&src2, "morph:smile", 0);
    sm->curve.keys[1].value = 2.0f;
    kly_fcurve_recalc_handles(&sm->curve);
    KlyClip eff;
    KLY_REQUIRE(kly_clip_apply_layer(&src2, &layer2, &eff));
    KLY_EXPECT_NEAR(eval(&eff, "morph:smile", 0, 2.0f), 2.5, 1e-5);
    KLY_EXPECT_NEAR(eval(&eff, "bone:Arm.rot", 0, 1.25f), 1.5, 1e-5);
    const KlyChannel *arm2 = &eff.channels.data[kly_clip_find_channel(&eff, "bone:Arm.rot", 0)];
    /* the moved key (old time 1.0, source now has 3.0 there) was deleted */
    KLY_EXPECT(kly_fcurve_find(&arm2->curve, 1.0f, 1e-4f) < 0);
    KLY_EXPECT(kly_fcurve_find(&arm2->curve, 2.0f, 1e-4f) < 0);
    KLY_EXPECT(kly_clip_find_channel(&eff, "bone:Leg.loc", 1) < 0);
    /* a layer for another source is rejected */
    src2.guid = 0xdef;
    KlyClip bad;
    KLY_EXPECT(!kly_clip_apply_layer(&src2, &layer2, &bad));
    kly_clip_free(&bad);

    /* make editable: independent, writable */
    KlyClip baked;
    src2.guid = 0xabc;
    kly_clip_bake(&src2, &layer2, 0x777, &baked);
    KLY_EXPECT_EQ_U64(baked.guid, 0x777);
    KLY_EXPECT(!(baked.flags & KLY_CLIP_READ_ONLY));
    KlyClipEdit *be = kly_clip_edit_clip(&baked);
    KLY_EXPECT(kly_clip_edit_set_key(be, "bone:Arm.rot", 0, kly_keyframe(3.0f, 1.0f)) >= 0);
    KLY_EXPECT(kly_clip_edit_set_handle(be, "bone:Arm.rot", 0, 3.0f, 0, KLY_HANDLE_FREE, 2.9f, 0.5f));
    KLY_EXPECT(kly_clip_edit_set_extrapolation(be, "bone:Arm.rot", 0, KLY_EXTRAP_LINEAR));
    kly_clip_edit_end(be);
    const KlyChannel *ba = &baked.channels.data[kly_clip_find_channel(&baked, "bone:Arm.rot", 0)];
    KLY_EXPECT_NEAR(ba->curve.keys[ba->curve.key_count - 1].left_value, 0.5, 1e-6);

    kly_clip_free(&baked);
    kly_clip_free(&eff);
    kly_clip_free(&src2);
    kly_clip_free(&layer2);
    kly_sb_free(&t);
    kly_clip_free(&layer);
    kly_clip_free(&src);
}

KLY_TEST(anim_clip_layer_modes) {
    KlyClip src;
    import_source(&src, 1.0f);
    const char *text = "kanim version=1 source=0xabc {\n"
                       "  channel \"bone:Arm.rot\" index=0 mode=\"replace\" { key 0 5 interp=\"linear\"; key 1 6 interp=\"linear\" }\n"
                       "  channel \"bone:Leg.loc\" index=1 offset=2.0 shift=1.0\n"
                       "  channel \"morph:smile\" index=0 extrapolation=\"linear\" { delete 2.0; key 1 0.25 interp=\"linear\" }\n"
                       "  channel \"morph:new\" index=0 { key 0 1 }\n"
                       "}\n";
    KlyClip layer, eff;
    KlyStrBuf err = { 0 };
    KLY_REQUIRE(kly_clip_from_text(kly_str(text), &layer, &err));
    KLY_REQUIRE(kly_clip_apply_layer(&src, &layer, &eff));
    KLY_EXPECT_NEAR(eval(&eff, "bone:Arm.rot", 0, 0.5f), 5.5, 1e-5);
    KLY_EXPECT_NEAR(eval(&eff, "bone:Leg.loc", 1, 1.0f), 3.0, 1e-5);
    const KlyChannel *leg = &eff.channels.data[kly_clip_find_channel(&eff, "bone:Leg.loc", 1)];
    KLY_EXPECT_NEAR(leg->curve.keys[0].time, 1.0, 1e-6);
    /* smile: keys 0 -> 0, 1 -> 0.25, linear extrapolation beyond */
    KLY_EXPECT_NEAR(eval(&eff, "morph:smile", 0, 2.0f), 0.5, 1e-5);
    KLY_EXPECT_NEAR(eval(&eff, "morph:new", 0, 3.0f), 1.0, 1e-5);
    kly_clip_free(&eff);
    kly_clip_free(&layer);
    kly_clip_free(&src);
    kly_sb_free(&err);
}

KLY_TEST(anim_clip_save_load_file) {
    KlyClip c;
    build_clip(&c);
    char path[512];
    snprintf(path, sizeof path, "%s/wave.kanim", kly_test_tmpdir());
    KLY_REQUIRE(kly_clip_save(&c, path));
    KlyClip r;
    KLY_REQUIRE(kly_clip_load(path, &r));
    KLY_EXPECT(kly_clip_equal(&c, &r));
    kly_clip_free(&r);
    kly_clip_free(&c);
}

/* Keyframe types (dope sheet labels) round-trip; modifier stacks edited
 * through a layer replace the source's and survive a reimport. */
KLY_TEST(anim_clip_key_types_and_layer_mods) {
    KlyClip c;
    kly_clip_init(&c, "types");
    c.guid = 0x77;
    KlyChannel *ch = kly_clip_channel(&c, "loc", 0);
    KlyKeyframe k = kly_keyframe(0, 0);
    k.type = KLY_KEY_BREAKDOWN;
    kly_fcurve_insert(&ch->curve, k);
    k = kly_keyframe(1, 1);
    k.type = KLY_KEY_EXTREME;
    kly_fcurve_insert(&ch->curve, k);
    kly_fcurve_insert(&ch->curve, kly_keyframe(2, 0));
    KlyStrBuf text = { 0 };
    kly_clip_to_text(&c, &text);
    KLY_EXPECT(strstr(kly_sb_cstr(&text), "type=\"breakdown\"") != NULL);
    KlyClip back;
    KlyStrBuf err = { 0 };
    KLY_REQUIRE(kly_clip_from_text(kly_sb_str(&text), &back, &err));
    KLY_EXPECT_EQ_INT(back.channels.data[0].curve.keys[0].type, KLY_KEY_BREAKDOWN);
    KLY_EXPECT_EQ_INT(back.channels.data[0].curve.keys[1].type, KLY_KEY_EXTREME);
    KLY_EXPECT_EQ_INT(back.channels.data[0].curve.keys[2].type, KLY_KEY_KEYFRAME);
    KLY_EXPECT(kly_clip_equal(&c, &back));
    KlyClip bad;
    KLY_EXPECT(!kly_clip_from_text(kly_str("kanim version=1 { channel \"loc\" index=0 { key 0 0 type=\"bogus\" } }"), &bad, &err));
    kly_clip_free(&bad); /* failed reads leave an empty clip */
    for (int i = 0; i < KLY_KEY_TYPE_COUNT; i++) {
        KlyKeyType t;
        KLY_EXPECT(kly_key_type_parse(kly_key_type_name((KlyKeyType)i), &t) && t == (KlyKeyType)i);
    }
    kly_clip_free(&back);
    kly_sb_free(&text);

    /* modifiers through a layer */
    KlyClip src, layer;
    import_source(&src, 1.0f);
    kly_clip_layer_init(&layer, &src);
    KlyClipEdit *e = kly_clip_edit_layer(&src, &layer);
    KlyFCurveMod mods[2] = { kly_fcurve_mod(KLY_FMOD_GENERATOR), kly_fcurve_mod(KLY_FMOD_LIMITS) };
    mods[0].generator.order = 1;
    mods[0].generator.coeffs[0] = 0.5f, mods[0].generator.coeffs[1] = 0.0f;
    mods[0].flags |= KLY_FMOD_ADDITIVE;
    mods[1].flags |= KLY_FMOD_LIMIT_VMAX;
    mods[1].limits.vmax = 1.25f;
    KLY_EXPECT(kly_clip_edit_set_mods(e, "bone:Arm.rot", 0, mods, 2));
    KLY_EXPECT(!kly_clip_edit_set_mods(e, "bone:Nope.rot", 0, mods, 1));
    const KlyClip *r = kly_clip_edit_result(e);
    KLY_EXPECT_NEAR(eval(r, "bone:Arm.rot", 0, 1.0f), 1.25, 1e-5); /* 1 + 0.5 limited to 1.25 */
    KLY_EXPECT_NEAR(eval(r, "bone:Arm.rot", 0, 0.5f), 1.0, 1e-5);
    kly_clip_edit_end(e);
    KLY_EXPECT(src.channels.data[0].curve.mod_count == 0); /* the source is untouched */
    /* the layer's text keeps them; a reimported source gets them again */
    kly_sb_free(&text);
    kly_clip_to_text(&layer, &text);
    KlyClip layer2, src2, eff;
    KLY_REQUIRE(kly_clip_from_text(kly_sb_str(&text), &layer2, &err));
    import_source(&src2, 0.5f);
    KLY_REQUIRE(kly_clip_apply_layer(&src2, &layer2, &eff));
    KLY_EXPECT_NEAR(eval(&eff, "bone:Arm.rot", 0, 1.0f), 1.0, 1e-5); /* 0.5 + 0.5 */
    /* an empty stack clears the source's modifiers */
    e = kly_clip_edit_layer(&src2, &layer2);
    KLY_EXPECT(kly_clip_edit_set_mods(e, "bone:Arm.rot", 0, NULL, 0));
    KLY_EXPECT_NEAR(eval(kly_clip_edit_result(e), "bone:Arm.rot", 0, 1.0f), 0.5, 1e-5);
    kly_clip_edit_end(e);
    /* direct edits of an editable clip */
    e = kly_clip_edit_clip(&c);
    KLY_EXPECT(kly_clip_edit_set_mods(e, "loc", 0, &mods[1], 1));
    KLY_EXPECT_EQ_INT(c.channels.data[0].curve.mod_count, 1);
    kly_clip_edit_end(e);
    kly_clip_free(&eff);
    kly_clip_free(&src2);
    kly_clip_free(&layer2);
    kly_clip_free(&layer);
    kly_clip_free(&src);
    kly_clip_free(&c);
    kly_sb_free(&text);
    kly_sb_free(&err);
}

/* ---- the Blender add-on's output (tools/blender) ---- */

#include "fixtures/blender/wave_kanim.h"

static float clip_eval(const KlyClip *c, const char *path, uint32_t index, float t) {
    int32_t i = kly_clip_find_channel(c, path, index);
    return i < 0 ? NAN : kly_fcurve_eval(&c->channels.data[i].curve, t);
}

static const KlyKeyframe *clip_key(const KlyClip *c, const char *path, uint32_t index, uint32_t k) {
    int32_t i = kly_clip_find_channel(c, path, index);
    return i < 0 || k >= c->channels.data[i].curve.key_count ? NULL : &c->channels.data[i].curve.keys[k];
}

/* The exporter's sample action (tools/blender/tests/test_convert.py, which
 * keeps this fixture current) reads back with the engine's conventions:
 * seconds, quaternions x y z w, absolute parent-relative bone channels
 * (kly_clip_convert_rest turns them back into the Blender channels, +Y
 * up), Blender's keyframe settings and modifiers; and writes back to the
 * same clip. */
KLY_TEST(anim_clip_blender_addon_output) {
    KlyClip c;
    KlyStrBuf err = { 0 };
    KLY_REQUIRE(kly_clip_from_text(kly_str(BLENDER_WAVE_KANIM), &c, &err));
    kly_sb_free(&err);
    KLY_EXPECT_EQ_U64(c.guid, 0x5a17e);
    KLY_EXPECT_NEAR(c.fps, 24, 0);
    KLY_EXPECT_NEAR(c.end, 2, 0);
    KLY_EXPECT_EQ_INT(c.channels.len, 16);
    KLY_REQUIRE(c.markers.len == 1 && c.events.len == 1);
    KLY_EXPECT_NEAR(c.markers.data[0].time, 0.5, 0);
    KLY_EXPECT(strcmp(c.events.data[0].name, "wave_peak") == 0);
    /* frame 25 of 24 fps from frame 1 is t = 1: the arm at rest * 90 degrees about X */
    float h = 0.5f;
    KLY_EXPECT_NEAR(clip_eval(&c, "bone:Arm.rot", 0, 1), h, 1e-6);
    KLY_EXPECT_NEAR(clip_eval(&c, "bone:Arm.rot", 1, 1), h, 1e-6);
    KLY_EXPECT_NEAR(clip_eval(&c, "bone:Arm.rot", 2, 1), -h, 1e-6);
    KLY_EXPECT_NEAR(clip_eval(&c, "bone:Arm.rot", 3, 1), h, 1e-6);
    /* keyframe settings */
    const KlyKeyframe *k = clip_key(&c, "loc", 2, 1);
    KLY_REQUIRE(k);
    KLY_EXPECT_EQ_INT(k->interp, KLY_INTERP_BACK);
    KLY_EXPECT_EQ_INT(k->easing, KLY_EASE_OUT);
    KLY_EXPECT_NEAR(k->back, 2.5, 1e-6);
    k = clip_key(&c, "loc", 2, 2);
    KLY_REQUIRE(k);
    KLY_EXPECT_EQ_INT(k->interp, KLY_INTERP_ELASTIC);
    KLY_EXPECT_NEAR(k->amplitude, 1.2, 1e-6);
    KLY_EXPECT_NEAR(k->period, 0.25, 1e-6);
    KLY_EXPECT_EQ_INT(k->type, KLY_KEY_BREAKDOWN);
    k = clip_key(&c, "loc", 2, 0);
    KLY_REQUIRE(k);
    KLY_EXPECT_EQ_INT(k->left_type, KLY_HANDLE_FREE);
    KLY_EXPECT_NEAR(k->left_time, -1.0 / 3.0, 1e-6);
    KLY_EXPECT_NEAR(k->right_time, 1.0 / 3.0, 1e-6);
    k = clip_key(&c, "morph:Smile", 0, 0);
    KLY_REQUIRE(k);
    KLY_EXPECT_EQ_INT(k->interp, KLY_INTERP_SINE);
    KLY_EXPECT_EQ_INT(k->easing, KLY_EASE_IN_OUT);
    int32_t li = kly_clip_find_channel(&c, "loc", 2);
    KLY_REQUIRE(li >= 0 && c.channels.data[li].curve.mod_count == 1);
    const KlyFCurveMod *m = &c.channels.data[li].curve.mods[0];
    KLY_EXPECT_EQ_INT(m->type, KLY_FMOD_NOISE);
    KLY_EXPECT_EQ_INT(m->noise.blend, KLY_NOISE_ADD);
    KLY_EXPECT_NEAR(m->noise.scale, 0.5, 1e-6);
    KLY_EXPECT_NEAR(m->noise.strength, -0.1, 1e-6);
    int32_t pi = kly_clip_find_channel(&c, "TestLamp.intensity", 0);
    KLY_REQUIRE(pi >= 0 && c.channels.data[pi].curve.mod_count == 2);
    m = &c.channels.data[pi].curve.mods[1];
    KLY_EXPECT_EQ_INT(m->type, KLY_FMOD_GENERATOR);
    KLY_EXPECT(m->flags & KLY_FMOD_ADDITIVE);
    KLY_EXPECT_NEAR(m->generator.coeffs[0], 1.5, 1e-6);
    KLY_EXPECT_NEAR(m->generator.coeffs[1], 12, 1e-6);
    /* the custom property: 1 -> 3 over 0.5 s, then + 1.5 + 12 t (additive generator) */
    KLY_EXPECT_NEAR(clip_eval(&c, "TestLamp.intensity", 0, 0.25f), 2.0f + 1.5f + 3.0f, 1e-5);
    /* writes back to the same clip */
    KlyStrBuf text = { 0 };
    kly_clip_to_text(&c, &text);
    KlyClip back;
    KLY_REQUIRE(kly_clip_from_text(kly_str(kly_sb_cstr(&text)), &back, NULL));
    KLY_EXPECT(kly_clip_equal(&c, &back));
    kly_clip_free(&back);
    kly_sb_free(&text);
    /* absolute channels: the Blender rests turned +Y up (Arm: (0, 0, 1) and
     * 90 degrees about Z -> (0, 1, 0) and 90 degrees about Y; Forearm:
     * (0, 0.5, 0) scaled 2 -> (0, 0, -0.5)); converting back gives Blender's
     * channels in the same axes */
    float s2 = sqrtf(0.5f);
    KlyBoneDesc bones[2] = {
        { "Arm", -1, { { 0, 1, 0 }, { 0, s2, 0, s2 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "Forearm", 0, { { 0, 0, -0.5f }, { 0, 0, 0, 1 }, { 2, 2, 2 } }, { 0 }, 0, 0 },
    };
    KlySkeleton *skel = kly_skeleton_create(bones, 2);
    KlyClip rel;
    kly_clip_copy(&rel, &c);
    uint32_t skipped = 9;
    KLY_EXPECT_EQ_INT(kly_clip_convert_rest(&rel, skel, false, 0, &skipped), 4);
    KLY_EXPECT_EQ_INT(skipped, 0);
    /* 90 degrees about X at t = 1 (identity at 0 and 2) */
    KLY_EXPECT_NEAR(clip_eval(&rel, "bone:Arm.rot", 0, 1), s2, 1e-5);
    KLY_EXPECT_NEAR(clip_eval(&rel, "bone:Arm.rot", 1, 1), 0, 1e-5);
    KLY_EXPECT_NEAR(clip_eval(&rel, "bone:Arm.rot", 3, 1), s2, 1e-5);
    KLY_EXPECT_NEAR(clip_eval(&rel, "bone:Arm.rot", 3, 2), 1, 1e-5);
    /* Blender location y 0.5 at the end is -z here */
    KLY_EXPECT_NEAR(clip_eval(&rel, "bone:Arm.loc", 0, 2), 0, 1e-5);
    KLY_EXPECT_NEAR(clip_eval(&rel, "bone:Arm.loc", 2, 2), -0.5, 1e-5);
    KLY_EXPECT_NEAR(clip_eval(&rel, "bone:Forearm.scale", 0, 2), 1.5, 1e-5);
    KLY_EXPECT_NEAR(clip_eval(&rel, "bone:Forearm.scale", 1, 2), 1, 1e-5);
    /* Blender's z angle in XYZ is the y angle of XZY */
    KLY_EXPECT_NEAR(clip_eval(&rel, "bone:Forearm.euler", 1, 1), 0.5, 1e-5);
    kly_clip_free(&rel);
    /* sampled on a rig: the quaternion order x y z w */
    KlyRig *rig = kly_rig_create(&(KlyRigDesc){ skel, NULL, 0 });
    KlyClipBinding *b = kly_clip_bind(&c, rig, &(KlyBindDesc){ -1, 0 });
    KlyPose pose;
    kly_pose_init(&pose, rig);
    kly_clip_sample(b, 1.0f, &pose, NULL);
    KlyQuat q = kly_quat_norm(pose.local[0].rot);
    KLY_EXPECT_NEAR(q.x, 0.5, 1e-5);
    KLY_EXPECT_NEAR(q.z, -0.5, 1e-5);
    KLY_EXPECT_NEAR(q.w, 0.5, 1e-5);
    kly_pose_free(&pose);
    kly_clip_binding_destroy(b);
    kly_rig_destroy(rig);
    kly_skeleton_destroy(skel);
    kly_clip_free(&c);
}
