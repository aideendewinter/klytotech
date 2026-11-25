/* Curves: Blender's interpolation, easing, handles, extrapolation and
 * modifiers. Expected values are worked out by hand from the formulas
 * (comments show the derivation) or computed independently in double. */
#include "kly_test.h"
#include "kly/anim_curve.h"

#include <math.h>

static KlyFCurve curve2(float t0, float v0, float t1, float v1, KlyInterp interp, KlyEasing easing) {
    KlyFCurve c;
    kly_fcurve_init(&c);
    kly_fcurve_insert(&c, kly_keyframe_interp(t0, v0, interp, easing));
    kly_fcurve_insert(&c, kly_keyframe_interp(t1, v1, interp, easing));
    return c;
}

static float ease01(KlyInterp i, KlyEasing e, float t) {
    KlyFCurve c = curve2(0, 0, 1, 10, i, e);
    float v = kly_fcurve_eval(&c, t);
    kly_fcurve_free(&c);
    return v;
}

KLY_TEST(anim_curve_constant_linear) {
    KlyFCurve c = curve2(0, 1, 1, 5, KLY_INTERP_CONSTANT, KLY_EASE_AUTO);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 0.99f), 1.0, 1e-6);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 1.0f), 5.0, 1e-6);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, -3.0f), 1.0, 1e-6);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 7.0f), 5.0, 1e-6);
    kly_fcurve_free(&c);
    c = curve2(0, 0, 2, 10, KLY_INTERP_LINEAR, KLY_EASE_AUTO);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 0.5f), 2.5, 1e-6);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 1.5f), 7.5, 1e-6);
    /* linear extrapolation of a linear key follows the neighbouring key */
    c.extrapolation = KLY_EXTRAP_LINEAR;
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 3.0f), 15.0, 1e-5);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, -1.0f), -5.0, 1e-5);
    kly_fcurve_free(&c);
}

