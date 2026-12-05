/* Buoyancy: the forces water puts on a body, cell by cell.
 *
 * The body's sample box (its collider's bounds in its own frame) is cut
 * into a grid of cells, `resolution` along its longest side and in
 * proportion along the others. Spheres, capsules and cylinders keep the
 * cells whose centres are inside the shape; the body's volume is shared
 * evenly by the cells kept. Each cell is under water by the fraction of
 * its vertical extent (its turned box's) below the surface over its
 * centre, which is exact for a level box of any draft. A submerged cell
 * pushes against gravity with the weight of the water it displaces and is
 * dragged towards the water's own velocity; the body's turning is damped
 * in proportion to how much of it is under water. Everything is summed in
 * cell order (x fastest, then y, then z), so the result is the same on
 * every call. */
#include "kly/water.h"

#include <math.h>

static bool inside(const KlyBuoyancyBody *b, KlyVec3 c) {
    switch (b->shape) {
    case KLY_BUOYANCY_SPHERE: return kly_v3_len2(c) <= b->radius * b->radius;
    case KLY_BUOYANCY_CAPSULE: {
        float y = KLY_CLAMP(c.y, -b->half_height, b->half_height);
        KlyVec3 d = kly_v3(c.x, c.y - y, c.z);
        return kly_v3_len2(d) <= b->radius * b->radius;
    }
    case KLY_BUOYANCY_CYLINDER: return c.x * c.x + c.z * c.z <= b->radius * b->radius && fabsf(c.y) <= b->half_height;
    default: return true;
    }
}

void kly_buoyancy_compute(const KlyBuoyancyBody *b, KlyVec3 gravity, KlyWaterQueryFn water, void *user,
                          KlyBuoyancyResult *out) {
    *out = (KlyBuoyancyResult){ 0 };
    if (!b || !water || !(b->volume > 0)) return;
    float hmax = fmaxf(b->half.x, fmaxf(b->half.y, b->half.z));
    if (!(hmax > 0)) return;
    uint32_t res = b->resolution ? KLY_MIN(b->resolution, 8u) : 4u;
    uint32_t n[3];
    const float half[3] = { b->half.x, b->half.y, b->half.z };
    for (int a = 0; a < 3; ++a) {
        long k = lroundf((float)res * half[a] / hmax);
        n[a] = k < 1 ? 1u : (uint32_t)k;
    }
    float g = kly_v3_len(gravity);
    KlyVec3 up = g > 0 ? kly_v3_scale(gravity, -1.0f / g) : kly_v3(0, 1, 0);
    /* the cells kept: those inside the shape (all of them for boxes, or
     * when the grid is too coarse to have any inside) */
    uint32_t total = n[0] * n[1] * n[2];
    KlyVec3 step = kly_v3(2.0f * b->half.x / (float)n[0], 2.0f * b->half.y / (float)n[1], 2.0f * b->half.z / (float)n[2]);
    KlyVec3 lo = kly_v3_sub(b->center, b->half);
#define CELL(i)                                                                                                   \
    kly_v3(lo.x + step.x * ((float)((i) % n[0]) + 0.5f), lo.y + step.y * ((float)(((i) / n[0]) % n[1]) + 0.5f), \
           lo.z + step.z * ((float)((i) / (n[0] * n[1])) + 0.5f))
    uint32_t inside_count = 0;
    for (uint32_t i = 0; i < total; ++i) inside_count += inside(b, CELL(i));
    bool use_all = inside_count == 0 || inside_count == total;
    uint32_t kept = use_all ? total : inside_count;
    float vcell = b->volume / (float)kept;
    KlyQuat q = b->rotation;
    if (q.x == 0 && q.y == 0 && q.z == 0 && q.w == 0) q = kly_quat_identity();
    KlyVec3 ax = kly_quat_rotate(q, kly_v3(1, 0, 0)), ay = kly_quat_rotate(q, kly_v3(0, 1, 0)), az = kly_quat_rotate(q, kly_v3(0, 0, 1));
    /* a cell's half extent along `up` */
    KlyVec3 ch = kly_v3_scale(step, 0.5f);
    float ey = fabsf(kly_v3_dot(ax, up)) * ch.x + fabsf(kly_v3_dot(ay, up)) * ch.y + fabsf(kly_v3_dot(az, up)) * ch.z;
    if (!(ey > 1e-6f)) ey = 1e-6f;
    float drag = b->drag > 0 ? b->drag : 1.0f;
    KlyVec3 force = kly_v3(0, 0, 0), torque = kly_v3(0, 0, 0);
    float sub = 0, displaced = 0;
    for (uint32_t i = 0; i < total; ++i) {
        KlyVec3 c = CELL(i);
        if (!use_all && !inside(b, c)) continue;
        KlyVec3 r = kly_quat_rotate(q, c);
        KlyVec3 p = kly_v3_add(b->position, r);
        float surface = 0, rho = 0;
        KlyVec3 vw = kly_v3(0, 0, 0);
        if (!water(user, p, &surface, &vw, &rho) || !(rho > 0)) continue;
        /* depth of the cell's bottom below the surface, measured along up */
        float height = kly_v3_dot(p, up);
        float f = (surface - (height - ey)) / (2.0f * ey);
        if (!(f > 0)) continue;
        if (f > 1) f = 1;
        float vs = vcell * f;
        KlyVec3 fb = kly_v3_scale(up, rho * g * vs);
        KlyVec3 vp = kly_v3_add(b->linear_velocity, kly_v3_cross(b->angular_velocity, r));
        KlyVec3 fd = kly_v3_scale(kly_v3_sub(vw, vp), drag * rho * vs);
        KlyVec3 fc = kly_v3_add(fb, fd);
        force = kly_v3_add(force, fc);
        torque = kly_v3_add(torque, kly_v3_cross(r, fc));
        sub += vs;
        displaced += rho * vs;
    }
    out->submerged = KLY_CLAMP(sub / b->volume, 0.0f, 1.0f);
    out->displaced = displaced;
    if (out->submerged > 0 && b->mass > 0) {
        /* damp turning: the box's inertia about its centre, times the share under water */
        float ang = b->angular_drag > 0 ? b->angular_drag : 0.5f;
        float inertia = b->mass * (b->half.x * b->half.x + b->half.y * b->half.y + b->half.z * b->half.z) / 3.0f;
        torque = kly_v3_sub(torque, kly_v3_scale(b->angular_velocity, ang * inertia * out->submerged));
    }
    out->force = force;
    out->torque = torque;
#undef CELL
}
