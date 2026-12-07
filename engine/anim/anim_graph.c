/* Animation graphs: the runtime data, its builder, validation, blend tree
 * weights and the compact binary form (see anim_graph.h). */
#include "anim_internal.h"

#include "kly/anim_graph.h"

#include <math.h>
#include <stdlib.h>

/* Gradient band interpolation in polar space scales angles by this. */
#define POLAR_ANGLE_SCALE 2.0f

KlyAnimGraph *kly_anim_graph_create(const char *name) {
    KlyAnimGraph *g = KLY_NEW(KlyAnimGraph);
    g->name = kly_strdup(name ? name : "");
    return g;
}

void kly_anim_graph_destroy(KlyAnimGraph *g) {
    if (!g) return;
    kly_vec_foreach(KlyAnimParamDef, p, &g->params) kly_free(p->name);
    kly_vec_foreach(KlyAnimLayerDef, l, &g->layers) {
        kly_free(l->name);
        kly_free(l->mask);
    }
    kly_vec_foreach(KlyAnimMachine, m, &g->machines) kly_free(m->name);
    kly_vec_foreach(KlyAnimState, s, &g->states) kly_free(s->name);
    kly_vec_free(&g->params);
    kly_vec_free(&g->motions);
    kly_vec_free(&g->children);
    kly_vec_free(&g->layers);
    kly_vec_free(&g->machines);
    kly_vec_free(&g->states);
    kly_vec_free(&g->transitions);
    kly_vec_free(&g->conditions);
    kly_vec_free(&g->sync_motions);
    kly_vec_free(&g->clips);
    kly_free(g->name);
    kly_free(g);
}

KlyAnimGraph *kly_anim_graph_clone(const KlyAnimGraph *g) {
    KlyBinWriter w = { 0 };
    kly_anim_graph_write(g, &w);
    KlyAnimGraph *c = kly_anim_graph_read(w.bytes.data, w.bytes.len, NULL);
    kly_bin_free(&w);
    return c;
}

uint64_t kly_anim_graph_hash(const KlyAnimGraph *g) {
    KlyBinWriter w = { 0 };
    kly_anim_graph_write(g, &w);
    uint64_t h = kly_hash_bytes(w.bytes.data, w.bytes.len, 0x616e6772ull);
    kly_bin_free(&w);
    return h;
}

/* ---- builder ---- */

uint32_t kly_anim_graph_add_param(KlyAnimGraph *g, const char *name, KlyAnimParamType type, float value) {
    if (!name || !*name || (uint32_t)type > KLY_ANIM_PARAM_TRIGGER || kly_anim_graph_find_param(g, name) != KLY_ANIM_NONE)
        return KLY_ANIM_NONE;
    kly_vec_push(&g->params, ((KlyAnimParamDef){ kly_strdup(name), (uint32_t)type, value, 0 }));
    g->finished = false;
    return g->params.len - 1;
}

uint32_t kly_anim_graph_add_clip(KlyAnimGraph *g, uint64_t clip, bool loop, float speed) {
    KlyAnimMotion m = { .type = KLY_MOTION_CLIP, .clip = clip, .loop = loop, .speed = speed,
                        .param_x = KLY_ANIM_NONE, .param_y = KLY_ANIM_NONE };
    kly_vec_push(&g->motions, m);
    g->finished = false;
    return g->motions.len - 1;
}

uint32_t kly_anim_graph_add_blend(KlyAnimGraph *g, KlyAnimMotionType type, uint32_t px, uint32_t py) {
    if (type == KLY_MOTION_CLIP || (uint32_t)type >= KLY_MOTION_TYPE_COUNT) return KLY_ANIM_NONE;
    bool two = type == KLY_MOTION_BLEND_2D_SIMPLE || type == KLY_MOTION_BLEND_2D_DIRECTIONAL ||
               type == KLY_MOTION_BLEND_2D_CARTESIAN;
    KlyAnimMotion m = { .type = (uint32_t)type, .speed = 1.0f, .param_x = type == KLY_MOTION_BLEND_DIRECT ? KLY_ANIM_NONE : px,
                        .param_y = two ? py : KLY_ANIM_NONE };
    kly_vec_push(&g->motions, m);
    g->finished = false;
    return g->motions.len - 1;
}

static bool add_child(KlyAnimGraph *g, uint32_t blend, KlyAnimBlendChild c) {
    if (blend >= g->motions.len || g->motions.data[blend].type == KLY_MOTION_CLIP || c.motion >= g->motions.len)
        return false;
    c.parent = blend;
    kly_vec_push(&g->children, c);
    g->finished = false;
    return true;
}

bool kly_anim_graph_add_child_1d(KlyAnimGraph *g, uint32_t blend, uint32_t motion, float threshold) {
    return add_child(g, blend, (KlyAnimBlendChild){ .motion = motion, .threshold = threshold, .param = KLY_ANIM_NONE });
}
bool kly_anim_graph_add_child_2d(KlyAnimGraph *g, uint32_t blend, uint32_t motion, KlyVec2 pos) {
    return add_child(g, blend, (KlyAnimBlendChild){ .motion = motion, .pos = pos, .param = KLY_ANIM_NONE });
}
bool kly_anim_graph_add_child_direct(KlyAnimGraph *g, uint32_t blend, uint32_t motion, uint32_t param) {
    return add_child(g, blend, (KlyAnimBlendChild){ .motion = motion, .param = param });
}

