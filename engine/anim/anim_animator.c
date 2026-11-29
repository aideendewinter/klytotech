/* Animators: one entity's evaluation of an animation graph (see
 * anim_graph.h for the rules). The ECS layer (anim_ecs.c) owns one
 * Animator per entity with a KlyAnimator component: it binds and pulls
 * state on the main thread, evaluates on any thread, and pushes the state
 * back in entity order. Evaluation allocates only while its scratch vectors
 * grow (the first ticks). */
#include "anim_internal.h"

#include <math.h>

#define MAX_DEPTH 16
#define EVENT_CYCLES 4

typedef struct ClipBind {
    uint64_t id;
    const KlyClip *clip;
    KlyClipBinding *b;
    uint32_t *cursors;
    float start, dur;
} ClipBind;

typedef struct Leaf {
    uint32_t motion;
    float weight;
} Leaf;

/* A live state's part in this tick's layer pose. */
typedef struct Contrib {
    uint32_t state;
    float p0, p1;            /* normalised time over the tick */
    float factor;            /* transition weight */
    bool include_start;      /* entered this tick: events at p0 fire */
} Contrib;

typedef struct LayerRun {
    Contrib c[2];
    uint32_t n;
} LayerRun;

/* A layer's frozen-source chain beyond its frozen pair (KlyAnimFrozenLink). */
typedef struct FrozenChain {
    KlyAnimFrozenLink l[KLY_ANIM_MAX_FROZEN_LINKS];
    uint32_t n;
} FrozenChain;

/* One state's blend-tree collection for this tick (parameters don't change
 * while a tick evaluates): every visited motion with its weight (motion
 * weights), the leaves with weight > 0, and the length. */
typedef struct StateCache {
    uint32_t layer, state;
    uint32_t first_node, node_count;
    uint32_t first_leaf, leaf_count;
    float len;
} StateCache;

struct Animator {
    const KlyAnimGraph *g;
    uint64_t ghash;
    KlyRig *rig;
    const KlySkeleton *skel;
    uint32_t root_flags;
    int32_t root_bone;
    ClipBind *binds;
    uint32_t bind_count;
    uint32_t *motion_bind;   /* per motion: bind index, KLY_ANIM_NONE */
    KlyPoseMaskData *masks;  /* per layer */
    bool *has_mask;
    float *params;
    uint32_t param_count;
    KlyAnimLayerState *ls;
    LayerRun *run;
    FrozenChain *chains;     /* per layer */
    uint32_t layer_count;
    char **state_names;      /* per layer: name of the current state (graph swaps) */
    uint32_t names_count;
    char **graph_states;     /* the bound graph's state names (it may be freed before the rebind) */
    uint32_t graph_state_count;
    KlyPose tmp, a, b, dst, layer, rest, add;
    bool poses_ready;
    KlyVec(Leaf) leaves;     /* scratch while collecting */
    KlyVec(Leaf) cnodes, cleaves;
    KlyVec(StateCache) cache; /* this tick's collected states */
    bool ref_pass;           /* sampling an additive reference: clips at their first frame */
    float *wscratch;         /* per blend child */
    float *motion_weight;    /* per motion, last tick */
    KlyVec(AnimatorEvent) events;
    bool fresh;
    bool record;             /* collect() adds to motion_weight (the pose pass) */
    float speed;             /* the component's speed (0 while not playing) */
    float dir;               /* this tick: 1 playing forwards, -1 backwards (negative speed) */
};

Animator *animator_create(void) { return KLY_NEW(Animator); }

static void unbind(Animator *an) {
    for (uint32_t i = 0; i < an->bind_count; i++) {
        kly_clip_binding_destroy(an->binds[i].b);
        kly_free(an->binds[i].cursors);
    }
    kly_free(an->binds);
    an->binds = NULL;
    an->bind_count = 0;
    kly_free(an->motion_bind);
    an->motion_bind = NULL;
    for (uint32_t i = 0; i < an->layer_count; i++) kly_pose_mask_free(&an->masks[i]);
    kly_free(an->masks);
    kly_free(an->has_mask);
    kly_free(an->params);
    kly_free(an->ls);
    kly_free(an->run);
    kly_free(an->chains);
    kly_free(an->wscratch);
    kly_free(an->motion_weight);
    an->masks = NULL, an->has_mask = NULL, an->params = NULL, an->ls = NULL, an->run = NULL, an->chains = NULL;
    an->wscratch = NULL, an->motion_weight = NULL;
    an->layer_count = an->param_count = 0;
    if (an->poses_ready) {
        kly_pose_free(&an->tmp);
        kly_pose_free(&an->a);
        kly_pose_free(&an->b);
        kly_pose_free(&an->dst);
        kly_pose_free(&an->layer);
        kly_pose_free(&an->rest);
        kly_pose_free(&an->add);
    }
    an->poses_ready = false;
    an->g = NULL;
}

void animator_destroy(Animator *an) {
    if (!an) return;
    unbind(an);
    for (uint32_t i = 0; i < an->names_count; i++) kly_free(an->state_names[i]);
    kly_free(an->state_names);
    for (uint32_t i = 0; i < an->graph_state_count; i++) kly_free(an->graph_states[i]);
    kly_free(an->graph_states);
    kly_vec_free(&an->leaves);
    kly_vec_free(&an->cnodes);
    kly_vec_free(&an->cleaves);
    kly_vec_free(&an->cache);
    kly_vec_free(&an->events);
    kly_free(an);
}

const KlyAnimGraph *animator_graph(const Animator *an) { return an->g; }

void animator_mark_props(const Animator *an, uint8_t *mask, uint32_t count) {
    for (uint32_t i = 0; i < an->bind_count; i++) anim_binding_mark_props(an->binds[i].b, mask, count);
}
bool animator_has_root_motion(const Animator *an) { return an->g && an->root_flags && an->root_bone >= 0; }
const AnimatorEvent *animator_events(const Animator *an, uint32_t *count) {
    *count = an->events.len;
    return an->events.data;
}
const float *animator_motion_weights(const Animator *an, uint32_t *count) {
    *count = an->g ? an->g->motions.len : 0;
    return an->motion_weight;
}

