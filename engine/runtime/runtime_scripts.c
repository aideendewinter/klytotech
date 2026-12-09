/* Klytotech runtime — component scripts (kly/script.h).
 *
 * A script module registers each script through the game API
 * (script_register): the runtime registers its component (tagged with the
 * module, with an observer for on_destroy) and, once per load of the
 * module, four systems tagged with it, which the module host removes on
 * unload like any module's:
 *   PreUpdate    scripts.attach   .player scripts onto the player
 *   Update       scripts.update   on_shift, lifecycle, on_start,
 *                                 on_fixed_update, on_update
 *   PostUpdate   scripts.late     on_late_update
 *   PhysicsSync  scripts.contacts trigger / collision callbacks, after
 *                                 every world's step (order: last)
 * All are exclusive main-thread systems, so callbacks run one at a time
 * in a fixed order: scripts by (options.order, name), entities by GUID
 * (entities without one after, by handle), contacts in the physics' sorted
 * order (worlds by key), characters by GUID.
 *
 * Lifecycle state is in the component (script_flags), so a hot reload or
 * a save keeps it. The runtime only keeps what it derives every tick
 * (instance lists, contact notes) and the character contacts of the last
 * step (to tell enter from stay). */
#include "kly/prefab.h"
#include "kly/rng.h"
#include "kly/script.h"

#include "runtime_internal.h"

#include <stdlib.h>

typedef struct RtScripts RtScripts;

typedef struct RtSortEnt {
    uint64_t key;
    KlyEntity e;
} RtSortEnt;
typedef KlyVec(RtSortEnt) RtSortVec;

typedef struct RtScript {
    char *name;
    KlyId id;
    const KlyScriptDef *def;   /* NULL while its module isn't loaded */
    KlyModuleCtx *ctx;
    uint32_t module;
    int32_t order;
    bool player;
    KlyQuery *query;
    KlyVec(KlyEntity) inst;    /* this tick's instances, GUID order */
    uint64_t inst_tick;        /* tick + 1 they were gathered for */
    RtScripts *owner;
} RtScript;

typedef struct RtScriptGroup {
    RtScripts *owner;
    uint32_t module;
    uint32_t generation;       /* the module load its systems belong to */
} RtScriptGroup;

enum { NOTE_ENTER, NOTE_STAY, NOTE_EXIT };

/* One contact of this tick, for both sides. */
typedef struct RtNote {
    RtWorld *rw;
    KlyEntity a, b;
    uint8_t phase;
    bool trigger;
    KlyVec3 point, normal;     /* physics space; normal from a to b */
    float penetration;
} RtNote;

typedef struct RtCharTouch {
    uint64_t key;
    KlyEntity other;
    bool sensor;
} RtCharTouch;
typedef KlyVec(RtCharTouch) RtTouchVec;

typedef struct RtCharPrev {
    KlyEntity e;
    RtTouchVec touches;        /* sorted by (key, other) */
} RtCharPrev;

/* A queued event (kly_send, kly_broadcast): delivered in the tick it was
 * sent (sent_tick), so none waits across a tick boundary. */
typedef struct RtEvent {
    uint64_t sent_tick;
    KlyEntity sender, target;
    bool broadcast;
    KlyEntity entity;
    double value;
    KlyVec3 vec;
    char name[KLY_EVENT_TEXT_MAX];
    char text[KLY_EVENT_TEXT_MAX];
} RtEvent;

/* A timer due in this tick's pass. */
typedef struct RtDue {
    uint64_t due, id;
} RtDue;

typedef struct RtFindQuery {
    KlyId id;
    KlyQuery *q;
} RtFindQuery;

struct RtScripts {
    KlyRuntime *rt;
    KlyVec(RtScript *) all;
    KlyVec(RtScript *) order;  /* loaded scripts, execution order */
    KlyVec(RtScriptGroup *) groups;
    KlyQuery *players;
    KlyVec(RtFindQuery) finds;
    RtSortVec scratch, find_scratch;
    bool want_contacts, want_shift;
    bool shutting_down;
    /* this tick's contacts and shift events */
    uint64_t notes_tick, shift_tick;
    KlyVec(RtNote) notes;
    KlyVec(KlyShiftEvent) shift_events;
    KlyVec(RtCharPrev) chars;  /* character contacts of the last step */
    /* events sent this tick and not delivered yet (kly_send) */
    KlyVec(RtEvent) events;
    uint64_t events_tick;      /* tick + 1 the sent count is for */
    uint32_t events_sent;
    bool events_full_warned;
    KlyVec(RtDue) due;         /* the timer pass's scratch */
    KlyMap prefabs;            /* asset GUID -> KlyPrefab *, parsed on first spawn */
};

static RtScripts *scripts_of(KlyRuntime *rt);

/* ---- helpers ---- */

/* By GUID; entities without one last, by handle (sort_ent_cmp). */
static uint64_t sort_key(KlyEcs *ecs, KlyEntity e) {
    uint64_t g = kly_entity_guid(ecs, e);
    return g ? g : UINT64_MAX;
}

static int sort_ent_cmp(const void *a, const void *b) {
    const RtSortEnt *x = a, *y = b;
    if (x->key != y->key) return x->key < y->key ? -1 : 1;
    return x->e < y->e ? -1 : x->e > y->e;
}

static int script_cmp(const void *a, const void *b) {
    const RtScript *x = *(RtScript *const *)a, *y = *(RtScript *const *)b;
    if (x->order != y->order) return x->order < y->order ? -1 : 1;
    return strcmp(x->name, y->name);
}

static void resort(RtScripts *S) {
    kly_vec_clear(&S->order);
    S->want_contacts = S->want_shift = false;
    kly_vec_foreach(RtScript *, p, &S->all) {
        const KlyScriptDef *d = (*p)->def;
        if (!d) continue;
        kly_vec_push(&S->order, *p);
        if (d->on_trigger_enter || d->on_trigger_stay || d->on_trigger_exit || d->on_collision_enter ||
            d->on_collision_stay || d->on_collision_exit)
            S->want_contacts = true;
        if (d->on_shift) S->want_shift = true;
    }
    if (S->order.len > 1) qsort(S->order.data, S->order.len, sizeof(RtScript *), script_cmp);
}

/* Which callback a context is for: part of its random seed. */
enum { SALT_REMOVED = 1, SALT_SHIFT, SALT_AWAKE, SALT_START, SALT_STEP, SALT_CONTACT = 16, SALT_TIMER = 32,
       SALT_EVENT = 33 };

/* salt tells the callbacks of one tick apart (and the contacts and shift
 * events within one): with the world seed, the entity's GUID, the script
 * and the tick it seeds the context's random numbers (kly_random), so
 * they depend on nothing else (worker count, other scripts, a save). */
static KlyScript call_ctx(RtScripts *S, const RtScript *rs, KlyEntity e, uint64_t salt) {
    KlyRuntime *rt = S->rt;
    uint64_t seed = kly_hash_combine(kly_rng_world_seed(), kly_entity_guid(rt->ecs, e));
    seed = kly_hash_combine(seed, kly_hash_cstr(rs->def->name));
    seed = kly_hash_combine(kly_hash_combine(seed, rt->tick), salt);
    return (KlyScript){ .entity = e, .dt = rt->dt, .time = kly_runtime_time(rt), .tick = rt->tick, .ctx = rs->ctx,
                        .game = &rt->game_api, .ecs = rt->ecs, .def = rs->def, .rng = seed };
}

static uint8_t *value_of(RtScripts *S, const RtScript *rs, KlyEntity e) {
    return e ? kly_get_mut_id(S->rt->ecs, e, rs->id) : NULL;
}