uint32_t kly_anim_graph_add_layer(KlyAnimGraph *g, const char *name, KlyAnimLayerBlend blend, float weight) {
    KlyAnimLayerDef l = { .name = kly_strdup(name ? name : ""), .blend = (uint32_t)blend, .weight = weight,
                          .sync = KLY_ANIM_NONE, .mask = kly_strdup("") };
    uint32_t li = g->layers.len;
    l.machine = g->machines.len;
    kly_vec_push(&g->layers, l);
    kly_vec_push(&g->machines, ((KlyAnimMachine){ kly_strdup(name ? name : ""), KLY_ANIM_NONE, KLY_ANIM_NONE, li, 0, false }));
    g->finished = false;
    return li;
}

bool kly_anim_graph_set_layer_mask(KlyAnimGraph *g, uint32_t layer, const char *bones, bool children) {
    if (layer >= g->layers.len) return false;
    kly_free(g->layers.data[layer].mask);
    g->layers.data[layer].mask = kly_strdup(bones ? bones : "");
    g->layers.data[layer].mask_children = children;
    g->finished = false;
    return true;
}

bool kly_anim_graph_set_layer_sync(KlyAnimGraph *g, uint32_t layer, uint32_t source) {
    if (layer >= g->layers.len || (source != KLY_ANIM_NONE && (source >= g->layers.len || source == layer))) return false;
    g->layers.data[layer].sync = source;
    g->finished = false;
    return true;
}

bool kly_anim_graph_sync_motion(KlyAnimGraph *g, uint32_t layer, uint32_t state, uint32_t motion) {
    if (layer >= g->layers.len || state >= g->states.len || motion >= g->motions.len) return false;
    kly_vec_push(&g->sync_motions, ((KlyAnimSyncMotion){ layer, state, motion }));
    g->finished = false;
    return true;
}

bool kly_anim_graph_set_layer_options(KlyAnimGraph *g, uint32_t layer, const KlyAnimLayerOptions *opt) {
    if (layer >= g->layers.len || !opt || (uint32_t)opt->additive_ref > KLY_ADDITIVE_FIRST_FRAME ||
        (uint32_t)opt->root_motion > KLY_LAYER_ROOT_OFF)
        return false;
    KlyAnimLayerDef *l = &g->layers.data[layer];
    l->additive_ref = (uint32_t)opt->additive_ref;
    l->root_motion = (uint32_t)opt->root_motion;
    l->sync_timing = opt->sync_timing;
    g->finished = false;
    return true;
}

bool kly_anim_graph_set_machine_exit_only(KlyAnimGraph *g, uint32_t machine, bool exit_only) {
    if (machine >= g->machines.len) return false;
    g->machines.data[machine].exit_only = exit_only;
    g->finished = false;
    return true;
}

uint32_t kly_anim_graph_layer_machine(const KlyAnimGraph *g, uint32_t layer) {
    return layer < g->layers.len ? g->layers.data[layer].machine : KLY_ANIM_NONE;
}

uint32_t kly_anim_graph_add_machine(KlyAnimGraph *g, uint32_t parent, const char *name) {
    if (parent >= g->machines.len) return KLY_ANIM_NONE;
    uint32_t layer = g->machines.data[parent].layer;
    kly_vec_push(&g->machines, ((KlyAnimMachine){ kly_strdup(name ? name : ""), parent, KLY_ANIM_NONE, layer, 0, false }));
    g->finished = false;
    return g->machines.len - 1;
}

uint32_t kly_anim_graph_add_state(KlyAnimGraph *g, uint32_t machine, const char *name, uint32_t motion) {
    if (machine >= g->machines.len || !name || (motion != KLY_ANIM_NONE && motion >= g->motions.len)) return KLY_ANIM_NONE;
    KlyAnimMachine *m = &g->machines.data[machine];
    if (kly_anim_graph_find_state(g, m->layer, name) != KLY_ANIM_NONE) return KLY_ANIM_NONE;
    KlyAnimState s = { .name = kly_strdup(name), .layer = m->layer, .machine = machine, .motion = motion,
                       .speed = 1.0f, .speed_param = KLY_ANIM_NONE };
    kly_vec_push(&g->states, s);
    if (m->default_state == KLY_ANIM_NONE) m->default_state = g->states.len - 1;
    g->finished = false;
    return g->states.len - 1;
}

bool kly_anim_graph_set_default(KlyAnimGraph *g, uint32_t machine, uint32_t state) {
    if (machine >= g->machines.len || state >= g->states.len) return false;
    g->machines.data[machine].default_state = state;
    g->finished = false;
    return true;
}

static uint32_t source_layer(const KlyAnimGraph *g, uint32_t from) {
    if (from == KLY_ANIM_ANY_STATE) return KLY_ANIM_NONE;
    if (from & KLY_ANIM_FROM_MACHINE) {
        uint32_t m = from & ~KLY_ANIM_FROM_MACHINE;
        return m < g->machines.len ? g->machines.data[m].layer : KLY_ANIM_NONE;
    }
    return from < g->states.len ? g->states.data[from].layer : KLY_ANIM_NONE;
}

uint32_t kly_anim_graph_add_transition(KlyAnimGraph *g, uint32_t layer, uint32_t from, uint32_t to,
                                       const KlyAnimTransitionDesc *d) {
    KlyAnimTransitionDesc dd = d ? *d : (KlyAnimTransitionDesc){ 0 };
    uint32_t l = from == KLY_ANIM_ANY_STATE ? layer : source_layer(g, from);
    if (l >= g->layers.len) return KLY_ANIM_NONE;
    KlyAnimTransition t = { .layer = l, .from = from, .to = to, .duration = dd.duration, .fixed_duration = dd.fixed_duration,
                            .offset = dd.offset, .has_exit_time = dd.has_exit_time, .exit_time = dd.exit_time,
                            .interruption = (uint32_t)dd.interruption, .ordered_interruption = dd.ordered_interruption,
                            .can_transition_to_self = dd.can_transition_to_self };
    t.first_condition = g->conditions.len;
    kly_vec_push(&g->transitions, t);
    g->finished = false;
    return g->transitions.len - 1;
}