KLY_TEST(anim_curve_easing_table) {
    /* begin 0, change 10, duration 1 */
    /* quad in: c t^2 = 2.5; out: -c t (t - 2) = 7.5 */
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_QUAD, KLY_EASE_IN, 0.5f), 2.5, 1e-5);
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_QUAD, KLY_EASE_OUT, 0.5f), 7.5, 1e-5);
    /* auto easing of quad is ease-in */
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_QUAD, KLY_EASE_AUTO, 0.5f), 2.5, 1e-5);
    /* quad in-out at 0.75: t' = 1.5 -> 0.5; -c/2 (0.5 (0.5 - 2) - 1) = 8.75 */
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_QUAD, KLY_EASE_IN_OUT, 0.75f), 8.75, 1e-5);
    /* cubic in-out at 0.25: c/2 (0.5)^3 = 0.625 */
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_CUBIC, KLY_EASE_IN_OUT, 0.25f), 0.625, 1e-5);
    /* cubic out at 0.5: c ((-0.5)^3 + 1) = 8.75 */
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_CUBIC, KLY_EASE_OUT, 0.5f), 8.75, 1e-5);
    /* quart in 0.5: 0.625; quart out 0.5: -c((-0.5)^4 - 1) = 9.375 */
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_QUART, KLY_EASE_IN, 0.5f), 0.625, 1e-5);
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_QUART, KLY_EASE_OUT, 0.5f), 9.375, 1e-5);
    /* quint in 0.5: 0.3125; quint in-out 0.75: t' = 1.5 - 2 = -0.5: c/2((-0.5)^5 + 2) = 9.84375 */
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_QUINT, KLY_EASE_IN, 0.5f), 0.3125, 1e-5);
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_QUINT, KLY_EASE_IN_OUT, 0.75f), 9.84375, 1e-5);
    /* sine in 0.5: 10 (1 - cos(pi/4)) = 2.9289322; out: 10 sin(pi/4) = 7.0710678; in-out 0.25: 5 (1 - cos(pi/4)) */
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_SINE, KLY_EASE_IN, 0.5f), 2.9289322, 1e-5);
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_SINE, KLY_EASE_OUT, 0.5f), 7.0710678, 1e-5);
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_SINE, KLY_EASE_IN_OUT, 0.25f), 1.4644661, 1e-5);
    /* expo in 0.5: 10 * 2^-5 = 0.3125; out: 10 (1 - 2^-5) = 9.6875 */
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_EXPO, KLY_EASE_IN, 0.5f), 0.3125, 1e-5);
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_EXPO, KLY_EASE_OUT, 0.5f), 9.6875, 1e-5);
    /* circ in 0.5: 10 (1 - sqrt(0.75)) = 1.3397460; out: 10 sqrt(0.75) = 8.6602540 */
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_CIRC, KLY_EASE_IN, 0.5f), 1.3397460, 1e-5);
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_CIRC, KLY_EASE_OUT, 0.5f), 8.6602540, 1e-5);
    /* back out 0.5 (s = 1.70158): t = -0.5: 10 (0.25 (2.70158 * -0.5 + 1.70158) + 1) = 10.876975;
     * auto easing of back is ease-out */
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_BACK, KLY_EASE_OUT, 0.5f), 10.876975, 1e-4);
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_BACK, KLY_EASE_AUTO, 0.5f), 10.876975, 1e-4);
    /* back in 0.5: 10 * 0.25 * (2.70158 * 0.5 - 1.70158) = -0.876975 */
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_BACK, KLY_EASE_IN, 0.5f), -0.876975, 1e-4);
    /* bounce out 0.5: 0.5 < 2/2.75; t -= 1.5/2.75 -> -0.0454545; 10 (7.5625 t^2 + 0.75) = 7.65625 */
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_BOUNCE, KLY_EASE_OUT, 0.5f), 7.65625, 1e-4);
    /* bounce in 0.5 = 10 - bounce_out(0.5) = 2.34375 */
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_BOUNCE, KLY_EASE_IN, 0.5f), 2.34375, 1e-4);
    /* bounce out 0.2: 10 * 7.5625 * 0.04 = 3.025 */
    KLY_EXPECT_NEAR(ease01(KLY_INTERP_BOUNCE, KLY_EASE_OUT, 0.2f), 3.025, 1e-4);
    /* every easing hits its end points */
    for (int i = KLY_INTERP_SINE; i < KLY_INTERP_COUNT; i++)
        for (int e = 0; e < KLY_EASE_COUNT; e++) {
            KLY_EXPECT_NEAR(ease01((KlyInterp)i, (KlyEasing)e, 0.0f), 0.0, 1e-4);
            KLY_EXPECT_NEAR(ease01((KlyInterp)i, (KlyEasing)e, 1.0f), 10.0, 1e-4);
        }
}

KLY_TEST(anim_curve_elastic) {
    /* elastic out, change 10, amplitude 0.8 (< change), period 0.3 (= 0.3 * duration):
     * s = p/4, f = 0.8/10 (elastic blend, |t d| > s), value = f * 10 * 2^(-10 t) * sin((t - s) 2pi / p) + 10 */
    KlyFCurve c = curve2(0, 0, 1, 10, KLY_INTERP_ELASTIC, KLY_EASE_OUT);
    c.keys[0].amplitude = 0.8f;
    c.keys[0].period = 0.3f;
    double t = -0.5, p = 0.3, s = p / 4, f = 0.08;
    double expect = f * (10.0 * pow(2.0, 10 * t) * sin((t - s) * 2 * 3.14159265358979 / p)) + 10.0;
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 0.5f), expect, 1e-4);
    /* amplitude above the change: s = p / 2pi * asin(c / a), f = 1 */
    c.keys[0].amplitude = 20.0f;
    s = p / (2 * 3.14159265358979) * asin(10.0 / 20.0);
    expect = 20.0 * pow(2.0, 10 * t) * sin((t - s) * 2 * 3.14159265358979 / p) + 10.0;
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 0.5f), expect, 1e-4);
    kly_fcurve_free(&c);
}