/* The script's instances this tick, by GUID. */
static void gather(RtScripts *S, RtScript *rs) {
    uint64_t stamp = S->rt->tick + 1;
    if (rs->inst_tick == stamp) return;
    rs->inst_tick = stamp;
    KlyEcs *ecs = S->rt->ecs;
    kly_vec_clear(&S->scratch);
    for (KlyIter it = kly_query_iter(ecs, rs->query); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; i++) kly_vec_push(&S->scratch, (RtSortEnt){ sort_key(ecs, it.entities[i]), it.entities[i] });
    if (S->scratch.len > 1) qsort(S->scratch.data, S->scratch.len, sizeof(RtSortEnt), sort_ent_cmp);
    kly_vec_clear(&rs->inst);
    kly_vec_foreach(RtSortEnt, x, &S->scratch) kly_vec_push(&rs->inst, x->e);
}

static bool in_group(const RtScript *rs, const RtScriptGroup *g) { return rs->module == g->module && rs->def; }

/* Started, active and enabled: gets updates and contacts. */
static bool running(const RtScript *rs, const uint8_t *v) {
    uint8_t f = v[rs->def->flags_offset];
    return (f & KLY_SCRIPT_ACTIVE) && (f & KLY_SCRIPT_STARTED) && v[rs->def->enabled_offset];
}

/* ---- on_destroy ---- */

static void script_removed(KlyEcs *ecs, KlyEntity e, KlyId id, void *data, void *user) {
    (void)ecs, (void)id;
    RtScript *rs = user;
    RtScripts *S = rs->owner;
    if (!rs->def || S->shutting_down || !data) return;
    uint8_t *v = data;
    uint8_t f = v[rs->def->flags_offset];
    if (!(f & KLY_SCRIPT_AWAKE)) return;
    v[rs->def->flags_offset] = 0;
    KlyScript s = call_ctx(S, rs, e, SALT_REMOVED);
    if ((f & KLY_SCRIPT_ACTIVE) && rs->def->on_disable) rs->def->on_disable(&s, v);
    if (rs->def->on_destroy) rs->def->on_destroy(&s, v);
}

/* ---- systems ---- */

static void attach_system(KlyIter *it) {
    RtScriptGroup *g = it->ctx;
    RtScripts *S = g->owner;
    KlyEcs *ecs = S->rt->ecs;
    bool any = false;
    kly_vec_foreach(RtScript *, p, &S->order) any |= in_group(*p, g) && (*p)->player;
    if (!any || !S->players) return;
    kly_vec_clear(&S->scratch);
    for (KlyIter q = kly_query_iter(ecs, S->players); kly_query_next(&q);)
        for (uint32_t i = 0; i < q.count; i++) kly_vec_push(&S->scratch, (RtSortEnt){ sort_key(ecs, q.entities[i]), q.entities[i] });
    if (S->scratch.len > 1) qsort(S->scratch.data, S->scratch.len, sizeof(RtSortEnt), sort_ent_cmp);
    kly_vec_foreach(RtScript *, p, &S->order) {
        RtScript *rs = *p;
        if (!in_group(rs, g) || !rs->player) continue;
        kly_vec_foreach(RtSortEnt, x, &S->scratch) if (!kly_has_id(ecs, x->e, rs->id)) kly_add_id(ecs, x->e, rs->id);
    }
}

static void deliver_shift(RtScripts *S, RtScriptGroup *g) {
    if (!S->want_shift) return;
    KlyRuntime *rt = S->rt;
    if (S->shift_tick != rt->tick + 1) {
        S->shift_tick = rt->tick + 1;
        kly_vec_clear(&S->shift_events);
        KlyShiftEvent ev[32];
        uint32_t n;
        while (rt->shifts && (n = kly_shift_drain_events(rt->shifts, ev, 32)) > 0)
            for (uint32_t i = 0; i < n; i++) kly_vec_push(&S->shift_events, ev[i]);
    }
    kly_vec_foreach(KlyShiftEvent, ev, &S->shift_events) {
        kly_vec_foreach(RtScript *, p, &S->order) {
            RtScript *rs = *p;
            if (!in_group(rs, g) || !rs->def->on_shift) continue;
            uint8_t *v = value_of(S, rs, ev->entity);
            if (!v || !(v[rs->def->flags_offset] & KLY_SCRIPT_AWAKE)) continue;
            KlyScript s = call_ctx(S, rs, ev->entity, kly_hash_combine(SALT_SHIFT, (uint64_t)(ev - S->shift_events.data)));
            rs->def->on_shift(&s, v, ev);
        }
    }
}

typedef enum Pass { PASS_FIXED, PASS_UPDATE, PASS_LATE } Pass;

static void step_pass(RtScripts *S, RtScriptGroup *g, Pass pass) {
    float dt = S->rt->dt;
    kly_vec_foreach(RtScript *, p, &S->order) {
        RtScript *rs = *p;
        if (!in_group(rs, g)) continue;
        KlyScriptStepFn fn = pass == PASS_FIXED ? rs->def->on_fixed_update
                           : pass == PASS_UPDATE ? rs->def->on_update : rs->def->on_late_update;
        if (!fn) continue;
        gather(S, rs);
        for (uint32_t i = 0; i < rs->inst.len; i++) {
            KlyEntity e = rs->inst.data[i];
            uint8_t *v = value_of(S, rs, e);
            if (!v || !running(rs, v)) continue;
            KlyScript s = call_ctx(S, rs, e, SALT_STEP + (uint64_t)pass);
            fn(&s, v, dt);
        }
    }
}

/* ---- timers (kly_timer_*) ---- */

typedef KlyVec(KlyScriptTimer) TimerVec;

static TimerVec *timers_of(const RtScript *rs, uint8_t *v) { return (TimerVec *)(void *)(v + rs->def->timers_offset); }

/* Done and cancelled timers go once nothing in this tick can ask about
 * them (kly_timer_fired) and no new handle can repeat theirs. */
static void timers_prune(TimerVec *tv, uint64_t tick) {
    uint32_t w = 0;
    for (uint32_t i = 0; i < tv->len; i++) {
        KlyScriptTimer *t = &tv->data[i];
        bool gone = t->state != KLY_SCRIPT_TIMER_RUNNING && (t->id >> 12) != tick + 1 && t->fired_tick != tick + 1;
        if (gone) {
            kly_free(t->name);
            continue;
        }
        tv->data[w++] = *t;
    }
    tv->len = w;
}

static KlyScriptTimer *timer_by_id(TimerVec *tv, uint64_t id) {
    for (uint32_t i = 0; i < tv->len; i++)
        if (tv->data[i].id == id) return &tv->data[i];
    return NULL;
}

static int due_cmp(const void *a, const void *b) {
    const RtDue *x = a, *y = b;
    if (x->due != y->due) return x->due < y->due ? -1 : 1;
    return x->id < y->id ? -1 : x->id > y->id;
}

/* Fires the timers due in this tick: script by script, entity by entity
 * (GUID), and on one entity by (due tick, handle), which is start order. */