bool kly_anim_graph_add_condition(KlyAnimGraph *g, uint32_t transition, uint32_t param, KlyAnimCondOp op, float value) {
    if (transition >= g->transitions.len || param >= g->params.len || (uint32_t)op >= KLY_COND_OP_COUNT) return false;
    KlyAnimTransition *t = &g->transitions.data[transition];
    /* conditions of a transition stay contiguous: insert after its last */
    uint32_t at = t->first_condition + t->condition_count;
    if (t->condition_count == 0) t->first_condition = at = g->conditions.len;
    kly_vec_insert_at(&g->conditions, at, ((KlyAnimCondition){ param, (uint32_t)op, value }));
    for (uint32_t i = 0; i < g->transitions.len; i++)
        if (i != transition && g->transitions.data[i].condition_count && g->transitions.data[i].first_condition >= at)
            g->transitions.data[i].first_condition++;
    t->condition_count++;
    g->finished = false;
    return true;
}

/* ---- lookups ---- */

uint32_t kly_anim_graph_find_param(const KlyAnimGraph *g, const char *name) {
    for (uint32_t i = 0; name && i < g->params.len; i++)
        if (strcmp(g->params.data[i].name, name) == 0) return i;
    return KLY_ANIM_NONE;
}

uint32_t kly_anim_graph_find_layer(const KlyAnimGraph *g, const char *name) {
    for (uint32_t i = 0; name && i < g->layers.len; i++)
        if (strcmp(g->layers.data[i].name, name) == 0) return i;
    return KLY_ANIM_NONE;
}

uint32_t kly_anim_graph_find_state(const KlyAnimGraph *g, uint32_t layer, const char *name) {
    for (uint32_t i = 0; name && i < g->states.len; i++)
        if (g->states.data[i].layer == layer && strcmp(g->states.data[i].name, name) == 0) return i;
    return KLY_ANIM_NONE;
}

/* ---- finish ---- */

typedef struct ChildSort {
    KlyAnimBlendChild c;
    uint32_t order;
    bool by_threshold;
} ChildSort;

static int cmp_child(const void *x, const void *y) {
    const ChildSort *a = x, *b = y;
    if (a->c.parent != b->c.parent) return a->c.parent < b->c.parent ? -1 : 1;
    if (a->by_threshold && a->c.threshold != b->c.threshold) return a->c.threshold < b->c.threshold ? -1 : 1;
    return a->order < b->order ? -1 : a->order > b->order;
}

typedef struct TransSort {
    KlyAnimTransition t;
    uint32_t order;
} TransSort;

static int cmp_trans(const void *x, const void *y) {
    const TransSort *a = x, *b = y;
    if (a->t.layer != b->t.layer) return a->t.layer < b->t.layer ? -1 : 1;
    return a->order < b->order ? -1 : a->order > b->order;
}

static int cmp_u64(const void *x, const void *y) {
    uint64_t a = *(const uint64_t *)x, b = *(const uint64_t *)y;
    return a < b ? -1 : a > b;
}

/* Default state of a machine, through nested machines whose default is a
 * machine (not possible with the builder: defaults are states). */
static uint32_t machine_default(const KlyAnimGraph *g, uint32_t m) {
    return m < g->machines.len ? g->machines.data[m].default_state : KLY_ANIM_NONE;
}

#define FAIL(...)                                                              \
    do {                                                                       \
        if (err) kly_sb_appendf(err, __VA_ARGS__), kly_sb_append_char(err, '\n'); \
        ok = false;                                                            \
    } while (0)

static bool motion_acyclic(const KlyAnimGraph *g, uint32_t m, uint32_t depth) {
    if (depth > 32) return false;
    const KlyAnimMotion *mo = &g->motions.data[m];
    for (uint32_t i = 0; i < mo->child_count; i++)
        if (!motion_acyclic(g, g->children.data[mo->first_child + i].motion, depth + 1)) return false;
    return true;
}