/* Independent bezier: solve x(u) = t by bisection in double. */
static double bez1(double p0, double p1, double p2, double p3, double u) {
    double iu = 1 - u;
    return iu * iu * iu * p0 + 3 * iu * iu * u * p1 + 3 * iu * u * u * p2 + u * u * u * p3;
}
static double bezier_ref(const double x[4], const double y[4], double t) {
    double lo = 0, hi = 1;
    for (int i = 0; i < 100; i++) {
        double m = 0.5 * (lo + hi);
        if (bez1(x[0], x[1], x[2], x[3], m) < t) lo = m;
        else hi = m;
    }
    return bez1(y[0], y[1], y[2], y[3], 0.5 * (lo + hi));
}

KLY_TEST(anim_curve_auto_handles_classic) {
    /* Keys (0,0) (1,1) (2,0), auto handles, smoothing None, constant extrapolation.
     * Middle key: tvec = (1,1)/1 + (1,-1)/1 = (2, 0); len = 2 * 2.5614;
     * handle offset = tvec * dx / len = (0.390411, 0). End keys: flattened. */
    KlyFCurve c;
    kly_fcurve_init(&c);
    c.smoothing = KLY_SMOOTH_NONE;
    float vals[3] = { 0, 1, 0 };
    for (int i = 0; i < 3; i++) {
        KlyKeyframe k = kly_keyframe((float)i, vals[i]);
        k.left_type = k.right_type = KLY_HANDLE_AUTO;
        kly_fcurve_push(&c, k);
    }
    kly_fcurve_finish(&c);
    const double off = 2.0 / (2.0 * 2.5614);
    KLY_EXPECT_NEAR(c.keys[1].left_time, 1 - off, 1e-5);
    KLY_EXPECT_NEAR(c.keys[1].left_value, 1, 1e-6);
    KLY_EXPECT_NEAR(c.keys[1].right_time, 1 + off, 1e-5);
    KLY_EXPECT_NEAR(c.keys[0].right_time, off, 1e-5);
    KLY_EXPECT_NEAR(c.keys[0].right_value, 0, 1e-6);
    /* symmetric segment: f(0.5) = 0.5 exactly */
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 0.5f), 0.5, 1e-5);
    double x[4] = { 0, off, 1 - off, 1 }, y[4] = { 0, 0, 1, 1 };
    for (float t = 0.05f; t < 1.0f; t += 0.1f) KLY_EXPECT_NEAR(kly_fcurve_eval(&c, t), bezier_ref(x, y, t), 2e-5);
    kly_fcurve_free(&c);

    /* Auto vs auto-clamped on (0,0) (1,0.9) (2,1): tvec = (1,0.1) + (1,0.9) = (2,1);
     * right handle = (1 + 0.390411, 0.9 + 0.195205) = (1.390411, 1.095205), above the
     * next key: auto-clamped clamps it to 1 and mirrors the left: 0.9 - 0.1 = 0.8. */
    float v2[3] = { 0, 0.9f, 1 };
    for (int pass = 0; pass < 2; pass++) {
        kly_fcurve_init(&c);
        c.smoothing = KLY_SMOOTH_NONE;
        for (int i = 0; i < 3; i++) {
            KlyKeyframe k = kly_keyframe((float)i, v2[i]);
            k.left_type = k.right_type = pass ? KLY_HANDLE_AUTO_CLAMPED : KLY_HANDLE_AUTO;
            kly_fcurve_push(&c, k);
        }
        kly_fcurve_finish(&c);
        if (!pass) {
            KLY_EXPECT_NEAR(c.keys[1].right_value, 0.9 + off * 0.5, 1e-5);
            KLY_EXPECT_NEAR(c.keys[1].left_value, 0.9 - off * 0.5, 1e-5);
        } else {
            KLY_EXPECT_NEAR(c.keys[1].right_value, 1.0, 1e-6);
            KLY_EXPECT_NEAR(c.keys[1].left_value, 0.8, 1e-5);
        }
        kly_fcurve_free(&c);
    }
}