static void timer_pass(RtScripts *S, RtScriptGroup *g) {
    uint64_t tick = S->rt->tick;
    kly_vec_foreach(RtScript *, p, &S->order) {
        RtScript *rs = *p;
        if (!in_group(rs, g)) continue;
        gather(S, rs);
        for (uint32_t i = 0; i < rs->inst.len; i++) {
            KlyEntity e = rs->inst.data[i];
            uint8_t *v = value_of(S, rs, e);
            if (!v) continue;
            TimerVec *tv = timers_of(rs, v);
            if (!tv->len) continue;
            timers_prune(tv, tick);
            if (!running(rs, v)) continue; /* held: fires once the script runs again */
            kly_vec_clear(&S->due);
            kly_vec_foreach(KlyScriptTimer, t, tv) if (t->state == KLY_SCRIPT_TIMER_RUNNING && t->due <= tick)
                kly_vec_push(&S->due, (RtDue){ t->due, t->id });
            if (S->due.len > 1) qsort(S->due.data, S->due.len, sizeof(RtDue), due_cmp);
            for (uint32_t k = 0; k < S->due.len; k++) {
                if (!running(rs, v)) break; /* a callback disabled it */
                KlyScriptTimer *t = timer_by_id(tv, S->due.data[k].id);
                if (!t || t->state != KLY_SCRIPT_TIMER_RUNNING || t->due > tick) continue; /* cancelled meanwhile */
                t->count++;
                t->fired_tick = tick + 1;
                if (t->period) {
                    t->due += t->period;
                    if (t->due <= tick) /* it was held: missed beats fire as this one, the beat stays */
                        t->due += ((tick - t->due) / t->period + 1) * t->period;
                } else {
                    t->state = KLY_SCRIPT_TIMER_DONE;
                }
                KlyTimerEvent ev = { .timer = t->id, .name = t->name ? t->name : "", .count = t->count,
                                     .repeating = t->period != 0 };
                if (!rs->def->on_timer) continue;
                /* the name stays valid: nothing frees a timer during the pass */
                KlyScript s = call_ctx(S, rs, e, kly_hash_combine(SALT_TIMER, t->id));
                rs->def->on_timer(&s, v, &ev);
            }
        }
    }
}

static const RtScript *script_of_def(const RtScripts *S, const KlyScriptDef *def) {
    if (!S || !def) return NULL;
    kly_vec_foreach(RtScript *, p, &S->all) if ((*p)->def == def) return *p;
    kly_vec_foreach(RtScript *, p, &S->all) if ((*p)->def && strcmp((*p)->name, def->name) == 0) return *p;
    return NULL;
}

/* The calling script's timers on its entity (NULL: no such instance). */
static TimerVec *call_timers(const KlyRuntime *rt, const KlyScript *s) {
    if (!s || !s->entity || (s->entity & KLY_ENTITY_PROVISIONAL)) return NULL;
    const RtScript *rs = script_of_def(rt->scripts, s->def);
    if (!rs || !rs->def || !kly_entity_alive(rt->ecs, s->entity)) return NULL;
    uint8_t *v = kly_get_mut_id(rt->ecs, s->entity, rs->id);
    return v ? timers_of(rs, v) : NULL;
}

static bool timer_match(const KlyScriptTimer *t, uint64_t id, const char *name) {
    if (id) return t->id == id;
    return !name || strcmp(t->name ? t->name : "", name) == 0;
}

static uint64_t api_timer_start(KlyRuntime *rt, const KlyScript *s, uint64_t ticks, uint64_t period, const char *name) {
    TimerVec *tv = call_timers(rt, s);
    if (!tv) return 0;
    uint64_t tick = rt->tick, n = 1;
    timers_prune(tv, tick);
    kly_vec_foreach(KlyScriptTimer, t, tv) if ((t->id >> 12) == tick + 1 && (t->id & 0xFFFu) >= n) n = (t->id & 0xFFFu) + 1;
    if (n > 0xFFFu) {
        kly_log_error("script %s: more than 4095 timers started on one entity in one tick", s->def->name);
        return 0;
    }
    KlyScriptTimer t = { .id = ((tick + 1) << 12) | n, .due = tick + (ticks ? ticks : 1), .period = period,
                         .name = kly_strdup(name ? name : "") };
    kly_vec_push(tv, t);
    return t.id;
}

static uint32_t api_timer_cancel(KlyRuntime *rt, const KlyScript *s, uint64_t timer, const char *name) {
    TimerVec *tv = call_timers(rt, s);
    uint32_t n = 0;
    if (tv)
        kly_vec_foreach(KlyScriptTimer, t, tv) if (t->state == KLY_SCRIPT_TIMER_RUNNING && timer_match(t, timer, name)) {
            t->state = KLY_SCRIPT_TIMER_CANCELLED;
            n++;
        }
    return n;
}

static int64_t api_timer_left(const KlyRuntime *rt, const KlyScript *s, uint64_t timer, const char *name) {
    TimerVec *tv = call_timers(rt, s);
    int64_t best = -1;
    if (tv)
        kly_vec_foreach(KlyScriptTimer, t, tv) if (t->state == KLY_SCRIPT_TIMER_RUNNING && timer_match(t, timer, name)) {
            int64_t left = t->due > rt->tick ? (int64_t)(t->due - rt->tick) : 0;
            if (best < 0 || left < best) best = left;
        }
    return best;
}

static bool api_timer_fired(const KlyRuntime *rt, const KlyScript *s, uint64_t timer, const char *name) {
    TimerVec *tv = call_timers(rt, s);
    if (tv)
        kly_vec_foreach(KlyScriptTimer, t, tv) if (t->fired_tick == rt->tick + 1 && timer_match(t, timer, name)) return true;
    return false;
}

/* ---- events (kly_send, kly_broadcast) ---- */

static void copy_text(char *dst, const char *src) {
    size_t n = src ? strlen(src) : 0;
    if (n >= KLY_EVENT_TEXT_MAX) n = KLY_EVENT_TEXT_MAX - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = 0;
}

static bool api_event_send(KlyRuntime *rt, const KlyScript *s, KlyEntity target, bool broadcast, const char *name,
                           const KlyScriptEvent *payload) {
    if (!name || !name[0] || (!broadcast && !target)) return false;
    RtScripts *S = scripts_of(rt);
    if (S->events_tick != rt->tick + 1) {
        S->events_tick = rt->tick + 1;
        S->events_sent = 0;
        S->events_full_warned = false;
    }
    if (S->events_sent >= KLY_EVENT_MAX_PER_TICK) {
        if (!S->events_full_warned)
            kly_log_warn("scripts: more than %u events sent in tick %llu; the rest are dropped", KLY_EVENT_MAX_PER_TICK,
                         (unsigned long long)rt->tick);
        S->events_full_warned = true;
        return false;
    }
    S->events_sent++;
    RtEvent ev = { .sent_tick = rt->tick, .sender = s ? s->entity : 0, .target = broadcast ? 0 : target,
                   .broadcast = broadcast };
    if (payload) {
        ev.entity = payload->entity;
        ev.value = payload->value;
        ev.vec = payload->vec;
        copy_text(ev.text, payload->text);
    }
    copy_text(ev.name, name);
    kly_vec_push(&S->events, ev);
    return true;
}

static void deliver_event(RtScripts *S, const RtEvent *re, uint64_t index) {
    KlyEcs *ecs = S->rt->ecs;
    KlyScriptEvent ev = { .name = re->name, .sender = re->sender, .target = re->target, .entity = re->entity,
                    .value = re->value, .vec = re->vec, .text = re->text };
    uint64_t salt = kly_hash_combine(SALT_EVENT, index);
    if (!re->broadcast) {
        if ((re->target & KLY_ENTITY_PROVISIONAL) || !kly_entity_alive(ecs, re->target)) return;
        kly_vec_foreach(RtScript *, p, &S->order) {
            RtScript *rs = *p;
            if (!rs->def || !rs->def->on_event) continue;
            uint8_t *v = value_of(S, rs, re->target);
            if (!v || !running(rs, v)) continue;
            KlyScript s = call_ctx(S, rs, re->target, salt);
            rs->def->on_event(&s, v, &ev);
        }
        return;
    }
    kly_vec_foreach(RtScript *, p, &S->order) {
        RtScript *rs = *p;
        if (!rs->def || !rs->def->on_event) continue;
        gather(S, rs);
        for (uint32_t i = 0; i < rs->inst.len; i++) {
            KlyEntity e = rs->inst.data[i];
            if (!kly_entity_alive(ecs, e)) continue;
            uint8_t *v = value_of(S, rs, e);
            if (!v || !running(rs, v)) continue;
            KlyScript s = call_ctx(S, rs, e, salt);
            rs->def->on_event(&s, v, &ev);
        }
    }
}