bool kly_anim_graph_finish(KlyAnimGraph *g, KlyStrBuf *err) {
    bool ok = true;
    /* children grouped by blend, 1D by threshold */
    uint32_t nc = g->children.len;
    ChildSort *cs = KLY_NEW_ARRAY(ChildSort, nc ? nc : 1);
    for (uint32_t i = 0; i < nc; i++) {
        cs[i].c = g->children.data[i];
        cs[i].order = i;
        cs[i].by_threshold = cs[i].c.parent < g->motions.len && g->motions.data[cs[i].c.parent].type == KLY_MOTION_BLEND_1D;
    }
    if (nc > 1) qsort(cs, nc, sizeof *cs, cmp_child);
    for (uint32_t i = 0; i < nc; i++) g->children.data[i] = cs[i].c;
    kly_free(cs);
    kly_vec_foreach(KlyAnimMotion, m, &g->motions) m->first_child = m->child_count = 0;
    for (uint32_t i = 0; i < nc; i++) {
        KlyAnimBlendChild *c = &g->children.data[i];
        if (c->parent >= g->motions.len || c->motion >= g->motions.len) {
            FAIL("blend child %u: bad motion", i);
            continue;
        }
        KlyAnimMotion *m = &g->motions.data[c->parent];
        if (!m->child_count) m->first_child = i;
        m->child_count++;
        if (m->type == KLY_MOTION_BLEND_DIRECT && c->param >= g->params.len) FAIL("direct blend child %u: bad parameter", i);
    }
    for (uint32_t i = 0; i < g->motions.len; i++) {
        KlyAnimMotion *m = &g->motions.data[i];
        if (m->type >= KLY_MOTION_TYPE_COUNT) FAIL("motion %u: bad type", i);
        if (m->type == KLY_MOTION_CLIP) continue;
        bool needs_x = m->type != KLY_MOTION_BLEND_DIRECT;
        bool needs_y = m->type == KLY_MOTION_BLEND_2D_SIMPLE || m->type == KLY_MOTION_BLEND_2D_DIRECTIONAL ||
                       m->type == KLY_MOTION_BLEND_2D_CARTESIAN;
        if (needs_x && m->param_x >= g->params.len) FAIL("blend %u: no parameter", i);
        if (needs_y && m->param_y >= g->params.len) FAIL("blend %u: no y parameter", i);
        if (!motion_acyclic(g, i, 0)) FAIL("blend %u: nested too deep or cyclic", i);
    }
    /* layers, machines, states */
    if (!g->layers.len) FAIL("no layers");
    for (uint32_t i = 0; i < g->layers.len; i++) {
        KlyAnimLayerDef *l = &g->layers.data[i];
        if (i == 0) l->weight = 1.0f, l->blend = KLY_LAYER_OVERRIDE, l->sync = KLY_ANIM_NONE;
        if (l->machine >= g->machines.len) FAIL("layer %s: no machine", l->name);
        if (l->blend > KLY_LAYER_ADDITIVE) FAIL("layer %s: bad blend", l->name);
        if (l->additive_ref > KLY_ADDITIVE_FIRST_FRAME || l->root_motion > KLY_LAYER_ROOT_OFF)
            FAIL("layer %s: bad additive reference or root motion", l->name);
        if (l->sync != KLY_ANIM_NONE) {
            if (l->sync >= g->layers.len || g->layers.data[l->sync].sync != KLY_ANIM_NONE)
                FAIL("layer %s: bad sync source", l->name);
        } else if (l->machine < g->machines.len && machine_default(g, l->machine) == KLY_ANIM_NONE) {
            FAIL("layer %s: no states", l->name);
        }
    }
    for (uint32_t i = 0; i < g->machines.len; i++) {
        KlyAnimMachine *m = &g->machines.data[i];
        if (m->layer >= g->layers.len) FAIL("machine %u: bad layer", i);
        if (m->parent != KLY_ANIM_NONE && (m->parent >= g->machines.len || g->machines.data[m->parent].layer != m->layer))
            FAIL("machine %s: bad parent", m->name);
        if (m->default_state != KLY_ANIM_NONE &&
            (m->default_state >= g->states.len || g->states.data[m->default_state].layer != m->layer))
            FAIL("machine %s: bad default state", m->name);
        /* parents form a tree (no loops) */
        uint32_t p = m->parent, steps = 0;
        while (p != KLY_ANIM_NONE && p < g->machines.len && steps++ <= g->machines.len) p = g->machines.data[p].parent;
        if (steps > g->machines.len) FAIL("machine %s: parent loop", m->name);
    }
    for (uint32_t i = 0; i < g->states.len; i++) {
        KlyAnimState *s = &g->states.data[i];
        if (s->machine >= g->machines.len || s->layer >= g->layers.len || g->machines.data[s->machine].layer != s->layer)
            FAIL("state %s: bad machine", s->name);
        if (s->motion != KLY_ANIM_NONE && s->motion >= g->motions.len) FAIL("state %s: bad motion", s->name);
        if (s->speed_param != KLY_ANIM_NONE && s->speed_param >= g->params.len) FAIL("state %s: bad speed parameter", s->name);
    }
    for (uint32_t i = 0; i < g->sync_motions.len; i++) {
        KlyAnimSyncMotion *sm = &g->sync_motions.data[i];
        if (sm->layer >= g->layers.len || g->layers.data[sm->layer].sync == KLY_ANIM_NONE || sm->state >= g->states.len ||
            g->states.data[sm->state].layer != g->layers.data[sm->layer].sync || sm->motion >= g->motions.len)
            FAIL("sync motion %u: bad layer, state or motion", i);
    }
    /* transitions: resolve machine targets, group by layer (priority kept) */
    for (uint32_t i = 0; i < g->transitions.len; i++) {
        KlyAnimTransition *t = &g->transitions.data[i];
        if (t->to != KLY_ANIM_TO_EXIT && (t->to & KLY_ANIM_FROM_MACHINE) && t->to != KLY_ANIM_ANY_STATE) {
            uint32_t m = t->to & ~KLY_ANIM_FROM_MACHINE;
            t->to = machine_default(g, m);
        }
        if (t->layer >= g->layers.len) FAIL("transition %u: bad layer", i);
        if (t->to != KLY_ANIM_TO_EXIT && (t->to >= g->states.len || g->states.data[t->to].layer != t->layer))
            FAIL("transition %u: bad destination", i);
        if (t->from != KLY_ANIM_ANY_STATE && source_layer(g, t->from) != t->layer) FAIL("transition %u: bad source", i);
        if (t->from == KLY_ANIM_ANY_STATE && t->to == KLY_ANIM_TO_EXIT) FAIL("transition %u: any state to exit", i);
        if (t->interruption >= KLY_INTERRUPT_COUNT) FAIL("transition %u: bad interruption", i);
        if (!(t->duration >= 0.0f) || !isfinite(t->duration)) FAIL("transition %u: bad duration", i);
        if (!isfinite(t->exit_time) || !isfinite(t->offset)) FAIL("transition %u: bad exit time or offset", i);
        if (t->first_condition + t->condition_count > g->conditions.len) FAIL("transition %u: bad conditions", i);
    }
    for (uint32_t i = 0; i < g->conditions.len; i++)
        if (g->conditions.data[i].param >= g->params.len || g->conditions.data[i].op >= KLY_COND_OP_COUNT)
            FAIL("condition %u: bad parameter or operator", i);
    uint32_t nt = g->transitions.len;
    if (nt > 1) {
        TransSort *ts = KLY_NEW_ARRAY(TransSort, nt);
        for (uint32_t i = 0; i < nt; i++) ts[i] = (TransSort){ g->transitions.data[i], i };
        qsort(ts, nt, sizeof *ts, cmp_trans);
        for (uint32_t i = 0; i < nt; i++) g->transitions.data[i] = ts[i].t;
        kly_free(ts);
    }
    /* clip list */
    kly_vec_clear(&g->clips);
    kly_vec_foreach(KlyAnimMotion, m, &g->motions) if (m->type == KLY_MOTION_CLIP && m->clip) kly_vec_push(&g->clips, m->clip);
    if (g->clips.len > 1) qsort(g->clips.data, g->clips.len, sizeof(uint64_t), cmp_u64);
    uint32_t n = 0;
    for (uint32_t i = 0; i < g->clips.len; i++)
        if (!n || g->clips.data[n - 1] != g->clips.data[i]) g->clips.data[n++] = g->clips.data[i];
    g->clips.len = n;
    g->finished = ok;
    return ok;
}