KLY_TEST(anim_curve_vector_aligned_free) {
    KlyFCurve c;
    kly_fcurve_init(&c);
    c.smoothing = KLY_SMOOTH_NONE;
    kly_fcurve_push(&c, kly_keyframe(0, 0));
    kly_fcurve_push(&c, kly_keyframe(3, 3));
    kly_fcurve_push(&c, kly_keyframe(6, 0));
    c.keys[1].left_type = c.keys[1].right_type = KLY_HANDLE_VECTOR;
    kly_fcurve_finish(&c);
    /* vector handles point a third of the way to the neighbours */
    KLY_EXPECT_NEAR(c.keys[1].left_time, 2, 1e-6);
    KLY_EXPECT_NEAR(c.keys[1].left_value, 2, 1e-6);
    KLY_EXPECT_NEAR(c.keys[1].right_time, 4, 1e-6);
    KLY_EXPECT_NEAR(c.keys[1].right_value, 2, 1e-6);
    /* dragging a handle makes it aligned (the other follows, keeping its length) */
    kly_fcurve_set_handle(&c, 1, 1, KLY_HANDLE_AUTO, 4, 4);
    KLY_EXPECT_EQ_INT(c.keys[1].right_type, KLY_HANDLE_ALIGNED);
    KLY_EXPECT_EQ_INT(c.keys[1].left_type, KLY_HANDLE_VECTOR);
    kly_fcurve_set_handle(&c, 1, 0, KLY_HANDLE_ALIGNED, NAN, NAN);
    kly_fcurve_set_handle(&c, 1, 1, KLY_HANDLE_ALIGNED, 4, 4);
    /* left = key - (right - key) * |left| / |right| : direction (-1,-1) */
    float dx = c.keys[1].left_time - 3, dy = c.keys[1].left_value - 3;
    KLY_EXPECT_NEAR(dx, dy, 1e-5);
    KLY_EXPECT(dx < 0);
    /* free handles stay where they are put */
    kly_fcurve_set_handle(&c, 1, 0, KLY_HANDLE_FREE, 2.5f, 9.0f);
    kly_fcurve_recalc_handles(&c);
    KLY_EXPECT_NEAR(c.keys[1].left_value, 9.0, 1e-6);
    kly_fcurve_free(&c);
}

/* Second derivative in time at the ends of a segment whose handles sit at
 * 1/3 and 2/3 (x linear in u): y''(u) / dx^2. */
static double accel_end(const KlyKeyframe *a, const KlyKeyframe *b) {
    double dx = b->time - a->time;
    return 6.0 * (b->value - 2.0 * b->left_value + a->right_value) / (dx * dx);
}
static double accel_start(const KlyKeyframe *a, const KlyKeyframe *b) {
    double dx = b->time - a->time;
    return 6.0 * (b->left_value - 2.0 * a->right_value + a->value) / (dx * dx);
}