/* Delivers the queue in send order, events sent meanwhile included; ones
 * left from an earlier tick (sent from an on_destroy after the tick's last
 * delivery) are dropped, so no event outlives its tick. */
static void dispatch_events(RtScripts *S) {
    uint64_t tick = S->rt->tick;
    for (uint32_t i = 0; i < S->events.len; i++) {
        RtEvent ev = S->events.data[i]; /* a copy: sends during delivery grow the queue */
        if (ev.sent_tick != tick) continue;
        deliver_event(S, &ev, i);
    }
    kly_vec_clear(&S->events);
}

static void update_system(KlyIter *it) {
    RtScriptGroup *g = it->ctx;
    RtScripts *S = g->owner;
    deliver_shift(S, g);
    /* awake, enable / disable */
    kly_vec_foreach(RtScript *, p, &S->order) {
        RtScript *rs = *p;
        if (!in_group(rs, g)) continue;
        gather(S, rs);
        const KlyScriptDef *d = rs->def;
        for (uint32_t i = 0; i < rs->inst.len; i++) {
            KlyEntity e = rs->inst.data[i];
            uint8_t *v = value_of(S, rs, e);
            if (!v) continue;
            KlyScript s = call_ctx(S, rs, e, SALT_AWAKE);
            if (!(v[d->flags_offset] & KLY_SCRIPT_AWAKE)) {
                v[d->flags_offset] |= KLY_SCRIPT_AWAKE;
                if (d->on_awake) d->on_awake(&s, v);
            }
            bool en = v[d->enabled_offset] != 0, active = (v[d->flags_offset] & KLY_SCRIPT_ACTIVE) != 0;
            if (en && !active) {
                v[d->flags_offset] |= KLY_SCRIPT_ACTIVE;
                if (d->on_enable) d->on_enable(&s, v);
            } else if (!en && active) {
                v[d->flags_offset] &= (uint8_t)~KLY_SCRIPT_ACTIVE;
                if (d->on_disable) d->on_disable(&s, v);
            }
        }
    }
    /* start */
    kly_vec_foreach(RtScript *, p, &S->order) {
        RtScript *rs = *p;
        if (!in_group(rs, g)) continue;
        const KlyScriptDef *d = rs->def;
        for (uint32_t i = 0; i < rs->inst.len; i++) {
            KlyEntity e = rs->inst.data[i];
            uint8_t *v = value_of(S, rs, e);
            if (!v || !(v[d->flags_offset] & KLY_SCRIPT_ACTIVE) || (v[d->flags_offset] & KLY_SCRIPT_STARTED) ||
                !v[d->enabled_offset])
                continue;
            v[d->flags_offset] |= KLY_SCRIPT_STARTED;
            KlyScript s = call_ctx(S, rs, e, SALT_START);
            if (d->on_start) d->on_start(&s, v);
        }
    }
    timer_pass(S, g);
    step_pass(S, g, PASS_FIXED);
    step_pass(S, g, PASS_UPDATE);
    dispatch_events(S);
}

static void late_system(KlyIter *it) {
    RtScriptGroup *g = it->ctx;
    step_pass(g->owner, g, PASS_LATE);
}

/* ---- contacts ---- */

static int touch_cmp(const void *a, const void *b) {
    const RtCharTouch *x = a, *y = b;
    if (x->key != y->key) return x->key < y->key ? -1 : 1;
    return x->other < y->other ? -1 : x->other > y->other;
}

static int world_cmp(const void *a, const void *b) {
    const RtWorld *x = *(RtWorld *const *)a, *y = *(RtWorld *const *)b;
    uint64_t gx = kly_world_guid(kly_world_key(x->world)), gy = kly_world_guid(kly_world_key(y->world));
    return gx < gy ? -1 : gx > gy;
}

static void note(RtScripts *S, RtWorld *rw, KlyEntity a, KlyEntity b, uint8_t phase, bool trigger,
                 const KlyContactEvent *ev) {
    if (!a && !b) return;
    RtNote n = { .rw = rw, .a = a, .b = b, .phase = phase, .trigger = trigger };
    if (ev) n.point = ev->point, n.normal = ev->normal, n.penetration = ev->penetration;
    kly_vec_push(&S->notes, n);
}

/* World contact events: one note per body pair and step (sub-shapes
 * merged: a pair touching anywhere stays). */
static void world_notes(RtScripts *S, RtWorld *rw) {
    uint32_t n = 0;
    const KlyContactEvent *ev = kly_physics_world_contacts(rw->physics, &n);
    for (uint32_t i = 0; i < n;) {
        uint32_t j = i;
        bool begin = false, persist = false, end = false, sensor = false;
        const KlyContactEvent *first = NULL;
        while (j < n && ev[j].body_a == ev[i].body_a && ev[j].body_b == ev[i].body_b) {
            begin |= ev[j].type == KLY_CONTACT_BEGIN;
            persist |= ev[j].type == KLY_CONTACT_PERSIST;
            end |= ev[j].type == KLY_CONTACT_END;
            sensor |= ev[j].sensor;
            if (!first && ev[j].type != KLY_CONTACT_END) first = &ev[j];
            j++;
        }
        uint8_t phase = persist || (begin && end) ? NOTE_STAY : begin ? NOTE_ENTER : NOTE_EXIT;
        note(S, rw, (KlyEntity)ev[i].user_a, (KlyEntity)ev[i].user_b, phase, sensor, first);
        i = j;
    }
}

static RtCharPrev *char_prev(RtScripts *S, KlyEntity e) {
    kly_vec_foreach(RtCharPrev, c, &S->chars) if (c->e == e) return c;
    return NULL;
}

/* Character controllers: what each touched in its last move, against the
 * step before (enter / stay / exit). */
static void character_notes(RtScripts *S) {
    KlyRuntime *rt = S->rt;
    KlyEcs *ecs = rt->ecs;
    KlyVec(RtCharPrev) next = { 0 };
    kly_vec_foreach(RtCharacter, c, &rt->chars) {
        if (!c->ch || !c->rw || !c->rw->physics || !kly_entity_alive(ecs, c->e)) continue;
        KlyCharacterContact buf[64];
        uint32_t n = kly_physics_character_contacts(c->ch, buf, 64);
        if (n > 64) n = 64;
        RtCharPrev cur = { .e = c->e };
        for (uint32_t i = 0; i < n; i++) {
            KlyEntity o = (KlyEntity)buf[i].user_data;
            if (!o || o == c->e) continue;
            bool sensor = buf[i].body != KLY_BODY_NONE && kly_physics_body_valid(c->rw->physics, buf[i].body) &&
                          kly_physics_body_layer(c->rw->physics, buf[i].body) == KLY_LAYER_SENSOR;
            kly_vec_push(&cur.touches, (RtCharTouch){ sort_key(ecs, o), o, sensor });
        }
        if (cur.touches.len > 1) qsort(cur.touches.data, cur.touches.len, sizeof(RtCharTouch), touch_cmp);
        /* unique */
        uint32_t w = 0;
        for (uint32_t i = 0; i < cur.touches.len; i++)
            if (!w || cur.touches.data[w - 1].other != cur.touches.data[i].other) cur.touches.data[w++] = cur.touches.data[i];
        cur.touches.len = w;
        RtCharPrev *prev = char_prev(S, c->e);
        RtTouchVec none = { 0 };
        const RtTouchVec *pt = prev ? &prev->touches : &none;
        uint32_t a = 0, b = 0;
        while (a < pt->len || b < cur.touches.len) {
            int cmp = a == pt->len ? 1 : b == cur.touches.len ? -1 : touch_cmp(&pt->data[a], &cur.touches.data[b]);
            if (cmp < 0) note(S, c->rw, c->e, pt->data[a].other, NOTE_EXIT, pt->data[a].sensor, NULL), a++;
            else if (cmp > 0) note(S, c->rw, c->e, cur.touches.data[b].other, NOTE_ENTER, cur.touches.data[b].sensor, NULL), b++;
            else note(S, c->rw, c->e, cur.touches.data[b].other, NOTE_STAY, cur.touches.data[b].sensor, NULL), a++, b++;
        }
        kly_vec_push(&next, cur);
    }
    kly_vec_foreach(RtCharPrev, c, &S->chars) kly_vec_free(&c->touches);
    kly_vec_free(&S->chars);
    S->chars.data = next.data, S->chars.len = next.len, S->chars.cap = next.cap;
}