static uint32_t find_bind(const Animator *an, uint64_t clip) {
    uint32_t lo = 0, hi = an->bind_count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (an->binds[mid].id < clip) lo = mid + 1;
        else hi = mid;
    }
    return lo < an->bind_count && an->binds[lo].id == clip ? lo : KLY_ANIM_NONE;
}

static void ensure_poses(Animator *an) {
    if (!an->poses_ready) {
        kly_pose_init(&an->tmp, an->rig);
        kly_pose_init(&an->a, an->rig);
        kly_pose_init(&an->b, an->rig);
        kly_pose_init(&an->dst, an->rig);
        kly_pose_init(&an->layer, an->rig);
        kly_pose_init(&an->rest, an->rig);
        kly_pose_init(&an->add, an->rig);
        an->poses_ready = true;
        return;
    }
    if (an->tmp.bone_count == kly_rig_bone_count(an->rig) && an->tmp.morph_count == kly_rig_morph_count(an->rig) &&
        an->tmp.prop_count == kly_rig_prop_count(an->rig))
        return;
    KlyPose *ps[7] = { &an->tmp, &an->a, &an->b, &an->dst, &an->layer, &an->rest, &an->add };
    for (int i = 0; i < 7; i++) kly_pose_resize(ps[i], an->rig);
}

void animator_bind(Animator *an, const KlyAnimGraph *g, const KlyAnimLibrary *lib, KlyRig *rig, const KlySkeleton *skel,
                   int32_t root_bone, uint32_t root_flags) {
    /* remember current state names so a swapped graph keeps them (from the
     * copy: a replaced graph is already gone) */
    if (an->g && an->ls) {
        for (uint32_t i = 0; i < an->names_count; i++) kly_free(an->state_names[i]);
        kly_free(an->state_names);
        an->names_count = an->layer_count;
        an->state_names = KLY_NEW_ARRAY(char *, an->names_count ? an->names_count : 1);
        for (uint32_t i = 0; i < an->layer_count; i++) {
            uint32_t s = an->ls[i].state;
            an->state_names[i] = kly_strdup(s < an->graph_state_count ? an->graph_states[s] : "");
        }
    }
    for (uint32_t i = 0; i < an->graph_state_count; i++) kly_free(an->graph_states[i]);
    kly_free(an->graph_states);
    an->graph_states = NULL;
    an->graph_state_count = 0;
    unbind(an);
    an->rig = rig;
    an->skel = skel;
    an->root_bone = root_bone;
    an->root_flags = root_flags;
    if (!g || !g->finished) return;
    an->g = g;
    an->ghash = kly_anim_graph_hash(g);
    an->graph_state_count = g->states.len;
    an->graph_states = KLY_NEW_ARRAY(char *, g->states.len ? g->states.len : 1);
    for (uint32_t i = 0; i < g->states.len; i++) an->graph_states[i] = kly_strdup(g->states.data[i].name);
    an->bind_count = g->clips.len;
    an->binds = KLY_NEW_ARRAY(ClipBind, an->bind_count ? an->bind_count : 1);
    KlyBindDesc bd = { root_flags ? root_bone : -1, root_flags };
    for (uint32_t i = 0; i < g->clips.len; i++) {
        ClipBind *cb = &an->binds[i];
        cb->id = g->clips.data[i];
        cb->clip = kly_anim_library_clip(lib, cb->id);
        if (!cb->clip) continue;
        cb->b = kly_clip_bind(cb->clip, rig, &bd);
        cb->cursors = KLY_NEW_ARRAY(uint32_t, kly_clip_binding_channel_count(cb->b) + 1);
        cb->start = cb->clip->start;
        cb->dur = cb->clip->end - cb->clip->start;
    }
    an->motion_bind = KLY_NEW_ARRAY(uint32_t, g->motions.len ? g->motions.len : 1);
    for (uint32_t i = 0; i < g->motions.len; i++) {
        const KlyAnimMotion *m = &g->motions.data[i];
        uint32_t b = m->type == KLY_MOTION_CLIP ? find_bind(an, m->clip) : KLY_ANIM_NONE;
        an->motion_bind[i] = b != KLY_ANIM_NONE && an->binds[b].b ? b : KLY_ANIM_NONE;
    }
    an->layer_count = g->layers.len;
    an->masks = KLY_NEW_ARRAY(KlyPoseMaskData, an->layer_count ? an->layer_count : 1);
    an->has_mask = KLY_NEW_ARRAY(bool, an->layer_count ? an->layer_count : 1);
    for (uint32_t i = 0; i < an->layer_count; i++) {
        const KlyAnimLayerDef *l = &g->layers.data[i];
        if (!skel || !l->mask || !*l->mask) continue;
        /* comma-separated names */
        const char *names[64];
        char buf[1024];
        size_t n = strlen(l->mask);
        if (n >= sizeof buf) n = sizeof buf - 1;
        memcpy(buf, l->mask, n);
        buf[n] = 0;
        uint32_t count = 0;
        char *s = buf;
        while (*s && count < 64) {
            while (*s == ' ' || *s == ',') s++;
            if (!*s) break;
            char *e = s;
            while (*e && *e != ',') e++;
            char *t = e;
            while (t > s && t[-1] == ' ') t--;
            bool more = *e != 0;
            *t = 0;
            names[count++] = s;
            s = more ? e + 1 : e;
        }
        kly_pose_mask_bones(&an->masks[i], skel, names, count, l->mask_children, 1.0f);
        an->has_mask[i] = true;
    }
    an->param_count = g->params.len;
    an->params = KLY_NEW_ARRAY(float, an->param_count ? an->param_count : 1);
    an->ls = KLY_NEW_ARRAY(KlyAnimLayerState, an->layer_count ? an->layer_count : 1);
    an->run = KLY_NEW_ARRAY(LayerRun, an->layer_count ? an->layer_count : 1);
    an->chains = KLY_NEW_ARRAY(FrozenChain, an->layer_count ? an->layer_count : 1);
    an->wscratch = KLY_NEW_ARRAY(float, g->children.len ? g->children.len : 1);
    an->motion_weight = KLY_NEW_ARRAY(float, g->motions.len ? g->motions.len : 1);
    ensure_poses(an);
}

/* ---- component state ---- */

