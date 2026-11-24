/* View math: camera-relative offsets, portal cameras, oblique projection,
 * portal budgets and target pools. See render_view.h. */
#include "kly/render_view.h"

#include <math.h>

/* ---- Camera-relative -------------------------------------------------------- */

KlyVec3 kly_render_zone_offset(KlyIVec3 zone, KlyIVec3 cam, KlyVec3 local, KlyDVec3 cell) {
    /* int64 differences cannot overflow; doubles hold them exactly. */
    double dx = (double)((int64_t)zone.x - cam.x) * cell.x - (double)local.x;
    double dy = (double)((int64_t)zone.y - cam.y) * cell.y - (double)local.y;
    double dz = (double)((int64_t)zone.z - cam.z) * cell.z - (double)local.z;
    return kly_v3((float)dx, (float)dy, (float)dz);
}

/* ---- Portals ------------------------------------------------------------------ */

KlyMat4 kly_portal_link_transform(KlyMat4 src, KlyMat4 dst) {
    KlyMat4 turn = kly_mat4_from_quat(kly_quat_axis_angle(kly_v3(0, 1, 0), KLY_PI));
    /* Exact half turn: avoid sin(pi) noise in the matrix. */
    for (int i = 0; i < 16; i++) turn.m[i] = roundf(turn.m[i]);
    return kly_mat4_mul(dst, kly_mat4_mul(turn, kly_mat4_inverse(src)));
}

KlyMat4 kly_portal_virtual_view(KlyMat4 view, KlyMat4 link) {
    return kly_mat4_mul(view, kly_mat4_inverse(link));
}

KlyVec4 kly_plane_to_view(KlyPlane pl, KlyMat4 view) {
    /* Planes transform by the inverse transpose: c_view = transpose(view^-1) c_world. */
    KlyMat4 inv = kly_mat4_inverse(view);
    float c[4] = { pl.n.x, pl.n.y, pl.n.z, pl.d };
    float r[4];
    for (int col = 0; col < 4; col++) {
        r[col] = 0;
        for (int row = 0; row < 4; row++) r[col] += inv.m[col * 4 + row] * c[row];
    }
    return kly_v4(r[0], r[1], r[2], r[3]);
}

static float sgnf(float x) { return x > 0 ? 1.0f : (x < 0 ? -1.0f : 0.0f); }

KlyMat4 kly_projection_oblique(KlyMat4 proj, KlyVec4 c) {
    /* The plane in clip space tells which frustum corner is farthest from
     * it: q = P^-1 (sgn(c'.x), sgn(c'.y), 1, 1). The new depth row is c
     * scaled so that q lands on depth 1 (w_q = 1); points on the plane get
     * depth 0. */
    KlyMat4 inv = kly_mat4_inverse(proj);
    float cv[4] = { c.x, c.y, c.z, c.w };
    float cc[4];
    for (int col = 0; col < 4; col++) {
        cc[col] = 0;
        for (int row = 0; row < 4; row++) cc[col] += inv.m[col * 4 + row] * cv[row];
    }
    KlyVec4 q = kly_mat4_mul_v4(inv, kly_v4(sgnf(cc[0]), sgnf(cc[1]), 1.0f, 1.0f));
    float dot = c.x * q.x + c.y * q.y + c.z * q.z + c.w * q.w;
    float s = 1.0f / dot;
    KlyMat4 r = proj;
    r.m[0 * 4 + 2] = c.x * s;
    r.m[1 * 4 + 2] = c.y * s;
    r.m[2 * 4 + 2] = c.z * s;
    r.m[3 * 4 + 2] = c.w * s;
    return r;
}

void kly_portal_view(KlyMat4 view, KlyMat4 proj, KlyMat4 src, KlyMat4 dst, float offset, KlyMat4 *out_view,
                     KlyMat4 *out_proj) {
    KlyMat4 link = kly_portal_link_transform(src, dst);
    KlyMat4 vv = kly_portal_virtual_view(view, link);
    KlyVec3 origin = kly_v3(dst.m[12], dst.m[13], dst.m[14]);
    KlyVec3 normal = kly_v3_norm(kly_v3(-dst.m[8], -dst.m[9], -dst.m[10])); /* outward = local -Z */
    /* Move the plane slightly towards the virtual camera so geometry touching
     * the portal surface isn't clipped. */
    KlyPlane pl = kly_plane_from_point_normal(kly_v3_sub(origin, kly_v3_scale(normal, offset)), normal);
    KlyVec4 c = kly_plane_to_view(pl, vv);
    *out_view = vv;
    /* Only use the oblique plane when the camera is behind it; otherwise the
     * projection would flip (the portal module extrudes the face then). */
    *out_proj = c.w < 0.0f ? kly_projection_oblique(proj, c) : proj;
}