/* ---- blend tree weights ---- */

static float signed_angle(KlyVec2 a, KlyVec2 b) {
    return kly_datan2f(a.x * b.y - a.y * b.x, a.x * b.x + a.y * b.y);
}

static float len2(KlyVec2 a) { return a.x * a.x + a.y * a.y; }

static void weights_1d(const KlyAnimBlendChild *c, uint32_t n, float v, float *w) {
    for (uint32_t i = 0; i < n; i++) w[i] = 0.0f;
    if (!n) return;
    if (!(v > c[0].threshold)) {
        w[0] = 1.0f;
        return;
    }
    if (v >= c[n - 1].threshold) {
        w[n - 1] = 1.0f;
        return;
    }
    for (uint32_t i = 0; i + 1 < n; i++) {
        float a = c[i].threshold, b = c[i + 1].threshold;
        if (v >= a && v < b) {
            float t = (v - a) / (b - a);
            w[i] = 1.0f - t;
            w[i + 1] = t;
            return;
        }
    }
}

static void normalise(float *w, uint32_t n) {
    float s = 0.0f;
    for (uint32_t i = 0; i < n; i++) s += w[i];
    if (s > 0.0f)
        for (uint32_t i = 0; i < n; i++) w[i] /= s;
}

static void weights_2d_simple(const KlyAnimBlendChild *c, uint32_t n, KlyVec2 p, float *w) {
    for (uint32_t i = 0; i < n; i++) w[i] = 0.0f;
    if (!n) return;
    int32_t center = -1;
    for (uint32_t i = 0; i < n; i++)
        if (len2(c[i].pos) < 1e-10f) {
            center = (int32_t)i;
            break;
        }
    uint32_t dirs = n - (center >= 0 ? 1u : 0u);
    if (len2(p) < 1e-10f || !dirs) {
        if (center >= 0) w[center] = 1.0f;
        else
            for (uint32_t i = 0; i < n; i++) w[i] = 1.0f / (float)n;
        return;
    }
    /* angular neighbours of the input: the closest direction counter-
     * clockwise (a) and clockwise (b), by signed angle from the input */
    float pa = kly_datan2f(p.y, p.x);
    int32_t ia = -1, ib = -1;
    float best_a = 1e9f, best_b = 1e9f;
    for (uint32_t i = 0; i < n; i++) {
        if ((int32_t)i == center) continue;
        float d = kly_datan2f(c[i].pos.y, c[i].pos.x) - pa;
        while (d > KLY_PI) d -= 2.0f * KLY_PI;
        while (d <= -KLY_PI) d += 2.0f * KLY_PI;
        if (d >= 0.0f && d < best_a) best_a = d, ia = (int32_t)i;
        if (d <= 0.0f && -d < best_b) best_b = -d, ib = (int32_t)i;
    }
    if (ia < 0) ia = ib;
    if (ib < 0) ib = ia;
    KlyVec2 a = c[ia].pos, b = c[ib].pos;
    float wa = 0.0f, wb = 0.0f;
    float det = a.x * b.y - a.y * b.x;
    if (ia == ib || fabsf(det) < 1e-8f || best_a + best_b >= KLY_PI) {
        /* one direction (or opposite ones): project onto the nearer */
        int32_t k = best_a <= best_b ? ia : ib;
        KlyVec2 d = c[k].pos;
        float t = (p.x * d.x + p.y * d.y) / len2(d);
        if (t < 0) t = 0;
        if (center < 0) t = 1.0f;
        if (t > 1.0f) t = 1.0f;
        w[k] = t;
        if (center >= 0) w[center] = 1.0f - t;
        return;
    }
    wa = (p.x * b.y - p.y * b.x) / det;
    wb = (a.x * p.y - a.y * p.x) / det;
    if (wa < 0) wa = 0;
    if (wb < 0) wb = 0;
    float s = wa + wb;
    if (center < 0 || s > 1.0f) {
        if (s > 0) wa /= s, wb /= s;
        w[ia] += wa;
        w[ib] += wb;
        return;
    }
    w[ia] += wa;
    w[ib] += wb;
    w[center] = 1.0f - s;
}