static void layer_default(const KlyAnimGraph *g, uint32_t li, KlyAnimLayerState *ls) {
    memset(ls, 0, sizeof *ls);
    const KlyAnimLayerDef *l = &g->layers.data[li];
    uint32_t m = l->sync != KLY_ANIM_NONE ? g->layers.data[l->sync].machine : l->machine;
    uint32_t s = m < g->machines.len ? g->machines.data[m].default_state : KLY_ANIM_NONE;
    ls->state = s;
    ls->time = s < g->states.len ? g->states.data[s].cycle_offset : 0.0f;
    ls->transition = -1;
    ls->next_state = KLY_ANIM_NONE;
    ls->frozen_state = ls->frozen_next = KLY_ANIM_NONE;
    ls->weight = l->weight;
}

static bool layer_valid(const KlyAnimGraph *g, uint32_t li, const KlyAnimLayerState *ls) {
    const KlyAnimLayerDef *l = &g->layers.data[li];
    uint32_t layer = l->sync != KLY_ANIM_NONE ? l->sync : li;
    if (ls->state >= g->states.len || g->states.data[ls->state].layer != layer) return false;
    if (ls->transition >= 0) {
        if (ls->transition != KLY_ANIM_CROSS_FADE &&
            ((uint32_t)ls->transition >= g->transitions.len || g->transitions.data[ls->transition].layer != layer))
            return false;
        if (ls->next_state >= g->states.len || g->states.data[ls->next_state].layer != layer) return false;
    }
    if (ls->frozen && (ls->frozen_state >= g->states.len || ls->frozen_next >= g->states.len)) return false;
    return isfinite(ls->time) && isfinite(ls->next_time) && isfinite(ls->elapsed) && isfinite(ls->duration);
}

static void init_component(KlyAnimator *c, const KlyAnimGraph *g, uint64_t ghash, char *const *names, uint32_t name_count) {
    /* parameters in graph order, values kept by name */
    uint32_t np = g->params.len;
    KlyAnimParamValue *nv = KLY_NEW_ARRAY(KlyAnimParamValue, np ? np : 1);
    for (uint32_t i = 0; i < np; i++) {
        const KlyAnimParamDef *d = &g->params.data[i];
        nv[i].name = kly_strdup(d->name);
        nv[i].value = d->value;
        for (uint32_t k = 0; k < c->params.len; k++)
            if (c->params.data[k].name && strcmp(c->params.data[k].name, d->name) == 0) {
                nv[i].value = c->params.data[k].value;
                break;
            }
    }
    kly_vec_foreach(KlyAnimParamValue, p, &c->params) kly_free(p->name);
    kly_vec_clear(&c->params);
    for (uint32_t i = 0; i < np; i++) kly_vec_push(&c->params, nv[i]);
    kly_free(nv);
    /* layers: by state name when the old names are known, else by index */
    uint32_t nl = g->layers.len;
    bool same = c->layers.len == nl;
    KlyAnimLayerState *ol = KLY_NEW_ARRAY(KlyAnimLayerState, c->layers.len ? c->layers.len : 1);
    uint32_t old_n = c->layers.len;
    if (old_n) memcpy(ol, c->layers.data, sizeof *ol * old_n);
    kly_vec_resize(&c->layers, nl);
    for (uint32_t i = 0; i < nl; i++) {
        KlyAnimLayerState *ls = &c->layers.data[i];
        if (names && i < name_count && names[i]) {
            const KlyAnimLayerDef *l = &g->layers.data[i];
            uint32_t s = kly_anim_graph_find_state(g, l->sync != KLY_ANIM_NONE ? l->sync : i, names[i]);
            float w = i < old_n ? ol[i].weight : l->weight;
            float t = i < old_n ? ol[i].time : 0.0f;
            layer_default(g, i, ls);
            if (s != KLY_ANIM_NONE) ls->state = s, ls->time = isfinite(t) ? t : 0.0f;
            ls->weight = w;
        } else if (!(same && i < old_n && layer_valid(g, i, &ol[i]))) {
            layer_default(g, i, ls);
        } else {
            *ls = ol[i];
        }
    }
    kly_free(ol);
    c->ready = ghash;
}

void animator_init_component(KlyAnimator *c, const KlyAnimGraph *g) {
    init_component(c, g, kly_anim_graph_hash(g), NULL, 0);
}

void animator_pull(Animator *an, KlyAnimator *c) {
    if (!an->g) return;
    if (c->ready != an->ghash || c->layers.len != an->layer_count || c->params.len != an->param_count) {
        init_component(c, an->g, an->ghash, an->state_names, an->names_count);
        an->fresh = true;
    }
    for (uint32_t i = 0; i < an->names_count; i++) kly_free(an->state_names[i]);
    kly_free(an->state_names);
    an->state_names = NULL;
    an->names_count = 0;
    an->speed = c->playing && isfinite(c->speed) ? c->speed : 0.0f;
    for (uint32_t i = 0; i < an->param_count; i++) an->params[i] = c->params.data[i].value;
    for (uint32_t i = 0; i < an->layer_count; i++) {
        an->ls[i] = c->layers.data[i];
        an->chains[i].n = 0;
        if (!layer_valid(an->g, i, &an->ls[i])) {
            float w = an->ls[i].weight;
            layer_default(an->g, i, &an->ls[i]);
            an->ls[i].weight = w;
        }
    }
    /* the chains of frozen layers (links of other layers are dropped) */
    kly_vec_foreach(const KlyAnimFrozenLink, fl, &c->frozen_links) {
        if (fl->layer >= an->layer_count || !an->ls[fl->layer].frozen || fl->state >= an->g->states.len ||
            !isfinite(fl->time) || !isfinite(fl->weight))
            continue;
        FrozenChain *ch = &an->chains[fl->layer];
        if (ch->n < KLY_ANIM_MAX_FROZEN_LINKS) ch->l[ch->n++] = *fl;
    }
    ensure_poses(an);
}

void animator_push(const Animator *an, KlyAnimator *c) {
    if (!an->g || c->params.len != an->param_count || c->layers.len != an->layer_count) return;
    for (uint32_t i = 0; i < an->param_count; i++) c->params.data[i].value = an->params[i];
    for (uint32_t i = 0; i < an->layer_count; i++) c->layers.data[i] = an->ls[i];
    kly_vec_clear(&c->frozen_links);
    for (uint32_t i = 0; i < an->layer_count; i++)
        if (an->ls[i].frozen && an->g->layers.data[i].sync == KLY_ANIM_NONE) /* synced layers mirror theirs */
            for (uint32_t k = 0; k < an->chains[i].n; k++) kly_vec_push(&c->frozen_links, an->chains[i].l[k]);
}