bool kly_portal_screen_rect(KlyMat4 vp, const KlyVec3 *corners, uint32_t count, uint32_t width, uint32_t height,
                            KlyScreenRect *out) {
    float x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
    uint32_t behind = 0;
    bool crosses = false;
    for (uint32_t i = 0; i < count; i++) {
        KlyVec4 c = kly_mat4_mul_v4(vp, kly_v4(corners[i].x, corners[i].y, corners[i].z, 1.0f));
        if (c.w <= 1e-5f) {
            behind++;
            crosses = true;
            continue;
        }
        float sx = (c.x / c.w * 0.5f + 0.5f) * (float)width;
        float sy = (c.y / c.w * 0.5f + 0.5f) * (float)height;
        x0 = fminf(x0, sx);
        y0 = fminf(y0, sy);
        x1 = fmaxf(x1, sx);
        y1 = fmaxf(y1, sy);
    }
    if (behind == count) return false;
    if (crosses) {
        *out = (KlyScreenRect){ 0, 0, (float)width, (float)height };
        return true;
    }
    x0 = fmaxf(x0, 0.0f);
    y0 = fmaxf(y0, 0.0f);
    x1 = fminf(x1, (float)width);
    y1 = fminf(y1, (float)height);
    if (x0 >= x1 || y0 >= y1) return false;
    *out = (KlyScreenRect){ x0, y0, x1, y1 };
    return true;
}

/* ---- Budget --------------------------------------------------------------------------- */

void kly_portal_budget_init(KlyPortalBudget *b, uint32_t max_depth, uint32_t max_views) {
    memset(b, 0, sizeof *b);
    b->max_depth = max_depth ? max_depth : 2;
    b->max_views = max_views ? max_views : 6;
    b->frame = 1; /* 0 is reserved for "never" */
}

void kly_portal_budget_free(KlyPortalBudget *b) { kly_map_free(&b->rendered); }

void kly_portal_budget_begin_frame(KlyPortalBudget *b) {
    b->frame++;
    b->views_used = 0;
}

KlyPortalDecision kly_portal_budget_request(KlyPortalBudget *b, uint64_t key, uint32_t depth) {
    if (depth >= 1 && depth <= b->max_depth && b->views_used < b->max_views) {
        b->views_used++;
        kly_map_set(&b->rendered, key, b->frame);
        return KLY_PORTAL_RENDER;
    }
    uint64_t last = kly_map_get_or(&b->rendered, key, 0);
    return last && last + 1 == b->frame ? KLY_PORTAL_PREVIOUS_FRAME : KLY_PORTAL_FALLBACK;
}

uint64_t kly_portal_view_key(uint64_t parent, uint64_t portal_guid) {
    return kly_hash_combine(parent ^ 0x706f7274616cull, portal_guid);
}

/* ---- Pool ------------------------------------------------------------------------------- */

void kly_portal_pool_free(KlyPortalPool *p) { kly_vec_free(&p->slots); }

void kly_portal_pool_begin_frame(KlyPortalPool *p) { p->frame++; }

static uint32_t bucket(uint32_t v) { return KLY_ALIGN_UP(KLY_MAX(v, 1u), 64u); }

uint32_t kly_portal_pool_find(const KlyPortalPool *p, uint64_t key) {
    for (uint32_t i = 0; i < p->slots.len; i++) {
        const KlyPortalSlot *s = &p->slots.data[i];
        if (s->alive && s->key == key && s->last_frame + 1 >= p->frame) return i;
    }
    return UINT32_MAX;
}

uint32_t kly_portal_pool_acquire(KlyPortalPool *p, uint64_t key, uint32_t width, uint32_t height, bool *out_new,
                                 bool *out_has_previous) {
    uint32_t w = bucket(width), h = bucket(height);
    *out_new = false;
    *out_has_previous = false;
    /* Same view as last frame: keep its slot (and image). */
    uint32_t mine = kly_portal_pool_find(p, key);
    if (mine != UINT32_MAX) {
        KlyPortalSlot *s = &p->slots.data[mine];
        if (s->width == w && s->height == h) {
            *out_has_previous = s->last_frame + 1 == p->frame;
        } else {
            s->width = w;
            s->height = h;
            *out_new = true;
        }
        s->last_frame = p->frame;
        return mine;
    }
    /* A slot idle for a whole frame can't be anyone's previous image. */
    uint32_t free_any = UINT32_MAX;
    for (uint32_t i = 0; i < p->slots.len; i++) {
        KlyPortalSlot *s = &p->slots.data[i];
        if (s->alive && s->last_frame + 1 >= p->frame) continue;
        if (s->alive && s->width == w && s->height == h) {
            s->key = key;
            s->last_frame = p->frame;
            return i;
        }
        if (free_any == UINT32_MAX) free_any = i;
    }
    if (free_any == UINT32_MAX) {
        kly_vec_push_zero(&p->slots);
        free_any = p->slots.len - 1;
    }
    KlyPortalSlot *s = &p->slots.data[free_any];
    *s = (KlyPortalSlot){ key, w, h, p->frame, true };
    *out_new = true;
    return free_any;
}