static void compute_notes(RtScripts *S) {
    KlyRuntime *rt = S->rt;
    if (S->notes_tick == rt->tick + 1) return;
    S->notes_tick = rt->tick + 1;
    kly_vec_clear(&S->notes);
    KlyVec(RtWorld *) worlds = { 0 };
    kly_vec_foreach(RtWorld *, rw, &rt->worlds) if ((*rw)->physics) kly_vec_push(&worlds, *rw);
    if (worlds.len > 1) qsort(worlds.data, worlds.len, sizeof(RtWorld *), world_cmp);
    kly_vec_foreach(RtWorld *, rw, &worlds) world_notes(S, *rw);
    kly_vec_free(&worlds);
    character_notes(S);
}

static KlyVec3 to_local(RtScripts *S, RtWorld *rw, KlyEntity e, KlyVec3 p) {
    if (!rw || !rw->binding) return p;
    KlyDVec3 off = kly_physics_ecs_zone_offset(rw->binding, kly_target(S->rt->ecs, e, KLY_ID(InZone), 0));
    return kly_v3((float)((double)p.x - off.x), (float)((double)p.y - off.y), (float)((double)p.z - off.z));
}

static uint64_t contact_salt(RtScripts *S, const RtNote *n, bool trigger, KlyEntity other) {
    uint64_t kind = SALT_CONTACT + (uint64_t)n->phase * 2u + (trigger ? 1u : 0u);
    return kly_hash_combine(kind, other ? kly_entity_guid(S->rt->ecs, other) : 0);
}

static void deliver_note(RtScripts *S, RtScriptGroup *g, const RtNote *n, bool flip) {
    KlyEntity self = flip ? n->b : n->a, other = flip ? n->a : n->b;
    if (!self) return;
    kly_vec_foreach(RtScript *, p, &S->order) {
        RtScript *rs = *p;
        if (!in_group(rs, g)) continue;
        const KlyScriptDef *d = rs->def;
        if (n->trigger) {
            KlyScriptTriggerFn fn = n->phase == NOTE_ENTER ? d->on_trigger_enter
                                  : n->phase == NOTE_STAY ? d->on_trigger_stay : d->on_trigger_exit;
            if (!fn) continue;
            uint8_t *v = value_of(S, rs, self);
            if (!v || !running(rs, v)) continue;
            KlyScript s = call_ctx(S, rs, self, contact_salt(S, n, true, other));
            fn(&s, v, other);
        } else {
            KlyScriptCollisionFn fn = n->phase == NOTE_ENTER ? d->on_collision_enter
                                    : n->phase == NOTE_STAY ? d->on_collision_stay : d->on_collision_exit;
            if (!fn) continue;
            uint8_t *v = value_of(S, rs, self);
            if (!v || !running(rs, v)) continue;
            KlyCollision c = { .other = other, .penetration = n->penetration };
            if (n->phase != NOTE_EXIT) {
                c.point = to_local(S, n->rw, self, n->point);
                c.normal = flip ? kly_v3(-n->normal.x, -n->normal.y, -n->normal.z) : n->normal;
            }
            KlyScript s = call_ctx(S, rs, self, contact_salt(S, n, false, other));
            fn(&s, v, &c);
        }
    }
}

static void contacts_system(KlyIter *it) {
    RtScriptGroup *g = it->ctx;
    RtScripts *S = g->owner;
    if (S->want_contacts) {
        compute_notes(S);
        for (uint32_t i = 0; i < S->notes.len; i++) {
            RtNote n = S->notes.data[i];
            deliver_note(S, g, &n, false);
            deliver_note(S, g, &n, true);
        }
    }
    dispatch_events(S);
}

/* ---- registration ---- */

static RtScripts *scripts_of(KlyRuntime *rt) {
    if (!rt->scripts) {
        RtScripts *S = KLY_NEW(RtScripts);
        S->rt = rt;
        if (KLY_ID(KlyPlayer))
            S->players = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyPlayer), KLY_ACCESS_NONE, KLY_OPER_AND } } });
        rt->scripts = S;
    }
    return rt->scripts;
}

static RtScriptGroup *group_of(RtScripts *S, uint32_t module) {
    kly_vec_foreach(RtScriptGroup *, g, &S->groups) if ((*g)->module == module) return *g;
    RtScriptGroup *g = KLY_NEW(RtScriptGroup);
    g->owner = S;
    g->module = module;
    kly_vec_push(&S->groups, g);
    return g;
}

static bool api_script_register(KlyRuntime *rt, KlyModuleCtx *ctx, const KlyScriptDef *def) {
    if (!ctx) return false;
    if (!def || def->size < sizeof(KlyScriptDef) || !def->name || !def->desc || !def->type) {
        kly_mod_logf(ctx, KLY_LOG_ERROR, "%s: a script definition from another engine version", ctx->name);
        return false;
    }
    RtScripts *S = scripts_of(rt);
    RtScript *rs = NULL;
    kly_vec_foreach(RtScript *, p, &S->all) if (strcmp((*p)->name, def->name) == 0) rs = *p;
    if (!rs) {
        rs = KLY_NEW(RtScript);
        rs->name = kly_strdup(def->name);
        rs->owner = S;
        kly_vec_push(&S->all, rs);
    } else if (rs->def && rs->module != ctx->module_id) {
        kly_mod_logf(ctx, KLY_LOG_WARN, "script %s is also in another module: this one replaces it", def->name);
    }
    KlyId id = ctx->api->component_register(ctx, &(KlyComponentDesc){ .type = def->desc(), .on_remove = script_removed,
                                                                       .user = rs });
    *def->type = (KlyTypeId)id;
    if (!id) {
        kly_mod_logf(ctx, KLY_LOG_ERROR, "script %s: its component did not register", def->name);
        rs->def = NULL;
        resort(S);
        return false;
    }
    if (id != rs->id || !rs->query) {
        if (rs->query) kly_query_free(rt->ecs, rs->query);
        rs->query = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = { { id, KLY_ACCESS_NONE, KLY_OPER_AND } } });
        rs->id = id;
    }
    rs->def = def;
    rs->ctx = ctx;
    rs->module = ctx->module_id;
    rs->order = def->options ? def->options->order : 0;
    rs->player = def->options && def->options->player;
    rs->inst_tick = 0;
    resort(S);
    RtScriptGroup *g = group_of(S, ctx->module_id);
    if (g->generation != ctx->generation) {
        g->generation = ctx->generation;
        const KlyModuleApi *api = ctx->api;
        api->system_register(ctx, &(KlySystemDesc){ .name = "scripts.attach", .phase = KLY_PHASE_PRE_UPDATE,
                                                    .fn = attach_system, .ctx = g, .main_thread = true });
        api->system_register(ctx, &(KlySystemDesc){ .name = "scripts.update", .phase = KLY_PHASE_UPDATE,
                                                    .fn = update_system, .ctx = g, .main_thread = true });
        api->system_register(ctx, &(KlySystemDesc){ .name = "scripts.late_update", .phase = KLY_PHASE_POST_UPDATE,
                                                    .fn = late_system, .ctx = g, .main_thread = true });
        api->system_register(ctx, &(KlySystemDesc){ .name = "scripts.contacts", .phase = KLY_PHASE_PHYSICS_SYNC,
                                                    .fn = contacts_system, .ctx = g, .main_thread = true,
                                                    .order = UINT64_MAX });
    }
    return true;
}