/* ---- motions ---- */

/* Walks a motion's blend tree: every visited motion into cnodes, leaves
 * with weight > 0 into cleaves. */
static void collect(Animator *an, uint32_t motion, float w, uint32_t depth) {
    const KlyAnimGraph *g = an->g;
    if (motion >= g->motions.len || depth > MAX_DEPTH) return;
    kly_vec_push(&an->cnodes, ((Leaf){ motion, w }));
    const KlyAnimMotion *m = &g->motions.data[motion];
    if (m->type == KLY_MOTION_CLIP) {
        if (w > 0.0f) kly_vec_push(&an->cleaves, ((Leaf){ motion, w }));
        return;
    }
    float *cw = &an->wscratch[m->first_child];
    kly_anim_blend_weights(g, motion, an->params, cw);
    for (uint32_t i = 0; i < m->child_count; i++)
        if (cw[i] > 0.0f) collect(an, g->children.data[m->first_child + i].motion, w * cw[i], depth + 1);
}

static float clip_length(const Animator *an, uint32_t motion) {
    const KlyAnimMotion *m = &an->g->motions.data[motion];
    uint32_t b = an->motion_bind[motion];
    float dur = b != KLY_ANIM_NONE ? an->binds[b].dur : 0.0f;
    float sp = m->speed != 0.0f ? fabsf(m->speed) : 1.0f;
    return dur / sp;
}

static uint32_t state_motion(const Animator *an, uint32_t layer, uint32_t state) {
    const KlyAnimGraph *g = an->g;
    if (g->layers.data[layer].sync != KLY_ANIM_NONE) {
        for (uint32_t i = 0; i < g->sync_motions.len; i++)
            if (g->sync_motions.data[i].layer == layer && g->sync_motions.data[i].state == state)
                return g->sync_motions.data[i].motion;
    }
    return state < g->states.len ? g->states.data[state].motion : KLY_ANIM_NONE;
}

/* The state's leaves (at weight 1) and length in seconds (weighted mean of
 * the leaves), collected once per tick. */
static StateCache state_cache(Animator *an, uint32_t layer, uint32_t state) {
    kly_vec_foreach(const StateCache, c, &an->cache) if (c->state == state && c->layer == layer) return *c;
    StateCache sc = { layer, state, an->cnodes.len, 0, an->cleaves.len, 0, 1.0f };
    uint32_t m = state_motion(an, layer, state);
    if (m != KLY_ANIM_NONE) collect(an, m, 1.0f, 0);
    sc.node_count = an->cnodes.len - sc.first_node;
    sc.leaf_count = an->cleaves.len - sc.first_leaf;
    float sw = 0.0f, len = 0.0f;
    for (uint32_t i = 0; i < sc.leaf_count; i++) {
        const Leaf *l = &an->cleaves.data[sc.first_leaf + i];
        sw += l->weight;
        len += l->weight * clip_length(an, l->motion);
    }
    sc.len = sw > 0.0f && len > 1e-6f ? len / sw : 1.0f;
    kly_vec_push(&an->cache, sc);
    return sc;
}

/* Length of a state in seconds; in the pose pass, records its motions'
 * weights scaled by w. */
static float collect_state(Animator *an, uint32_t layer, uint32_t state, float w) {
    StateCache sc = state_cache(an, layer, state);
    if (an->record)
        for (uint32_t i = 0; i < sc.node_count; i++) {
            const Leaf *n = &an->cnodes.data[sc.first_node + i];
            an->motion_weight[n->motion] += w * n->weight;
        }
    return sc.len;
}

/* Normalised time per second of a state (layer = the timing layer). Synced
 * layers with sync_timing mix their lengths into their source's. */
static float state_rate(Animator *an, uint32_t layer, uint32_t state) {
    const KlyAnimGraph *g = an->g;
    if (state >= g->states.len) return 0.0f;
    const KlyAnimState *s = &g->states.data[state];
    float sp = s->speed;
    if (s->speed_param < an->param_count) sp *= an->params[s->speed_param];
    float len = state_cache(an, layer, state).len;
    for (uint32_t li = 0; li < an->layer_count; li++) {
        const KlyAnimLayerDef *l = &g->layers.data[li];
        if (l->sync != layer || !l->sync_timing) continue;
        float w = an->ls[li].weight;
        w = w < 0.0f ? 0.0f : w > 1.0f ? 1.0f : w;
        if (!(w > 0.0f)) continue;
        len += (state_cache(an, li, state).len - len) * w;
    }
    float r = sp / len * an->dir;
    return isfinite(r) ? r : 0.0f;
}

static float leaf_time(const ClipBind *cb, bool loop, float phase) {
    float f;
    if (loop) {
        f = phase - floorf(phase);
    } else {
        f = phase < 0.0f ? 0.0f : phase > 1.0f ? 1.0f : phase;
    }
    return cb->start + f * cb->dur;
}

/* ---- transitions ---- */

static bool cond_holds(const Animator *an, const KlyAnimCondition *c) {
    const KlyAnimParamDef *d = &an->g->params.data[c->param];
    float v = an->params[c->param];
    bool integral = d->type != KLY_ANIM_PARAM_FLOAT;
    switch (c->op) {
    case KLY_COND_IF: return v != 0.0f;
    case KLY_COND_IF_NOT: return v == 0.0f;
    case KLY_COND_GREATER: return v > c->value;
    case KLY_COND_LESS: return v < c->value;
    case KLY_COND_EQUALS: return integral ? floorf(v + 0.5f) == floorf(c->value + 0.5f) : v == c->value;
    case KLY_COND_NOT_EQUAL: return integral ? floorf(v + 0.5f) != floorf(c->value + 0.5f) : v != c->value;
    default: return false;
    }
}

static bool conds_hold(const Animator *an, const KlyAnimTransition *t) {
    for (uint32_t i = 0; i < t->condition_count; i++)
        if (!cond_holds(an, &an->g->conditions.data[t->first_condition + i])) return false;
    return true;
}