static void weights_freeform(const KlyAnimBlendChild *c, uint32_t n, KlyVec2 p, bool polar, float *w) {
    if (n == 1) {
        w[0] = 1.0f;
        return;
    }
    float pm = sqrtf(len2(p));
    for (uint32_t i = 0; i < n; i++) {
        KlyVec2 pi = c[i].pos;
        float mi = sqrtf(len2(pi));
        float h = 1e30f;
        for (uint32_t j = 0; j < n; j++) {
            if (j == i) continue;
            KlyVec2 pj = c[j].pos;
            float vij_x, vij_y, vip_x, vip_y;
            if (polar) {
                float mj = sqrtf(len2(pj));
                float avg = (mi + mj) * 0.5f;
                if (avg < 1e-8f) continue; /* both at the origin */
                vij_x = (mj - mi) / avg;
                vip_x = (pm - mi) / avg;
                bool zi = mi < 1e-6f, zj = mj < 1e-6f, zp = pm < 1e-6f;
                vij_y = zi || zj ? 0.0f : signed_angle(pi, pj) * POLAR_ANGLE_SCALE;
                vip_y = zp ? 0.0f : zi ? signed_angle(pj, p) * POLAR_ANGLE_SCALE : signed_angle(pi, p) * POLAR_ANGLE_SCALE;
            } else {
                vij_x = pj.x - pi.x, vij_y = pj.y - pi.y;
                vip_x = p.x - pi.x, vip_y = p.y - pi.y;
            }
            float d = vij_x * vij_x + vij_y * vij_y;
            if (d < 1e-12f) continue; /* duplicate positions */
            float hij = 1.0f - (vip_x * vij_x + vip_y * vij_y) / d;
            if (hij < h) h = hij;
        }
        w[i] = h >= 1e29f ? 1.0f : h > 0.0f ? h : 0.0f;
    }
    float s = 0.0f;
    for (uint32_t i = 0; i < n; i++) s += w[i];
    if (s <= 0.0f) {
        /* nothing positive (input far outside): the nearest takes it all */
        uint32_t best = 0;
        float bd = 1e30f;
        for (uint32_t i = 0; i < n; i++) {
            float dx = c[i].pos.x - p.x, dy = c[i].pos.y - p.y, d = dx * dx + dy * dy;
            if (d < bd) bd = d, best = i;
        }
        for (uint32_t i = 0; i < n; i++) w[i] = i == best ? 1.0f : 0.0f;
        return;
    }
    normalise(w, n);
}

void kly_anim_blend_weights(const KlyAnimGraph *g, uint32_t motion, const float *params, float *out) {
    if (motion >= g->motions.len) return;
    const KlyAnimMotion *m = &g->motions.data[motion];
    const KlyAnimBlendChild *c = &g->children.data[m->first_child];
    uint32_t n = m->child_count;
    float x = m->param_x < g->params.len ? params[m->param_x] : 0.0f;
    float y = m->param_y < g->params.len ? params[m->param_y] : 0.0f;
    if (!isfinite(x)) x = 0.0f;
    if (!isfinite(y)) y = 0.0f;
    switch (m->type) {
    case KLY_MOTION_BLEND_1D: weights_1d(c, n, x, out); break;
    case KLY_MOTION_BLEND_2D_SIMPLE: weights_2d_simple(c, n, kly_v2(x, y), out); break;
    case KLY_MOTION_BLEND_2D_DIRECTIONAL: weights_freeform(c, n, kly_v2(x, y), true, out); break;
    case KLY_MOTION_BLEND_2D_CARTESIAN: weights_freeform(c, n, kly_v2(x, y), false, out); break;
    case KLY_MOTION_BLEND_DIRECT:
        for (uint32_t i = 0; i < n; i++) {
            float v = c[i].param < g->params.len ? params[c[i].param] : 0.0f;
            out[i] = isfinite(v) && v > 0.0f ? v : 0.0f;
        }
        break;
    default:
        for (uint32_t i = 0; i < n; i++) out[i] = 0.0f;
        break;
    }
}

/* ---- binary form ---- */

#define GRAPH_VERSION 2u /* 2: layer options, exit-only machines */

static void w_str(KlyBinWriter *w, const char *s) { kly_bin_str(w, s ? s : ""); }

/* Indices are written + 1, with 0 for KLY_ANIM_NONE. */
static void w_idx(KlyBinWriter *w, uint32_t v) { kly_bin_varu(w, v == KLY_ANIM_NONE ? 0 : (uint64_t)v + 1); }