KLY_TEST(anim_curve_continuous_acceleration) {
    /* Blender's default smoothing: handles at a third of each interval, and
     * the y components solved so acceleration is continuous at every free
     * auto key and zero at free ends. */
    KlyFCurve c;
    kly_fcurve_init(&c);
    KLY_EXPECT_EQ_INT(c.smoothing, KLY_SMOOTH_CONT_ACCEL);
    c.extrapolation = KLY_EXTRAP_LINEAR;
    float t[5] = { 0, 1, 2.5f, 3, 5 }, v[5] = { 0, 2, 1, 3, 0 };
    for (int i = 0; i < 5; i++) {
        KlyKeyframe k = kly_keyframe(t[i], v[i]);
        k.left_type = k.right_type = KLY_HANDLE_AUTO;
        kly_fcurve_push(&c, k);
    }
    kly_fcurve_finish(&c);
    for (int i = 0; i + 1 < 5; i++) {
        double dx = t[i + 1] - t[i];
        KLY_EXPECT_NEAR(c.keys[i].right_time - c.keys[i].time, dx / 3, 1e-5);
        KLY_EXPECT_NEAR(c.keys[i + 1].time - c.keys[i + 1].left_time, dx / 3, 1e-5);
    }
    for (int i = 1; i + 1 < 5; i++) {
        /* C1: equal slopes either side */
        double sl = (c.keys[i].value - c.keys[i].left_value) / (c.keys[i].time - c.keys[i].left_time);
        double sr = (c.keys[i].right_value - c.keys[i].value) / (c.keys[i].right_time - c.keys[i].time);
        KLY_EXPECT_NEAR(sl, sr, 1e-4);
        /* C2 */
        KLY_EXPECT_NEAR(accel_end(&c.keys[i - 1], &c.keys[i]), accel_start(&c.keys[i], &c.keys[i + 1]), 2e-3);
    }
    KLY_EXPECT_NEAR(accel_start(&c.keys[0], &c.keys[1]), 0.0, 2e-3);
    KLY_EXPECT_NEAR(accel_end(&c.keys[3], &c.keys[4]), 0.0, 2e-3);
    kly_fcurve_free(&c);

    /* Auto-clamped keeps extremes flat and handles within the neighbours. */
    kly_fcurve_init(&c);
    for (int i = 0; i < 5; i++) kly_fcurve_insert(&c, kly_keyframe(t[i], v[i]));
    for (int i = 1; i < 4; i++) {
        KLY_EXPECT_NEAR(c.keys[i].left_value, v[i], 1e-6);
        KLY_EXPECT_NEAR(c.keys[i].right_value, v[i], 1e-6);
    }
    for (float x = 0; x <= 5; x += 0.05f) {
        float y = kly_fcurve_eval(&c, x);
        KLY_EXPECT(y >= -1e-4f && y <= 3.0001f);
    }
    kly_fcurve_free(&c);
}

KLY_TEST(anim_curve_extrapolation) {
    KlyFCurve c;
    kly_fcurve_init(&c);
    c.smoothing = KLY_SMOOTH_NONE;
    c.extrapolation = KLY_EXTRAP_LINEAR;
    kly_fcurve_push(&c, kly_keyframe(0, 0));
    kly_fcurve_push(&c, kly_keyframe(1, 1));
    kly_fcurve_finish(&c);
    /* bezier ends extrapolate along their handles: first key's handle is
     * (-0.3904, -0.3904) from (0,0): slope 1 */
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, -2.0f), -2.0, 1e-4);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 3.0f), 3.0, 1e-4);
    c.extrapolation = KLY_EXTRAP_CONSTANT;
    kly_fcurve_recalc_handles(&c);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, -2.0f), 0.0, 1e-6);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 3.0f), 1.0, 1e-6);
    kly_fcurve_free(&c);

    /* cyclic: repeats; cyclic offset adds (last - first) per cycle */
    kly_fcurve_init(&c);
    c.extrapolation = KLY_EXTRAP_CYCLIC;
    kly_fcurve_insert(&c, kly_keyframe_interp(0, 0, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(&c, kly_keyframe_interp(1, 2, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(&c, kly_keyframe_interp(2, 0, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    KLY_EXPECT(kly_fcurve_is_cyclic(&c));
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 2.5f), 1.0, 1e-5);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 7.25f), 1.5, 1e-5); /* 7.25 = 3 cycles + 1.25 */
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, -0.5f), 1.0, 1e-5);
    kly_fcurve_free(&c);
    kly_fcurve_init(&c);
    c.extrapolation = KLY_EXTRAP_CYCLIC_OFFSET;
    kly_fcurve_insert(&c, kly_keyframe_interp(0, 0, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(&c, kly_keyframe_interp(1, 2, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 1.5f), 3.0, 1e-5);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 2.5f), 5.0, 1e-5);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, -0.5f), -1.0, 1e-5);
    kly_fcurve_free(&c);

    /* cycle-aware auto handles: the end keys see the other end's neighbour
     * (curve (0,0) (1,1) (2,0) cyclic: the first key is a minimum between
     * values 1 and 1, so its auto-clamped handles are flat, and the curve is
     * smooth across the wrap) */
    kly_fcurve_init(&c);
    c.extrapolation = KLY_EXTRAP_CYCLIC;
    kly_fcurve_insert(&c, kly_keyframe(0, 0));
    kly_fcurve_insert(&c, kly_keyframe(1, 1));
    kly_fcurve_insert(&c, kly_keyframe(2, 0));
    float d0 = kly_fcurve_eval(&c, 2.0f) - kly_fcurve_eval(&c, 1.999f);
    float d1 = kly_fcurve_eval(&c, 2.001f) - kly_fcurve_eval(&c, 2.0f);
    KLY_EXPECT_NEAR(d0, d1, 1e-4);
    kly_fcurve_free(&c);
}