static void consume_triggers(Animator *an, const KlyAnimTransition *t) {
    for (uint32_t i = 0; i < t->condition_count; i++) {
        const KlyAnimCondition *c = &an->g->conditions.data[t->first_condition + i];
        if (an->g->params.data[c->param].type == KLY_ANIM_PARAM_TRIGGER) an->params[c->param] = 0.0f;
    }
}

/* Exit-time crossing over the tick: (p0, p1] playing forwards, [p1, p0)
 * backwards; true with the normalised crossing time. */
static bool exit_crossing(const KlyAnimTransition *t, float p0, float p1, float *pc) {
    float et = t->exit_time;
    float c;
    if (p1 > p0) {
        if (et < 1.0f) {
            float k = floorf(p0 - et) + 1.0f;
            c = k + et;
        } else {
            c = et;
            if (!(c > p0)) return false;
        }
        if (c > p1) return false;
    } else if (p1 < p0) {
        if (et < 1.0f) {
            float k = ceilf(p0 - et) - 1.0f; /* the last k + et below p0 */
            c = k + et;
        } else {
            c = et;
            if (!(c < p0)) return false;
        }
        if (c < p1) return false;
    } else {
        return false;
    }
    *pc = c;
    return true;
}

typedef struct Candidate {
    uint32_t index;
    float tc;                /* seconds into the tick */
} Candidate;

/* A transition from `list_from` (a state, a machine, or any state) of the
 * layer that fires now. state: the state its exit time is measured on,
 * with normalised times p0 -> p1 over the tick at `rate` per second.
 * skip: the running transition (excluded); before: with ordered
 * interruption, only indices below it. */
static bool scan(Animator *an, uint32_t layer, uint32_t list_from, uint32_t state, float p0, float p1, float rate,
                 int32_t skip, uint32_t before, uint32_t avoid_to, Candidate *out) {
    const KlyAnimGraph *g = an->g;
    for (uint32_t i = 0; i < g->transitions.len; i++) {
        const KlyAnimTransition *t = &g->transitions.data[i];
        if (t->layer != layer || t->from != list_from || (int32_t)i == skip || i >= before) continue;
        if (list_from == KLY_ANIM_ANY_STATE && !t->can_transition_to_self && t->to == avoid_to) continue;
        if (!conds_hold(an, t)) continue;
        float tc = 0.0f;
        if (t->has_exit_time) {
            float pc;
            if (state >= g->states.len || !(rate != 0.0f) || !exit_crossing(t, p0, p1, &pc)) continue;
            tc = (pc - p0) / rate;
            if (!(tc >= 0.0f)) tc = 0.0f;
        }
        out->index = i;
        out->tc = tc;
        return true;
    }
    return false;
}

/* The state's own transitions, then its enclosing machines' (innermost
 * first; exit-only machines are skipped). */
static bool scan_state(Animator *an, uint32_t layer, uint32_t state, float p0, float p1, float rate, int32_t skip,
                       uint32_t before, Candidate *out) {
    const KlyAnimGraph *g = an->g;
    if (state >= g->states.len) return false;
    if (scan(an, layer, state, state, p0, p1, rate, skip, before, KLY_ANIM_NONE, out)) return true;
    uint32_t m = g->states.data[state].machine, guard = 0;
    while (m != KLY_ANIM_NONE && m < g->machines.len && guard++ < 64) {
        if (!g->machines.data[m].exit_only &&
            scan(an, layer, KLY_ANIM_FROM_MACHINE | m, state, p0, p1, rate, skip, before, KLY_ANIM_NONE, out))
            return true;
        m = g->machines.data[m].parent;
    }
    return false;
}

static uint32_t machine_default_state(const KlyAnimGraph *g, uint32_t m) {
    uint32_t s = m < g->machines.len ? g->machines.data[m].default_state : KLY_ANIM_NONE;
    return s < g->states.len ? s : KLY_ANIM_NONE;
}

/* Destination of transition ti fired from `from_state`. Exits are Unity's:
 * leaving machine X evaluates the transitions from X's node (conditions
 * only, in priority order, not ti itself); one to exit leaves the next
 * machine up the same way; with none, the enclosing machine's default
 * state (the root's own default at the top). */
static uint32_t resolve_to(Animator *an, uint32_t ti, uint32_t from_state) {
    const KlyAnimGraph *g = an->g;
    const KlyAnimTransition *t = &g->transitions.data[ti];
    if (t->to != KLY_ANIM_TO_EXIT) return t->to;
    uint32_t x = t->from != KLY_ANIM_ANY_STATE && (t->from & KLY_ANIM_FROM_MACHINE) ? t->from & ~KLY_ANIM_FROM_MACHINE
                 : t->from < g->states.len                                         ? g->states.data[t->from].machine
                 : from_state < g->states.len                                      ? g->states.data[from_state].machine
                                                                                   : KLY_ANIM_NONE;
    for (uint32_t guard = 0; x < g->machines.len && guard < MAX_DEPTH; guard++) {
        int32_t found = -1;
        for (uint32_t i = 0; i < g->transitions.len && found < 0; i++) {
            const KlyAnimTransition *u = &g->transitions.data[i];
            if (i != ti && u->layer == t->layer && u->from == (KLY_ANIM_FROM_MACHINE | x) && conds_hold(an, u))
                found = (int32_t)i;
        }
        uint32_t parent = g->machines.data[x].parent;
        if (found >= 0) {
            const KlyAnimTransition *u = &g->transitions.data[found];
            consume_triggers(an, u);
            if (u->to != KLY_ANIM_TO_EXIT) return u->to;
            if (parent == KLY_ANIM_NONE) break;
            x = parent; /* leaves the enclosing machine too */
            continue;
        }
        uint32_t s = machine_default_state(g, parent != KLY_ANIM_NONE ? parent : x);
        return s != KLY_ANIM_NONE ? s : from_state;
    }
    uint32_t s = machine_default_state(g, x);
    return s != KLY_ANIM_NONE ? s : from_state;
}

static void push_contrib(LayerRun *run, uint32_t state, float p0, float p1, float factor, bool include_start) {
    if (run->n < 2) run->c[run->n++] = (Contrib){ state, p0, p1, factor, include_start };
}