static void api_scripts_unload(KlyRuntime *rt, KlyModuleCtx *ctx) {
    RtScripts *S = rt->scripts;
    if (!S || !ctx) return;
    kly_vec_foreach(RtScript *, p, &S->all) {
        if ((*p)->module != ctx->module_id) continue;
        (*p)->def = NULL;
        (*p)->ctx = NULL;
    }
    resort(S);
}

static uint32_t api_find_all(const KlyRuntime *crt, KlyId id, KlyEntity *out, uint32_t cap) {
    KlyRuntime *rt = (KlyRuntime *)crt;
    if (!id) return 0;
    RtScripts *S = scripts_of(rt);
    KlyQuery *q = NULL;
    kly_vec_foreach(RtFindQuery, f, &S->finds) if (f->id == id) q = f->q;
    if (!q) {
        q = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = { { id, KLY_ACCESS_NONE, KLY_OPER_AND } } });
        if (!q) return 0;
        kly_vec_push(&S->finds, (RtFindQuery){ id, q });
    }
    kly_vec_clear(&S->find_scratch);
    for (KlyIter it = kly_query_iter(rt->ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; i++)
            kly_vec_push(&S->find_scratch, (RtSortEnt){ sort_key(rt->ecs, it.entities[i]), it.entities[i] });
    if (S->find_scratch.len > 1) qsort(S->find_scratch.data, S->find_scratch.len, sizeof(RtSortEnt), sort_ent_cmp);
    for (uint32_t i = 0; i < S->find_scratch.len && i < cap; i++) out[i] = S->find_scratch.data[i].e;
    return S->find_scratch.len;
}

/* ---- spawning ---- */

typedef KlyVec(KlyId) IdVec;
static void collect_id(KlyId id, void *user) { kly_vec_push((IdVec *)user, id); }

/* Run-time links (every field transient: physics handles and the like)
 * belong to the original. */
static bool runtime_link(const KlyTypeDesc *t) {
    if (!t || !t->field_count) return false;
    for (uint32_t i = 0; i < t->field_count; i++)
        if (!t->fields[i].transient) return false;
    return true;
}

static const RtScript *script_of(const KlyRuntime *rt, KlyId id) {
    if (!rt->scripts) return NULL;
    kly_vec_foreach(RtScript *, p, &rt->scripts->all) if ((*p)->id == id) return *p;
    return NULL;
}

static KlyEntity api_spawn(KlyRuntime *rt, KlyEntity original, KlyEntity near, KlyVec3 pos) {
    KlyEcs *ecs = rt->ecs;
    bool copy = original && kly_entity_alive(ecs, original);
    KlyEntity zone_src = near && kly_entity_alive(ecs, near) ? near : copy ? original : 0;
    KlyEntity e = kly_entity_new(ecs);
    uint64_t guid = kly_guid_next(ecs);
    kly_set_id(ecs, e, KLY_ID(KlyGuid), &(KlyGuid){ guid });
    KlyTransform t = kly_transform_identity();
    if (copy) {
        const KlyTransform *ot = kly_get(ecs, original, KlyTransform);
        if (ot) t = *ot;
        IdVec ids = { 0 };
        kly_entity_each_id(ecs, original, collect_id, &ids);
        kly_vec_foreach(KlyId, idp, &ids) {
            KlyId id = *idp;
            if (id == KLY_ID(KlyGuid) || id == KLY_ID(KlyTransform)) continue;
            if (kly_id_is_pair(id)) {
                KlyId rel = kly_pair_rel(id);
                if (zone_src != original && (rel == KLY_ID(InZone) || rel == KLY_ID(InWorld))) continue;
                kly_add_id(ecs, e, id);
                continue;
            }
            const KlyTypeDesc *type = kly_component_type(ecs, id);
            if (runtime_link(type)) continue;
            const void *v = type && type->size ? kly_get_id(ecs, original, id) : NULL;
            const RtScript *rs = script_of(rt, id);
            if (v && rs && rs->def) { /* a new instance: awakes and starts on its own */
                uint8_t *copy_v = kly_alloc(type->size);
                memcpy(copy_v, v, type->size);
                copy_v[rs->def->flags_offset] = 0;
                memset(copy_v + rs->def->timers_offset, 0, sizeof(KlyVecRaw)); /* timers stay with the original */
                kly_set_id(ecs, e, id, copy_v);
                kly_free(copy_v);
            } else if (v) {
                kly_set_id(ecs, e, id, v);
            } else {
                kly_add_id(ecs, e, id);
            }
        }
        kly_vec_free(&ids);
    }
    if (zone_src && zone_src != (copy ? original : 0)) {
        KlyEntity z = kly_target(ecs, zone_src, KLY_ID(InZone), 0), w = kly_target(ecs, zone_src, KLY_ID(InWorld), 0);
        if (z) kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), z));
        if (w) kly_add_id(ecs, e, kly_pair(KLY_ID(InWorld), w));
    }
    t.pos = pos;
    kly_set_id(ecs, e, KLY_ID(KlyTransform), &t);
    return e;
}

/* ---- prefabs (kly_spawn_prefab) ---- */

static const KlyPrefab *prefab_of(KlyRuntime *rt, uint64_t guid) {
    RtScripts *S = scripts_of(rt);
    uint64_t v;
    if (kly_map_get(&S->prefabs, guid, &v)) return (const KlyPrefab *)(uintptr_t)v;
    KlyMappedFile f;
    if (!rt->assets || !kly_assets_map(rt->assets, guid, &f)) return NULL;
    KlyStrBuf err = { 0 };
    KlyPrefab *p = kly_prefab_parse_cooked(f.data, f.size, &err);
    kly_cooked_unmap(&f);
    if (!p) kly_log_error("prefab %016llx: %s", (unsigned long long)guid, kly_sb_cstr(&err));
    kly_sb_free(&err);
    if (p) kly_map_set(&S->prefabs, guid, (uint64_t)(uintptr_t)p);
    return p;
}

/* kly_prefab_spawn's nested prefabs */
static const KlyPrefab *spawn_source(void *user, uint64_t guid) { return prefab_of(user, guid); }

void rt_scripts_prefab_cooked(KlyRuntime *rt, uint64_t guid) {
    RtScripts *S = rt->scripts;
    KLY_UNUSED(guid);
    if (!S) return;
    /* all are read again when used */
    for (uint32_t i = 0; i < S->prefabs.count; i++)
        if (S->prefabs.values[i]) kly_prefab_free((KlyPrefab *)(uintptr_t)S->prefabs.values[i]);
    kly_map_clear(&S->prefabs);
}

KlyEntity kly_runtime_spawn_prefab(KlyRuntime *rt, uint64_t prefab, KlyEntity near, KlyVec3 pos) {
    if (!rt || !prefab) return 0;
    const KlyPrefab *p = prefab_of(rt, prefab);
    if (!p) return 0;
    KlyEcs *ecs = rt->ecs;
    KlyEntity zone = 0, world = 0;
    if (near && kly_entity_alive(ecs, near)) {
        zone = kly_target(ecs, near, KLY_ID(InZone), 0);
        world = kly_target(ecs, near, KLY_ID(InWorld), 0);
    }
    /* linked (kly_prefab_root finds an instance's root), its nested prefabs too */
    return kly_prefab_spawn(ecs, p, &(KlyPrefabSpawnDesc){ .zone = zone, .world = world, .pos = pos, .link = prefab,
                                                         .source = spawn_source, .source_user = rt });
}

/* ---- the hierarchy (kly_children, kly_prefab_root) ---- */