KLY_TEST(anim_curve_modifiers) {
    KlyFCurve c;
    kly_fcurve_init(&c);
    /* generator alone (no keys): 2 + 3t */
    KlyFCurveMod g = kly_fcurve_mod(KLY_FMOD_GENERATOR);
    g.generator.coeffs[0] = 2, g.generator.coeffs[1] = 3;
    kly_fcurve_add_mod(&c, &g);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 2.0f), 8.0, 1e-5);
    /* factorised: (1 t + 2)(2 t - 1) at 3 = 25 */
    c.mods[0].flags = KLY_FMOD_FACTORISED;
    c.mods[0].generator.order = 2;
    float fc[4] = { 1, 2, 2, -1 };
    memcpy(c.mods[0].generator.coeffs, fc, sizeof fc);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 3.0f), 25.0, 1e-4);
    kly_fcurve_free(&c);

    /* linear 0..10 over 1s, stepped every 0.25 s */
    c = curve2(0, 0, 1, 10, KLY_INTERP_LINEAR, KLY_EASE_AUTO);
    KlyFCurveMod st = kly_fcurve_mod(KLY_FMOD_STEPPED);
    st.stepped.step = 0.25f;
    kly_fcurve_add_mod(&c, &st);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 0.6f), 5.0, 1e-5);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 0.74f), 5.0, 1e-5);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 0.76f), 7.5, 1e-5);
    /* influence 0.5 blends the stepped time with the real one: t = 0.5*0.5 + 0.5*0.6 */
    c.mods[0].flags |= KLY_FMOD_USE_INFLUENCE;
    c.mods[0].influence = 0.5f;
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 0.6f), 5.5, 1e-4);
    kly_fcurve_remove_mod(&c, 0);
    /* limits: value clamped to [2, 6], time clamped to <= 0.5 */
    KlyFCurveMod lim = kly_fcurve_mod(KLY_FMOD_LIMITS);
    lim.flags = KLY_FMOD_LIMIT_VMIN | KLY_FMOD_LIMIT_VMAX;
    lim.limits.vmin = 2, lim.limits.vmax = 6;
    kly_fcurve_add_mod(&c, &lim);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 0.1f), 2.0, 1e-5);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 0.4f), 4.0, 1e-5);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 0.9f), 6.0, 1e-5);
    c.mods[0].flags = KLY_FMOD_LIMIT_TMAX;
    c.mods[0].limits.tmax = 0.5f;
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 0.9f), 5.0, 1e-5);
    /* restricted range with blend-in: outside the range no effect */
    c.mods[0].flags |= KLY_FMOD_RANGE;
    c.mods[0].range_start = 0.6f, c.mods[0].range_end = 1.0f, c.mods[0].blend_in = 0.2f;
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 0.55f), 5.5, 1e-5);
    /* at 0.7: influence (0.7-0.6)/0.2 = 0.5 -> t = 0.5*0.5 + 0.5*0.7 = 0.6 -> 6 */
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 0.7f), 6.0, 1e-4);
    kly_fcurve_remove_mod(&c, 0);

    /* cycles modifier: mirror */
    KlyFCurveMod cy = kly_fcurve_mod(KLY_FMOD_CYCLES);
    cy.cycles.before = cy.cycles.after = KLY_CYCLES_REPEAT_MIRROR;
    kly_fcurve_add_mod(&c, &cy);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 1.25f), 7.5, 1e-4);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 2.25f), 2.5, 1e-4);
    /* limited cycle count: beyond it the curve's own extrapolation applies */
    c.mods[0].cycles.after = KLY_CYCLES_REPEAT;
    c.mods[0].cycles.after_count = 1;
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 1.5f), 5.0, 1e-4);
    KLY_EXPECT_NEAR(kly_fcurve_eval(&c, 3.5f), 10.0, 1e-4);
    kly_fcurve_remove_mod(&c, 0);

    /* noise: deterministic, bounded by strength/2 around the curve in replace mode */
    KlyFCurveMod nz = kly_fcurve_mod(KLY_FMOD_NOISE);
    nz.noise.strength = 2.0f;
    nz.noise.scale = 0.3f;
    nz.noise.depth = 2;
    kly_fcurve_add_mod(&c, &nz);
    float prev = 0;
    bool varies = false;
    for (int i = 0; i <= 100; i++) {
        float x = (float)i * 0.01f;
        float y = kly_fcurve_eval(&c, x), base = kly_fcurve_eval_keys(&c, x);
        KLY_EXPECT(fabsf(y - base) <= 1.0001f);
        KLY_EXPECT(y == kly_fcurve_eval(&c, x));
        if (i && fabsf(y - base - prev) > 1e-3f) varies = true;
        prev = y - base;
    }
    KLY_EXPECT(varies);
    kly_fcurve_free(&c);
}