static void end_transition(Animator *an, uint32_t layer, uint32_t to, float time) {
    KlyAnimLayerState *ls = &an->ls[layer];
    ls->state = to;
    ls->time = time;
    ls->transition = -1;
    ls->next_state = KLY_ANIM_NONE;
    ls->frozen = false;
    ls->elapsed = ls->duration = 0.0f;
    an->chains[layer].n = 0;
}

/* Starts transition ti from `from_state` (whose length scales a relative
 * duration); `remaining` seconds of the tick are already spent in it. */
static void start_transition(Animator *an, uint32_t layer, uint32_t ti, uint32_t from_state, float remaining,
                             const Contrib *src) {
    const KlyAnimGraph *g = an->g;
    const KlyAnimTransition *t = &g->transitions.data[ti];
    KlyAnimLayerState *ls = &an->ls[layer];
    LayerRun *run = &an->run[layer];
    uint32_t to = resolve_to(an, ti, from_state);
    float dur = t->duration;
    if (!t->fixed_duration) dur *= collect_state(an, layer, from_state, 1.0f);
    float rd = state_rate(an, layer, to);
    float d0 = t->offset;
    float d1 = d0 + rd * remaining;
    ls->transition = (int32_t)ti;
    ls->next_state = to;
    ls->next_time = d1;
    ls->elapsed = remaining;
    ls->duration = dur;
    run->n = 0;
    if (!(ls->elapsed < ls->duration)) { /* done within the tick */
        end_transition(an, layer, to, d1);
        push_contrib(run, to, d0, d1, 1.0f, true);
        return;
    }
    float w = ls->elapsed / ls->duration;
    if (src && !ls->frozen) push_contrib(run, src->state, src->p0, src->p1, 1.0f - w, false);
    push_contrib(run, to, d0, d1, w, true);
}

/* Chains the current blend (frozen source -> D at weight w) as one more
 * snapshot; a full chain first collapses its oldest pair to the heavier half. */
static void chain_freeze(Animator *an, uint32_t li, uint32_t d, float td, float w) {
    KlyAnimLayerState *ls = &an->ls[li];
    FrozenChain *ch = &an->chains[li];
    if (ch->n == KLY_ANIM_MAX_FROZEN_LINKS) {
        if (ls->frozen_weight >= 0.5f) ls->frozen_state = ls->frozen_next, ls->frozen_time = ls->frozen_next_time;
        ls->frozen_next = ch->l[0].state;
        ls->frozen_next_time = ch->l[0].time;
        ls->frozen_weight = ch->l[0].weight;
        for (uint32_t k = 1; k < ch->n; k++) ch->l[k - 1] = ch->l[k];
        ch->n--;
    }
    ch->l[ch->n++] = (KlyAnimFrozenLink){ li, d, td, w };
}

static void tick_layer(Animator *an, uint32_t li, float dt) {
    const KlyAnimGraph *g = an->g;
    KlyAnimLayerState *ls = &an->ls[li];
    LayerRun *run = &an->run[li];
    run->n = 0;
    if (ls->transition < 0) {
        uint32_t s = ls->state;
        float r = state_rate(an, li, s);
        float p0 = ls->time, p1 = p0 + r * dt;
        Candidate c;
        bool fired = scan(an, li, KLY_ANIM_ANY_STATE, s, p0, p1, r, -1, UINT32_MAX, s, &c) ||
                     scan_state(an, li, s, p0, p1, r, -1, UINT32_MAX, &c);
        ls->time = p1;
        if (!fired) {
            push_contrib(run, s, p0, p1, 1.0f, an->fresh);
            return;
        }
        consume_triggers(an, &g->transitions.data[c.index]);
        Contrib src = { s, p0, p1, 1.0f, an->fresh };
        start_transition(an, li, c.index, s, dt - c.tc, &src);
        return;
    }
    /* in a transition (or a scripted cross fade, which nothing interrupts) */
    const KlyAnimTransition *t = (uint32_t)ls->transition < g->transitions.len ? &g->transitions.data[ls->transition] : NULL;
    uint32_t S = ls->state, D = ls->next_state;
    float rs = ls->frozen ? 0.0f : state_rate(an, li, S);
    float rd = state_rate(an, li, D);
    float s0 = ls->time, s1 = s0 + rs * dt, d0 = ls->next_time, d1 = d0 + rd * dt;
    Candidate c;
    bool fired = false;
    uint32_t from_state = S;
    if (t && t->interruption != KLY_INTERRUPT_NONE) {
        uint32_t before = t->ordered_interruption ? (uint32_t)ls->transition : UINT32_MAX;
        fired = scan(an, li, KLY_ANIM_ANY_STATE, D, d0, d1, rd, ls->transition, UINT32_MAX, D, &c);
        if (fired) from_state = KLY_ANIM_ANY_STATE;
        for (int k = 0; k < 2 && !fired; k++) {
            bool src_first = t->interruption == KLY_INTERRUPT_SOURCE || t->interruption == KLY_INTERRUPT_SOURCE_THEN_DESTINATION;
            bool use_src = k == 0 ? src_first : !src_first;
            bool allowed = use_src ? t->interruption != KLY_INTERRUPT_DESTINATION
                                   : t->interruption != KLY_INTERRUPT_SOURCE;
            if (!allowed) continue;
            if (use_src) fired = scan_state(an, li, S, s0, s1, rs, ls->transition, before, &c), from_state = S;
            else fired = scan_state(an, li, D, d0, d1, rd, ls->transition, UINT32_MAX, &c), from_state = D;
        }
    }
    if (fired) {
        consume_triggers(an, &g->transitions.data[c.index]);
        float ts = s0 + rs * c.tc, td = d0 + rd * c.tc;
        float w = ls->duration > 0.0f ? (ls->elapsed + c.tc) / ls->duration : 1.0f;
        if (w > 1.0f) w = 1.0f;
        if (ls->frozen) {
            chain_freeze(an, li, D, td, w); /* the frozen blend -> D becomes one more snapshot */
        } else {
            ls->frozen = true;
            ls->frozen_state = S, ls->frozen_time = ts;
            ls->frozen_next = D, ls->frozen_next_time = td;
            ls->frozen_weight = w;
            an->chains[li].n = 0;
        }
        uint32_t new_src = from_state == KLY_ANIM_ANY_STATE ? (w >= 0.5f ? D : S) : from_state;
        ls->state = new_src;
        ls->time = new_src == D ? td : ts;
        start_transition(an, li, c.index, new_src, dt - c.tc, NULL);
        return;
    }
    if (!ls->frozen) ls->time = s1;
    ls->next_time = d1;
    ls->elapsed += dt;
    if (!(ls->elapsed < ls->duration)) {
        end_transition(an, li, D, d1);
        push_contrib(run, D, d0, d1, 1.0f, false);
        return;
    }
    float w = ls->elapsed / ls->duration;
    if (!ls->frozen) push_contrib(run, S, s0, s1, 1.0f - w, false);
    push_contrib(run, D, d0, d1, w, false);
}