void kly_anim_graph_write(const KlyAnimGraph *g, KlyBinWriter *w) {
    kly_bin_u32(w, KLY_ANIM_GRAPH_MAGIC);
    kly_bin_varu(w, GRAPH_VERSION);
    w_str(w, g->name);
    kly_bin_varu(w, g->params.len);
    kly_vec_foreach(const KlyAnimParamDef, p, &g->params) {
        w_str(w, p->name);
        kly_bin_varu(w, p->type);
        kly_bin_f32(w, p->value);
        kly_bin_varu(w, p->node);
    }
    kly_bin_varu(w, g->motions.len);
    kly_vec_foreach(const KlyAnimMotion, m, &g->motions) {
        kly_bin_varu(w, m->type);
        kly_bin_u64(w, m->clip);
        kly_bin_u8(w, m->loop);
        kly_bin_f32(w, m->speed);
        w_idx(w, m->param_x);
        w_idx(w, m->param_y);
        kly_bin_varu(w, m->node);
    }
    kly_bin_varu(w, g->children.len);
    kly_vec_foreach(const KlyAnimBlendChild, c, &g->children) {
        kly_bin_varu(w, c->parent);
        kly_bin_varu(w, c->motion);
        kly_bin_f32(w, c->threshold);
        kly_bin_f32(w, c->pos.x);
        kly_bin_f32(w, c->pos.y);
        w_idx(w, c->param);
    }
    kly_bin_varu(w, g->layers.len);
    kly_vec_foreach(const KlyAnimLayerDef, l, &g->layers) {
        w_str(w, l->name);
        kly_bin_varu(w, l->blend);
        kly_bin_f32(w, l->weight);
        kly_bin_varu(w, l->machine);
        w_idx(w, l->sync);
        w_str(w, l->mask);
        kly_bin_u8(w, l->mask_children);
        kly_bin_varu(w, l->node);
        kly_bin_varu(w, l->additive_ref);
        kly_bin_varu(w, l->root_motion);
        kly_bin_u8(w, l->sync_timing);
    }
    kly_bin_varu(w, g->machines.len);
    kly_vec_foreach(const KlyAnimMachine, m, &g->machines) {
        w_str(w, m->name);
        w_idx(w, m->parent);
        w_idx(w, m->default_state);
        kly_bin_varu(w, m->layer);
        kly_bin_varu(w, m->node);
        kly_bin_u8(w, m->exit_only);
    }
    kly_bin_varu(w, g->states.len);
    kly_vec_foreach(const KlyAnimState, s, &g->states) {
        w_str(w, s->name);
        kly_bin_varu(w, s->machine);
        w_idx(w, s->motion);
        kly_bin_f32(w, s->speed);
        w_idx(w, s->speed_param);
        kly_bin_f32(w, s->cycle_offset);
        kly_bin_varu(w, s->node);
    }
    kly_bin_varu(w, g->transitions.len);
    kly_vec_foreach(const KlyAnimTransition, t, &g->transitions) {
        kly_bin_varu(w, t->layer);
        kly_bin_u32(w, t->from);
        kly_bin_u32(w, t->to);
        kly_bin_f32(w, t->duration);
        kly_bin_u8(w, (uint8_t)(t->fixed_duration | t->has_exit_time << 1 | t->ordered_interruption << 2 |
                                t->can_transition_to_self << 3));
        kly_bin_f32(w, t->offset);
        kly_bin_f32(w, t->exit_time);
        kly_bin_varu(w, t->interruption);
        kly_bin_varu(w, t->first_condition);
        kly_bin_varu(w, t->condition_count);
        kly_bin_varu(w, t->node);
    }
    kly_bin_varu(w, g->conditions.len);
    kly_vec_foreach(const KlyAnimCondition, c, &g->conditions) {
        kly_bin_varu(w, c->param);
        kly_bin_varu(w, c->op);
        kly_bin_f32(w, c->value);
    }
    kly_bin_varu(w, g->sync_motions.len);
    kly_vec_foreach(const KlyAnimSyncMotion, s, &g->sync_motions) {
        kly_bin_varu(w, s->layer);
        kly_bin_varu(w, s->state);
        kly_bin_varu(w, s->motion);
    }
}

static char *r_str(KlyBinReader *r) {
    KlyStr s = kly_bin_read_str(r);
    if (r->failed) return kly_strdup("");
    for (size_t i = 0; i < s.len; i++)
        if (!s.ptr[i]) {
            r->failed = true;
            return kly_strdup("");
        }
    return kly_strndup(s.ptr, s.len);
}

static uint32_t r_idx(KlyBinReader *r) { /* stored + 1, 0 = NONE */
    uint64_t v = kly_bin_read_varu(r);
    if (v > UINT32_MAX) r->failed = true;
    return v == 0 ? KLY_ANIM_NONE : (uint32_t)(v - 1);
}

static uint32_t r_u32v(KlyBinReader *r) {
    uint64_t v = kly_bin_read_varu(r);
    if (v > UINT32_MAX) r->failed = true;
    return (uint32_t)v;
}

/* Element counts are bounded by the remaining bytes (each element takes at
 * least one), so malformed sizes can't allocate absurd amounts. */
static uint32_t r_count(KlyBinReader *r) {
    uint64_t n = kly_bin_read_varu(r);
    if (n > kly_bin_remaining(r) || n > (1u << 24)) {
        r->failed = true;
        return 0;
    }
    return (uint32_t)n;
}