KLY_TEST(anim_curve_editing_and_cursor) {
    KlyFCurve c;
    kly_fcurve_init(&c);
    kly_fcurve_insert(&c, kly_keyframe(2, 1));
    kly_fcurve_insert(&c, kly_keyframe(0, 0));
    kly_fcurve_insert(&c, kly_keyframe(1, 3));
    KLY_EXPECT_EQ_INT(c.key_count, 3);
    KLY_EXPECT_NEAR(c.keys[1].time, 1, 0);
    /* same time replaces */
    kly_fcurve_insert(&c, kly_keyframe(1.0000001f, 4));
    KLY_EXPECT_EQ_INT(c.key_count, 3);
    KLY_EXPECT_NEAR(c.keys[1].value, 4, 1e-6);
    /* move past a neighbour re-sorts */
    uint32_t ni = kly_fcurve_move(&c, 1, 3.0f, 5.0f);
    KLY_EXPECT_EQ_INT(ni, 2);
    KLY_EXPECT_NEAR(c.keys[2].time, 3, 1e-6);
    KLY_EXPECT_EQ_INT(kly_fcurve_find(&c, 2.0f, 1e-4f), 1);
    KLY_EXPECT(kly_fcurve_remove(&c, 0));
    KLY_EXPECT_EQ_INT(c.key_count, 2);
    for (int i = 0; i < 8; i++) kly_fcurve_insert(&c, kly_keyframe(4.0f + (float)i * 0.37f, (float)((i * 7) % 5)));
    kly_fcurve_set_interp(&c, 3, KLY_INTERP_ELASTIC, KLY_EASE_IN_OUT);
    kly_fcurve_set_interp(&c, 5, KLY_INTERP_CONSTANT, KLY_EASE_AUTO);
    /* cursor evaluation matches plain evaluation, forwards, backwards and jumping */
    uint32_t cur = 0;
    for (int i = -20; i < 400; i++) {
        float t = (float)i * 0.02f;
        KLY_EXPECT(kly_fcurve_eval_cursor(&c, t, &cur) == kly_fcurve_eval(&c, t));
    }
    for (int i = 400; i > -20; i -= 3) {
        float t = (float)i * 0.02f;
        KLY_EXPECT(kly_fcurve_eval_cursor(&c, t, &cur) == kly_fcurve_eval(&c, t));
    }
    /* copies compare equal, hashes are stable */
    KlyFCurve d;
    kly_fcurve_copy(&d, &c);
    KLY_EXPECT(kly_fcurve_equal(&c, &d));
    KLY_EXPECT_EQ_U64(kly_fcurve_hash(&c, 1), kly_fcurve_hash(&d, 1));
    d.keys[2].value += 1.0f;
    KLY_EXPECT(!kly_fcurve_equal(&c, &d));
    kly_fcurve_free(&d);
    kly_fcurve_free(&c);
}