/* ---- sampling ---- */

static void sample_state(Animator *an, uint32_t layer, uint32_t state, float phase, float factor, KlyPose *out) {
    kly_pose_reset(out, an->rig);
    collect_state(an, layer, state, factor);
    StateCache sc = state_cache(an, layer, state);
    float total = 0.0f;
    for (uint32_t i = 0; i < sc.leaf_count; i++) {
        const Leaf *l = &an->cleaves.data[sc.first_leaf + i];
        uint32_t b = an->motion_bind[l->motion];
        if (b == KLY_ANIM_NONE) continue;
        const ClipBind *cb = &an->binds[b];
        float t = an->ref_pass ? cb->start : leaf_time(cb, an->g->motions.data[l->motion].loop, phase);
        if (total == 0.0f) {
            kly_clip_sample(cb->b, t, out, cb->cursors);
        } else {
            kly_pose_reset(&an->tmp, an->rig);
            kly_clip_sample(cb->b, t, &an->tmp, cb->cursors);
            kly_pose_blend(out, out, &an->tmp, l->weight / (total + l->weight), NULL);
        }
        total += l->weight;
    }
}

static bool layer_has_root(const Animator *an, uint32_t li) {
    uint32_t r = an->g->layers.data[li].root_motion;
    return r == KLY_LAYER_ROOT_ON || (r == KLY_LAYER_ROOT_AUTO && li == 0);
}

/* Events and root motion of a live state's leaves over the tick. */
static void leaf_effects(Animator *an, uint32_t layer, const Contrib *c, float layer_weight, bool root,
                         KlyVec3 *rpos, KlyQuat *rrot, float *rw) {
    StateCache sc = state_cache(an, layer, c->state);
    for (uint32_t i = 0; i < sc.leaf_count; i++) {
        const Leaf *l = &an->cleaves.data[sc.first_leaf + i];
        uint32_t b = an->motion_bind[l->motion];
        float lw = l->weight * c->factor;
        if (b == KLY_ANIM_NONE || !(lw > 0.0f)) continue;
        const ClipBind *cb = &an->binds[b];
        bool loop = an->g->motions.data[l->motion].loop;
        float w = lw * layer_weight;
        const KlyClip *clip = cb->clip;
        if (w > 0.0f && clip->events.len && cb->dur > 0.0f) {
            float p0 = c->p0, p1 = c->p1;
            bool fwd = p1 >= p0;
            if (!loop) {
                p0 = p0 < 0 ? 0 : p0 > 1 ? 1 : p0;
                p1 = p1 < 0 ? 0 : p1 > 1 ? 1 : p1;
            }
            float lo = fwd ? p0 : p1, hi = fwd ? p1 : p0;
            float k0 = loop ? floorf(lo) : 0.0f, k1 = loop ? floorf(hi) : 0.0f;
            if (k1 - k0 > EVENT_CYCLES) k0 = k1 - EVENT_CYCLES;
            for (float k = fwd ? k0 : k1; fwd ? k <= k1 : k >= k0; k += fwd ? 1.0f : -1.0f)
                for (uint32_t e = 0; e < clip->events.len; e++) {
                    uint32_t ei = fwd ? e : clip->events.len - 1 - e;
                    float ph = k + (clip->events.data[ei].time - cb->start) / cb->dur;
                    bool in = fwd ? ((c->include_start ? ph >= p0 : ph > p0) && ph <= p1)
                                  : ((c->include_start ? ph <= p0 : ph < p0) && ph >= p1);
                    if (in) kly_vec_push(&an->events, ((AnimatorEvent){ cb->id, ei, w }));
                }
        }
        if (root && an->root_flags && an->root_bone >= 0) {
            float t0 = leaf_time(cb, loop, c->p0), t1 = leaf_time(cb, loop, c->p1);
            float wf = loop ? floorf(c->p1) - floorf(c->p0) : 0.0f;
            int32_t wraps = !(wf > -1000.0f) ? -1000 : !(wf < 1000.0f) ? 1000 : (int32_t)wf;
            KlyTransform d = kly_clip_root_motion(cb->b, t0, t1, wraps);
            *rpos = kly_v3_add(*rpos, kly_v3_scale(d.pos, lw));
            *rrot = *rw == 0.0f ? d.rot : kly_quat_nlerp(*rrot, d.rot, lw / (*rw + lw));
            *rw += lw;
        }
    }
}

/* Weights of a frozen chain's entries: the pair's source, its destination,
 * then each link (each blended over everything before it). */
static uint32_t frozen_weights(const KlyAnimLayerState *ls, const FrozenChain *ch, float *blend, float *contrib) {
    uint32_t n = 2 + ch->n;
    blend[0] = 0.0f;
    blend[1] = ls->frozen_weight;
    for (uint32_t k = 0; k < ch->n; k++) blend[2 + k] = ch->l[k].weight;
    float tail = 1.0f;
    for (uint32_t j = n; j-- > 0;) {
        contrib[j] = (j ? blend[j] : 1.0f) * tail;
        if (j) tail *= 1.0f - blend[j];
    }
    return n;
}