typedef struct GuidChild {
    uint64_t guid;
    KlyEntity e;
} GuidChild;

static int guid_child_cmp(const void *a, const void *b) {
    const GuidChild *x = a, *y = b;
    if (x->guid != y->guid) return x->guid < y->guid ? -1 : 1;
    return x->e < y->e ? -1 : x->e > y->e;
}

/* e's children in their stored order (GUID order: the same in every run,
 * replay and load). */
static uint32_t api_children(const KlyRuntime *crt, KlyEntity e, KlyEntity *out, uint32_t cap) {
    KlyEcs *ecs = crt->ecs;
    if (!e || !kly_entity_alive(ecs, e)) return 0;
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { kly_pair(KLY_ID(ChildOf), e), KLY_ACCESS_NONE, KLY_OPER_AND } } });
    KlyVec(GuidChild) kids = { 0 };
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; i++) kly_vec_push(&kids, ((GuidChild){ kly_entity_guid(ecs, it.entities[i]), it.entities[i] }));
    kly_query_free(ecs, q);
    if (kids.len > 1) qsort(kids.data, kids.len, sizeof(GuidChild), guid_child_cmp);
    for (uint32_t i = 0; i < kids.len && i < cap; i++) out[i] = kids.data[i].e;
    uint32_t n = kids.len;
    kly_vec_free(&kids);
    return n;
}

/* The root of the prefab instance e is part of: e or the nearest entity
 * above it whose KlyPrefabLink is the prefab's root (0: none). */
static KlyEntity api_prefab_root(const KlyRuntime *crt, KlyEntity e) {
    KlyEcs *ecs = crt->ecs;
    KlyId lid = kly_component_lookup(ecs, "KlyPrefabLink");
    for (uint32_t d = 0; lid && e && d < 256 && kly_entity_alive(ecs, e); d++) {
        const KlyPrefabLink *l = kly_get_id(ecs, e, lid);
        if (l && l->node == 0) return e;
        e = kly_target(ecs, e, KLY_ID(ChildOf), 0);
    }
    return 0;
}

/* ---- physics queries ---- */

static RtWorld *query_world(const KlyRuntime *rt, KlyEntity from, KlyDVec3 *off) {
    if (!from || !kly_entity_alive(rt->ecs, from)) return NULL;
    KlyEntity zone = kly_target(rt->ecs, from, KLY_ID(InZone), 0);
    RtWorld *rw = NULL;
    if (!rt_zone_of_entity(rt, zone, &rw, NULL) || !rw->physics || !rw->binding) return NULL;
    *off = kly_physics_ecs_zone_offset(rw->binding, zone);
    return rw;
}

static KlyBodyId own_body(const KlyRuntime *rt, const RtWorld *rw, KlyEntity from) {
    const KlyPhysicsHandle *h = kly_get(rt->ecs, from, KlyPhysicsHandle);
    return h && h->world == (uint64_t)(uintptr_t)rw->physics ? h->body : KLY_BODY_NONE;
}

static bool api_raycast(const KlyRuntime *rt, KlyEntity from, KlyVec3 origin, KlyVec3 dir, float max_dist, KlyGameHit *hit) {
    KlyDVec3 off;
    RtWorld *rw = query_world(rt, from, &off);
    float len = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
    if (!rw || len <= 0 || !(max_dist > 0)) return false;
    float k = max_dist / len;
    KlyVec3 o = kly_v3((float)((double)origin.x + off.x), (float)((double)origin.y + off.y), (float)((double)origin.z + off.z));
    KlyRayHit h;
    KlyQueryFilter f = { .ignore_body = own_body(rt, rw, from) };
    if (!kly_physics_raycast(rw->physics, o, kly_v3(dir.x * k, dir.y * k, dir.z * k), &f, &h)) return false;
    if (hit)
        *hit = (KlyGameHit){ .entity = (KlyEntity)h.user_data,
                             .point = kly_v3((float)((double)h.point.x - off.x), (float)((double)h.point.y - off.y),
                                             (float)((double)h.point.z - off.z)),
                             .normal = h.normal, .distance = h.fraction * max_dist };
    return true;
}

static uint32_t api_overlap_sphere(const KlyRuntime *rt, KlyEntity from, KlyVec3 center, float radius, KlyEntity *out,
                                   uint32_t cap) {
    KlyDVec3 off;
    RtWorld *rw = query_world(rt, from, &off);
    if (!rw || !(radius > 0)) return 0;
    KlyVec3 c = kly_v3((float)((double)center.x + off.x), (float)((double)center.y + off.y), (float)((double)center.z + off.z));
    KlyOverlapHit hits[256];
    KlyQueryFilter f = { .ignore_body = own_body(rt, rw, from) };
    uint32_t n = kly_physics_overlap_sphere(rw->physics, c, radius, &f, hits, 256);
    if (n > 256) n = 256;
    uint32_t count = 0;
    for (uint32_t i = 0; i < n; i++) {
        KlyEntity e = (KlyEntity)hits[i].user_data;
        if (!e || e == from) continue;
        bool dup = false;
        for (uint32_t k = 0; k < count && k < cap; k++) dup |= out[k] == e;
        if (dup) continue;
        if (count < cap) out[count] = e;
        count++;
    }
    return count;
}

/* ---- physics queries with shapes and layers (KlyGameApi.cast, overlap) ---- */

typedef struct QueryHit {
    KlyGameHit hit;
    uint64_t guid;   /* the entity's GUID, UINT64_MAX for terrain and tiles (last at a tie) */
    uint32_t order;  /* the physics' own order: a tie after both */
    int64_t key;     /* the distance on a 0.1 mm grid: hits closer than that are a tie (by GUID) */
} QueryHit;

static int64_t query_dist_key(float d) { return (int64_t)((double)d * 10000.0 + 0.5); }

static int query_hit_cmp(const void *pa, const void *pb) {
    const QueryHit *a = pa, *b = pb;
    if (a->key != b->key) return a->key < b->key ? -1 : 1;
    if (a->guid != b->guid) return a->guid < b->guid ? -1 : 1;
    return a->order < b->order ? -1 : a->order > b->order;
}

static uint64_t query_guid(const KlyRuntime *rt, KlyEntity e) {
    uint64_t g = e && kly_entity_alive(rt->ecs, e) ? kly_entity_guid(rt->ecs, e) : 0;
    return g ? g : UINT64_MAX;
}

static KlyQueryFilter query_filter(const KlyRuntime *rt, const RtWorld *rw, KlyEntity from, const KlyGameFilter *gf) {
    return (KlyQueryFilter){ .layer_mask = gf ? gf->mask : 0, .ignore_body = own_body(rt, rw, from),
                             .flags = gf && gf->characters ? KLY_QUERY_CHARACTERS : 0,
                             .ignore_character = rt_character_of(rt, from) };
}

static KlyShape *query_shape(const KlyGameShape *sh) {
    return sh ? kly_physics_shape_query((KlyShapeType)sh->type, sh->half_extents, sh->radius, sh->half_height) : NULL;
}

static KlyVec3 to_world_space(KlyVec3 p, KlyDVec3 off) {
    return kly_v3((float)((double)p.x + off.x), (float)((double)p.y + off.y), (float)((double)p.z + off.z));
}
static KlyVec3 to_zone_space(KlyVec3 p, KlyDVec3 off) {
    return kly_v3((float)((double)p.x - off.x), (float)((double)p.y - off.y), (float)((double)p.z - off.z));
}