KLY_TEST(anim_curve_names) {
    for (int i = 0; i < KLY_INTERP_COUNT; i++) {
        KlyInterp p;
        KLY_EXPECT(kly_interp_parse(kly_interp_name((KlyInterp)i), &p) && p == (KlyInterp)i);
    }
    KlyHandleType h;
    KLY_EXPECT(kly_handle_parse("auto-clamped", &h) && h == KLY_HANDLE_AUTO_CLAMPED);
    KlyExtrapolation x;
    KLY_EXPECT(!kly_extrapolation_parse("bogus", &x));
}

/* Blender: dragging a vector handle turns it free (the other side keeps
 * its type); dragging an auto one makes the pair aligned. */
KLY_TEST(anim_curve_dragged_handle_types) {
    KlyFCurve c;
    kly_fcurve_init(&c);
    kly_fcurve_push(&c, kly_keyframe(0, 0));
    kly_fcurve_push(&c, kly_keyframe(3, 3));
    kly_fcurve_push(&c, kly_keyframe(6, 0));
    c.keys[1].left_type = c.keys[1].right_type = KLY_HANDLE_VECTOR;
    kly_fcurve_finish(&c);
    kly_fcurve_set_handle(&c, 1, 1, KLY_HANDLE_VECTOR, 4.0f, 5.0f);
    KLY_EXPECT_EQ_INT(c.keys[1].right_type, KLY_HANDLE_FREE);
    KLY_EXPECT_EQ_INT(c.keys[1].left_type, KLY_HANDLE_VECTOR);
    KLY_EXPECT_NEAR(c.keys[1].right_value, 5.0, 1e-6);
    KLY_EXPECT_NEAR(c.keys[1].left_time, 2.0, 1e-6); /* still a third of the way */
    /* a type change alone (no position) is kept as asked */
    kly_fcurve_set_handle(&c, 1, 1, KLY_HANDLE_VECTOR, NAN, NAN);
    KLY_EXPECT_EQ_INT(c.keys[1].right_type, KLY_HANDLE_VECTOR);
    kly_fcurve_set_handle(&c, 1, 0, KLY_HANDLE_AUTO_CLAMPED, NAN, NAN);
    kly_fcurve_set_handle(&c, 1, 1, KLY_HANDLE_AUTO_CLAMPED, NAN, NAN);
    kly_fcurve_set_handle(&c, 1, 0, KLY_HANDLE_AUTO_CLAMPED, 2.0f, 2.0f);
    KLY_EXPECT_EQ_INT(c.keys[1].left_type, KLY_HANDLE_ALIGNED);
    KLY_EXPECT_EQ_INT(c.keys[1].right_type, KLY_HANDLE_ALIGNED);
    kly_fcurve_free(&c);
}