static void eval_layer(Animator *an, uint32_t li, KlyPose *target, float lw) {
    const KlyAnimLayerState *ls = &an->ls[li];
    const LayerRun *run = &an->run[li];
    if (ls->transition < 0 || run->n == 0) {
        uint32_t s = run->n ? run->c[0].state : ls->state;
        float t = run->n ? run->c[0].p1 : ls->time;
        sample_state(an, li, s, t, lw, target);
        return;
    }
    float w = ls->duration > 0.0f ? ls->elapsed / ls->duration : 1.0f;
    if (w > 1.0f) w = 1.0f;
    if (ls->frozen) {
        const FrozenChain *ch = &an->chains[li];
        float blend[2 + KLY_ANIM_MAX_FROZEN_LINKS], contrib[2 + KLY_ANIM_MAX_FROZEN_LINKS];
        uint32_t n = frozen_weights(ls, ch, blend, contrib);
        float src = lw * (1.0f - w);
        sample_state(an, li, ls->frozen_state, ls->frozen_time, src * contrib[0], &an->a);
        for (uint32_t j = 1; j < n; j++) {
            if (!(blend[j] > 0.0f)) continue;
            uint32_t st = j == 1 ? ls->frozen_next : ch->l[j - 2].state;
            float tm = j == 1 ? ls->frozen_next_time : ch->l[j - 2].time;
            sample_state(an, li, st, tm, src * contrib[j], &an->b);
            kly_pose_blend(&an->a, &an->a, &an->b, blend[j], NULL);
        }
    } else {
        sample_state(an, li, ls->state, ls->time, lw * (1.0f - w), &an->a);
    }
    sample_state(an, li, ls->next_state, ls->next_time, lw * w, &an->dst);
    kly_pose_blend(target, &an->a, &an->dst, w, NULL);
}

/* Mask weight of a layer at the root-motion bone. */
static float root_mask(const Animator *an, uint32_t li) {
    if (!an->has_mask[li] || an->root_bone < 0 || (uint32_t)an->root_bone >= an->masks[li].bone_count) return 1.0f;
    return an->masks[li].bones[an->root_bone];
}

void animator_eval(Animator *an, float dt, KlyPose *out, KlyTransform *root_delta) {
    kly_vec_clear(&an->events);
    *root_delta = kly_transform_identity();
    const KlyAnimGraph *g = an->g;
    if (!g) return;
    /* states run backwards with a negative speed; transitions still advance */
    float sdt = dt * an->speed;
    an->dir = sdt < 0.0f ? -1.0f : 1.0f;
    dt = fabsf(sdt);
    kly_vec_clear(&an->cache);
    kly_vec_clear(&an->cnodes);
    kly_vec_clear(&an->cleaves);
    for (uint32_t i = 0; i < g->motions.len; i++) an->motion_weight[i] = 0.0f;
    an->record = false;
    /* state machines: own machines first, then synced layers follow */
    for (uint32_t li = 0; li < an->layer_count; li++)
        if (g->layers.data[li].sync == KLY_ANIM_NONE) tick_layer(an, li, dt);
    for (uint32_t li = 0; li < an->layer_count; li++) {
        uint32_t src = g->layers.data[li].sync;
        if (src == KLY_ANIM_NONE) continue;
        float w = an->ls[li].weight;
        an->ls[li] = an->ls[src];
        an->ls[li].weight = w;
        an->run[li] = an->run[src];
        an->chains[li] = an->chains[src];
    }
    /* poses (the pass that reports motion weights) */
    for (uint32_t li = 0; li < an->layer_count; li++) {
        float lw = li == 0 ? 1.0f : an->ls[li].weight;
        if (lw > 1.0f) lw = 1.0f;
        if (li > 0 && !(lw > 0.0f)) continue;
        an->record = true;
        if (li == 0) {
            eval_layer(an, 0, out, 1.0f);
            continue;
        }
        eval_layer(an, li, &an->layer, lw);
        an->record = false;
        KlyPoseMask mask = an->has_mask[li] ? kly_pose_mask_of(&an->masks[li]) : (KlyPoseMask){ 0 };
        const KlyPoseMask *mp = an->has_mask[li] ? &mask : NULL;
        if (g->layers.data[li].blend == KLY_LAYER_ADDITIVE) {
            if (g->layers.data[li].additive_ref == KLY_ADDITIVE_FIRST_FRAME) {
                /* the same blend of motions at their clips' first frames */
                an->ref_pass = true;
                eval_layer(an, li, &an->rest, lw);
                an->ref_pass = false;
            } else {
                kly_pose_reset(&an->rest, an->rig);
            }
            kly_pose_make_additive(&an->add, &an->layer, &an->rest);
            kly_pose_add(out, out, &an->add, lw, mp);
        } else {
            kly_pose_blend(out, out, &an->layer, lw, mp);
        }
    }
    an->record = false;
    /* events (every layer) and root motion (the layers that have it, combined like their poses) */
    bool root_any = false;
    KlyTransform root = kly_transform_identity();
    for (uint32_t li = 0; li < an->layer_count; li++) {
        float lw = li == 0 ? 1.0f : KLY_MIN(an->ls[li].weight, 1.0f);
        if (!(lw > 0.0f)) continue;
        bool has_root = layer_has_root(an, li);
        KlyVec3 rpos = kly_v3(0, 0, 0);
        KlyQuat rrot = kly_quat_identity();
        float rw = 0.0f;
        const LayerRun *run = &an->run[li];
        for (uint32_t k = 0; k < run->n; k++)
            if (run->c[k].factor > 0.0f) leaf_effects(an, li, &run->c[k], lw, has_root, &rpos, &rrot, &rw);
        if (!(rw > 0.0f)) continue;
        KlyTransform d = { kly_v3_scale(rpos, 1.0f / rw), kly_quat_norm(rrot), kly_v3(1, 1, 1) };
        float k = li == 0 ? 1.0f : lw * root_mask(an, li);
        if (g->layers.data[li].blend == KLY_LAYER_ADDITIVE && li > 0) {
            root.pos = kly_v3_add(root.pos, kly_v3_scale(d.pos, k));
            root.rot = kly_quat_norm(kly_quat_mul(root.rot, kly_quat_nlerp(kly_quat_identity(), d.rot, k)));
        } else if (!root_any) {
            root.pos = kly_v3_scale(d.pos, k);
            root.rot = kly_quat_nlerp(kly_quat_identity(), d.rot, k);
        } else {
            root.pos = kly_v3_lerp(root.pos, d.pos, k);
            root.rot = kly_quat_nlerp(root.rot, d.rot, k);
        }
        root_any = true;
    }
    if (root_any && an->root_flags && an->root_bone >= 0) {
        root_delta->pos = root.pos;
        root_delta->rot = kly_quat_norm(root.rot);
    }
    an->fresh = false;
}