static uint32_t api_cast(const KlyRuntime *rt, KlyEntity from, const KlyGameShape *shape, KlyVec3 origin, KlyVec3 dir,
                         float max_dist, const KlyGameFilter *gf, KlyGameHit *out, uint32_t cap) {
    KlyDVec3 off;
    RtWorld *rw = query_world(rt, from, &off);
    float len = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
    if (!rw || !(len > 0) || !(max_dist > 0)) return 0;
    float k = max_dist / len;
    KlyVec3 o = to_world_space(origin, off), d = kly_v3(dir.x * k, dir.y * k, dir.z * k);
    KlyQueryFilter f = query_filter(rt, rw, from, gf);
    enum { MAX = 512 };
    KlyVec(QueryHit) hits = { 0 };
    if (!shape) {
        static _Thread_local KlyRayHit rh[MAX];
        uint32_t n = KLY_MIN(kly_physics_raycast_all(rw->physics, o, d, &f, rh, MAX), (uint32_t)MAX);
        for (uint32_t i = 0; i < n; i++)
            kly_vec_push(&hits, ((QueryHit){ { (KlyEntity)rh[i].user_data, to_zone_space(rh[i].point, off), rh[i].normal,
                                               rh[i].fraction * max_dist },
                                             0, i }));
    } else {
        KlyShape *sh = query_shape(shape);
        if (!sh) return 0;
        static _Thread_local KlyShapeCastHit ch[MAX];
        uint32_t n = KLY_MIN(kly_physics_shape_cast(rw->physics, sh, o, shape->rot, d, &f, ch, MAX), (uint32_t)MAX);
        kly_physics_shape_release(sh);
        for (uint32_t i = 0; i < n; i++)
            kly_vec_push(&hits, ((QueryHit){ { (KlyEntity)ch[i].user_data, to_zone_space(ch[i].point, off), ch[i].normal,
                                               ch[i].fraction * max_dist },
                                             0, i }));
    }
    /* an entity once, at its nearest (the physics gives them nearest first) */
    uint32_t m = 0;
    for (uint32_t i = 0; i < hits.len; i++) {
        QueryHit h = hits.data[i];
        if (h.hit.entity == from && from) continue;
        bool dup = false;
        for (uint32_t j = 0; j < m && h.hit.entity; j++) dup |= hits.data[j].hit.entity == h.hit.entity;
        if (dup) continue;
        h.guid = query_guid(rt, h.hit.entity);
        h.key = query_dist_key(h.hit.distance);
        hits.data[m++] = h;
    }
    if (m > 1) qsort(hits.data, m, sizeof *hits.data, query_hit_cmp);
    for (uint32_t i = 0; i < m && i < cap; i++) out[i] = hits.data[i].hit;
    kly_vec_free(&hits);
    return m;
}

typedef struct OverlapEnt {
    uint64_t guid;
    KlyEntity e;
} OverlapEnt;

static int overlap_cmp(const void *pa, const void *pb) {
    const OverlapEnt *a = pa, *b = pb;
    if (a->guid != b->guid) return a->guid < b->guid ? -1 : 1;
    return a->e < b->e ? -1 : a->e > b->e;
}

static uint32_t api_overlap(const KlyRuntime *rt, KlyEntity from, const KlyGameShape *shape, KlyVec3 center,
                            const KlyGameFilter *gf, KlyEntity *out, uint32_t cap) {
    KlyDVec3 off;
    RtWorld *rw = query_world(rt, from, &off);
    KlyShape *sh = rw ? query_shape(shape) : NULL;
    if (!sh) return 0;
    KlyQueryFilter f = query_filter(rt, rw, from, gf);
    enum { MAX = 512 };
    static _Thread_local KlyOverlapHit oh[MAX];
    uint32_t n = KLY_MIN(kly_physics_overlap_shape(rw->physics, sh, to_world_space(center, off), shape->rot, &f, oh, MAX),
                         (uint32_t)MAX);
    kly_physics_shape_release(sh);
    KlyVec(OverlapEnt) ents = { 0 };
    for (uint32_t i = 0; i < n; i++) {
        KlyEntity e = (KlyEntity)oh[i].user_data;
        if (!e || e == from) continue;
        bool dup = false;
        kly_vec_foreach(OverlapEnt, x, &ents) dup |= x->e == e;
        if (!dup) kly_vec_push(&ents, ((OverlapEnt){ query_guid(rt, e), e }));
    }
    if (ents.len > 1) qsort(ents.data, ents.len, sizeof *ents.data, overlap_cmp);
    uint32_t count = ents.len;
    for (uint32_t i = 0; i < count && i < cap; i++) out[i] = ents.data[i].e;
    kly_vec_free(&ents);
    return count;
}

static int32_t api_physics_layer(const KlyRuntime *rt, const char *name) {
    return kly_physics_layers_find(rt_physics_layers((KlyRuntime *)rt), name);
}

/* The last tick's shift events: taken by this tick's on_shift delivery
 * (deliver_shift), or still in the shift system from where that tick's
 * update started adding them. */
static bool api_shift_event(const KlyRuntime *rt, uint32_t i, KlyShiftEvent *out) {
    const RtScripts *S = rt->scripts;
    if (S && S->shift_tick == rt->tick + 1) {
        if (i >= S->shift_events.len) return false;
        *out = S->shift_events.data[i];
        return true;
    }
    uint32_t n = 0;
    const KlyShiftEvent *ev = rt->shifts ? kly_shift_events(rt->shifts, &n) : NULL;
    uint32_t first = KLY_MIN(rt->shift_tick_first, n);
    if (!ev || i >= n - first) return false;
    *out = ev[first + i];
    return true;
}

/* ---- lifetime ---- */

void rt_scripts_api_init(KlyGameApi *g) {
    g->shift_event = api_shift_event;
    g->script_register = api_script_register;
    g->scripts_unload = api_scripts_unload;
    g->find_all = api_find_all;
    g->spawn = api_spawn;
    g->raycast = api_raycast;
    g->overlap_sphere = api_overlap_sphere;
    g->cast = api_cast;
    g->overlap = api_overlap;
    g->physics_layer = api_physics_layer;
    g->timer_start = api_timer_start;
    g->timer_cancel = api_timer_cancel;
    g->timer_left = api_timer_left;
    g->timer_fired = api_timer_fired;
    g->event_send = api_event_send;
    g->spawn_prefab = kly_runtime_spawn_prefab;
    g->children = api_children;
    g->prefab_root = api_prefab_root;
}

void rt_scripts_shutdown(KlyRuntime *rt) {
    if (rt->scripts) rt->scripts->shutting_down = true;
}

void rt_scripts_destroy(KlyRuntime *rt) {
    RtScripts *S = rt->scripts;
    if (!S) return;
    kly_vec_foreach(RtScript *, p, &S->all) {
        RtScript *rs = *p;
        if (rs->query) kly_query_free(rt->ecs, rs->query);
        kly_vec_free(&rs->inst);
        kly_free(rs->name);
        kly_free(rs);
    }
    kly_vec_free(&S->all);
    kly_vec_free(&S->order);
    kly_vec_foreach(RtScriptGroup *, g, &S->groups) kly_free(*g);
    kly_vec_free(&S->groups);
    if (S->players) kly_query_free(rt->ecs, S->players);
    kly_vec_foreach(RtFindQuery, f, &S->finds) kly_query_free(rt->ecs, f->q);
    kly_vec_free(&S->finds);
    kly_vec_free(&S->scratch);
    kly_vec_free(&S->find_scratch);
    kly_vec_free(&S->notes);
    kly_vec_free(&S->shift_events);
    kly_vec_foreach(RtCharPrev, c, &S->chars) kly_vec_free(&c->touches);
    kly_vec_free(&S->chars);
    kly_vec_free(&S->events);
    kly_vec_free(&S->due);
    for (uint32_t i = 0; i < S->prefabs.count; i++)
        if (S->prefabs.values[i]) kly_prefab_free((KlyPrefab *)(uintptr_t)S->prefabs.values[i]);
    kly_map_free(&S->prefabs);
    kly_free(S);
    rt->scripts = NULL;
}