KlyAnimGraph *kly_anim_graph_read(const void *data, size_t size, KlyStrBuf *err) {
    KlyBinReader r = kly_bin_reader(data, size);
    uint32_t magic = kly_bin_read_u32(&r);
    uint64_t version = kly_bin_read_varu(&r);
    if (magic != KLY_ANIM_GRAPH_MAGIC || version < 1 || version > GRAPH_VERSION || r.failed) {
        if (err) kly_sb_append_c(err, "not an animation graph (bad magic or version)\n");
        return NULL;
    }
    char *name = r_str(&r);
    KlyAnimGraph *g = kly_anim_graph_create(name);
    kly_free(name);
    uint32_t n = r_count(&r);
    for (uint32_t i = 0; i < n && !r.failed; i++) {
        KlyAnimParamDef p = { 0 };
        p.name = r_str(&r);
        p.type = r_u32v(&r);
        p.value = kly_bin_read_f32(&r);
        p.node = r_u32v(&r);
        kly_vec_push(&g->params, p);
    }
    n = r_count(&r);
    for (uint32_t i = 0; i < n && !r.failed; i++) {
        KlyAnimMotion m = { 0 };
        m.type = r_u32v(&r);
        m.clip = kly_bin_read_u64(&r);
        m.loop = kly_bin_read_u8(&r) != 0;
        m.speed = kly_bin_read_f32(&r);
        m.param_x = r_idx(&r);
        m.param_y = r_idx(&r);
        m.node = r_u32v(&r);
        kly_vec_push(&g->motions, m);
    }
    n = r_count(&r);
    for (uint32_t i = 0; i < n && !r.failed; i++) {
        KlyAnimBlendChild c = { 0 };
        c.parent = r_u32v(&r);
        c.motion = r_u32v(&r);
        c.threshold = kly_bin_read_f32(&r);
        c.pos.x = kly_bin_read_f32(&r);
        c.pos.y = kly_bin_read_f32(&r);
        c.param = r_idx(&r);
        kly_vec_push(&g->children, c);
    }
    n = r_count(&r);
    for (uint32_t i = 0; i < n && !r.failed; i++) {
        KlyAnimLayerDef l = { 0 };
        l.name = r_str(&r);
        l.blend = r_u32v(&r);
        l.weight = kly_bin_read_f32(&r);
        l.machine = r_u32v(&r);
        l.sync = r_idx(&r);
        l.mask = r_str(&r);
        l.mask_children = kly_bin_read_u8(&r) != 0;
        l.node = r_u32v(&r);
        if (version >= 2) {
            l.additive_ref = r_u32v(&r);
            l.root_motion = r_u32v(&r);
            l.sync_timing = kly_bin_read_u8(&r) != 0;
        }
        kly_vec_push(&g->layers, l);
    }
    n = r_count(&r);
    for (uint32_t i = 0; i < n && !r.failed; i++) {
        KlyAnimMachine m = { 0 };
        m.name = r_str(&r);
        m.parent = r_idx(&r);
        m.default_state = r_idx(&r);
        m.layer = r_u32v(&r);
        m.node = r_u32v(&r);
        if (version >= 2) m.exit_only = kly_bin_read_u8(&r) != 0;
        kly_vec_push(&g->machines, m);
    }
    n = r_count(&r);
    for (uint32_t i = 0; i < n && !r.failed; i++) {
        KlyAnimState s = { 0 };
        s.name = r_str(&r);
        s.machine = r_u32v(&r);
        s.motion = r_idx(&r);
        s.speed = kly_bin_read_f32(&r);
        s.speed_param = r_idx(&r);
        s.cycle_offset = kly_bin_read_f32(&r);
        s.node = r_u32v(&r);
        s.layer = s.machine < g->machines.len ? g->machines.data[s.machine].layer : KLY_ANIM_NONE;
        kly_vec_push(&g->states, s);
    }
    n = r_count(&r);
    for (uint32_t i = 0; i < n && !r.failed; i++) {
        KlyAnimTransition t = { 0 };
        t.layer = r_u32v(&r);
        t.from = kly_bin_read_u32(&r);
        t.to = kly_bin_read_u32(&r);
        t.duration = kly_bin_read_f32(&r);
        uint8_t f = kly_bin_read_u8(&r);
        t.fixed_duration = f & 1, t.has_exit_time = (f >> 1) & 1, t.ordered_interruption = (f >> 2) & 1;
        t.can_transition_to_self = (f >> 3) & 1;
        t.offset = kly_bin_read_f32(&r);
        t.exit_time = kly_bin_read_f32(&r);
        t.interruption = r_u32v(&r);
        t.first_condition = r_u32v(&r);
        t.condition_count = r_u32v(&r);
        t.node = r_u32v(&r);
        kly_vec_push(&g->transitions, t);
    }
    n = r_count(&r);
    for (uint32_t i = 0; i < n && !r.failed; i++) {
        KlyAnimCondition c = { 0 };
        c.param = r_u32v(&r);
        c.op = r_u32v(&r);
        c.value = kly_bin_read_f32(&r);
        kly_vec_push(&g->conditions, c);
    }
    n = r_count(&r);
    for (uint32_t i = 0; i < n && !r.failed; i++) {
        KlyAnimSyncMotion s = { 0 };
        s.layer = r_u32v(&r);
        s.state = r_u32v(&r);
        s.motion = r_u32v(&r);
        kly_vec_push(&g->sync_motions, s);
    }
    if (r.failed || kly_bin_remaining(&r) != 0) {
        if (err) kly_sb_append_c(err, "truncated or malformed animation graph\n");
        kly_anim_graph_destroy(g);
        return NULL;
    }
    for (uint32_t i = 0; i < g->params.len; i++)
        if (g->params.data[i].type > KLY_ANIM_PARAM_TRIGGER) {
            if (err) kly_sb_append_c(err, "bad parameter type\n");
            kly_anim_graph_destroy(g);
            return NULL;
        }
    /* children's order is part of the data (finish keeps a sorted order stable) */
    if (!kly_anim_graph_finish(g, err)) {
        kly_anim_graph_destroy(g);
        return NULL;
    }
    return g;
}

uint64_t kly_anim_asset_id(const char *rel_path) { return kly_hash_cstr(rel_path ? rel_path : "") | 1u; }
