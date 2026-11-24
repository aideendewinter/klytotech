/* Editor undo / redo over the type registry (kly/editor_undo.h) and the
 * pure tool math (kly/editor_tools.h). No window, no GPU. */
#include "kly_test.h"
#include "kly/ecs.h"
#include "kly/editor_tools.h"
#include "kly/editor_undo.h"
#include "kly/mem.h"

#define HEALTH_FIELDS(F)                          \
    F(float, current, KLY_RANGE(0.0, 100.0))      \
    F(float, max, KLY_RANGE(1.0, 100.0))          \
    F(KlyString, label, KLY_NONE)                 \
    F(uint64_t, target, KLY_ENTITY_REF)
KLY_COMPONENT(UHealth, HEALTH_FIELDS)
KLY_COMPONENT_IMPL(UHealth, HEALTH_FIELDS)
KLY_TAG(UMarker)
KLY_TAG_IMPL(UMarker)

static KlyEcs *mk(void) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ .editor = true });
    kly_register(ecs, UHealth);
    kly_register(ecs, UMarker);
    return ecs;
}

KLY_TEST(editor_undo_field_change_is_a_delta) {
    KlyEcs *ecs = mk();
    KlyUndoStack *u = kly_undo_create(ecs);
    KlyEntity e = kly_entity_new(ecs);
    UHealth *h = kly_ensure(ecs, e, UHealth);
    h->current = 10;
    h->max = 50;
    float v = 25;
    KLY_EXPECT(kly_undo_set_field(u, e, KLY_ID(UHealth), "current", &v));
    KLY_EXPECT(kly_get(ecs, e, UHealth)->current == 25);
    /* A later, unrecorded change to another field survives undoing this one. */
    kly_get_mut(ecs, e, UHealth)->max = 77;
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT(kly_get(ecs, e, UHealth)->current == 10);
    KLY_EXPECT(kly_get(ecs, e, UHealth)->max == 77);
    KLY_EXPECT(kly_undo_redo(u));
    KLY_EXPECT(kly_get(ecs, e, UHealth)->current == 25);
    KLY_EXPECT(kly_entity_guid(ecs, e) != 0); /* assigned on first edit */
    kly_undo_destroy(u);
    kly_ecs_destroy(ecs);
}

KLY_TEST(editor_undo_gesture_coalesces) {
    KlyEcs *ecs = mk();
    KlyUndoStack *u = kly_undo_create(ecs);
    KlyEntity e = kly_entity_new(ecs);
    kly_ensure(ecs, e, UHealth)->current = 1;
    kly_undo_begin(u, "Drag");
    for (int i = 2; i <= 10; i++) {
        kly_undo_capture(u, e, KLY_ID(UHealth));
        kly_get_mut(ecs, e, UHealth)->current = (float)i;
        kly_undo_commit(u, e, KLY_ID(UHealth), "step");
    }
    kly_undo_end(u);
    KLY_EXPECT_EQ_INT(kly_undo_depth(u), 1);
    KLY_EXPECT_STR(kly_undo_label(u), "Drag");
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT(kly_get(ecs, e, UHealth)->current == 1);
    KLY_EXPECT(kly_undo_redo(u));
    KLY_EXPECT(kly_get(ecs, e, UHealth)->current == 10);
    kly_undo_destroy(u);
    kly_ecs_destroy(ecs);
}

KLY_TEST(editor_undo_delete_restores_tree_and_references) {
    KlyEcs *ecs = mk();
    KlyUndoStack *u = kly_undo_create(ecs);
    KlyEntity parent = kly_undo_create_entity(u, "Parent", NULL, 0);
    KlyEntity child = kly_entity_new(ecs);
    kly_entity_set_name(ecs, child, "Child");
    kly_add_id(ecs, child, kly_pair(KLY_ID(ChildOf), parent));
    kly_add(ecs, child, UMarker);
    UHealth *h = kly_ensure(ecs, child, UHealth);
    h->current = 42;
    h->label = kly_strdup("hello");
    h->target = parent;
    KlyEntity other = kly_entity_new(ecs);
    kly_ensure(ecs, other, UHealth)->target = child; /* a reference from outside */
    KLY_EXPECT(kly_undo_delete_entity(u, parent));
    KLY_EXPECT(!kly_entity_alive(ecs, parent) && !kly_entity_alive(ecs, child));
    KLY_EXPECT(kly_undo_undo(u));
    /* Same handles, so references held elsewhere still resolve. */
    KLY_REQUIRE(kly_entity_alive(ecs, parent) && kly_entity_alive(ecs, child));
    KLY_EXPECT_STR(kly_entity_name(ecs, child), "Child");
    KLY_EXPECT(kly_has(ecs, child, UMarker));
    KLY_EXPECT(kly_target(ecs, child, KLY_ID(ChildOf), 0) == parent);
    const UHealth *r = kly_get(ecs, child, UHealth);
    KLY_EXPECT(r->current == 42 && r->target == parent && r->label && strcmp(r->label, "hello") == 0);
    KLY_EXPECT(kly_get(ecs, other, UHealth)->target == child);
    KLY_EXPECT(kly_undo_redo(u));
    KLY_EXPECT(!kly_entity_alive(ecs, child));
    /* Undo the delete, then the create. */
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT(!kly_entity_alive(ecs, parent));
    KLY_EXPECT(kly_undo_redo(u));
    KLY_EXPECT(kly_entity_alive(ecs, parent));
    kly_undo_destroy(u);
    kly_ecs_destroy(ecs);
}

KLY_TEST(editor_undo_add_remove_component) {
    KlyEcs *ecs = mk();
    KlyUndoStack *u = kly_undo_create(ecs);
    KlyEntity e = kly_entity_new(ecs);
    UHealth v = { .current = 5, .max = 9 };
    KLY_EXPECT(kly_undo_add_component(u, e, KLY_ID(UHealth), &v));
    KLY_EXPECT(kly_undo_remove_component(u, e, KLY_ID(UHealth)));
    KLY_EXPECT(!kly_has(ecs, e, UHealth));
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT(kly_has(ecs, e, UHealth) && kly_get(ecs, e, UHealth)->max == 9);
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT(!kly_has(ecs, e, UHealth));
    KLY_EXPECT(!kly_undo_can_undo(u));
    KLY_EXPECT(kly_undo_redo(u) && kly_get(ecs, e, UHealth)->current == 5);
    kly_undo_destroy(u);
    kly_ecs_destroy(ecs);
}

static int g_custom;
static void c_redo(void *d) { g_custom += *(int *)d; }
static void c_undo(void *d) { g_custom -= *(int *)d; }

KLY_TEST(editor_undo_custom_commands_and_owners) {
    KlyEcs *ecs = mk();
    KlyUndoStack *u = kly_undo_create(ecs);
    g_custom = 0;
    for (int i = 0; i < 3; i++) {
        int *d = kly_alloc(sizeof(int));
        *d = 5;
        g_custom += 5;
        kly_undo_push(u, &(KlyUndoCommandDesc){ .label = "Add", .redo = c_redo, .undo = c_undo, .free = kly_free,
                                                .data = d, .owner = i == 2 ? 7u : 0u });
    }
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT_EQ_INT(g_custom, 10);
    KLY_EXPECT(kly_undo_redo(u));
    /* Unloading extension 7 drops its entry (and what follows). */
    kly_undo_remove_owner(u, 7);
    KLY_EXPECT_EQ_INT(kly_undo_depth(u), 2);
    KLY_EXPECT(!kly_undo_can_redo(u));
    kly_undo_destroy(u);
    kly_ecs_destroy(ecs);
}

/* A failed set_field (bad path) must not throw away captures of an
 * unrelated gesture in progress. */
KLY_TEST(editor_undo_bad_field_path_keeps_other_captures) {
    KlyEcs *ecs = mk();
    KlyUndoStack *u = kly_undo_create(ecs);
    KlyEntity a = kly_entity_new(ecs), b = kly_entity_new(ecs);
    kly_ensure(ecs, a, UHealth)->current = 1;
    kly_ensure(ecs, b, UHealth)->current = 2;
    kly_undo_begin(u, "Drag");
    KLY_REQUIRE(kly_undo_capture(u, a, KLY_ID(UHealth)));
    kly_get_mut(ecs, a, UHealth)->current = 3;
    float v = 9;
    KLY_EXPECT(!kly_undo_set_field(u, b, KLY_ID(UHealth), "no_such_field", &v));
    KLY_EXPECT(kly_undo_capturing(u, a, KLY_ID(UHealth)));
    KLY_EXPECT(!kly_undo_capturing(u, b, KLY_ID(UHealth)));
    KLY_EXPECT(kly_undo_commit(u, a, KLY_ID(UHealth), "step"));
    kly_undo_end(u);
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT(kly_get(ecs, a, UHealth)->current == 1);
    kly_undo_destroy(u);
    kly_ecs_destroy(ecs);
}

/* Model-based check of undo/redo: random edits, groups, undos and redos on
 * a small hierarchy; after every step the world must equal the model's
 * state at the stack's cursor. Entities are compared by GUID. */
#define UM_MAX 48
typedef struct UmEnt {
    uint64_t guid, parent; /* parent GUID, 0 = root */
    bool alive, health, marker;
    float current;
} UmEnt;
typedef struct UmState {
    UmEnt e[UM_MAX];
    uint32_t n;
} UmState;

static uint64_t um_rand(uint64_t *s) {
    *s = *s * 6364136223846793005ull + 1442695040888963407ull;
    return *s >> 33;
}

static void um_capture(KlyEcs *ecs, const UmState *known, UmState *out) {
    *out = *known;
    for (uint32_t i = 0; i < out->n; i++) {
        UmEnt *m = &out->e[i];
        KlyEntity e = kly_entity_by_guid(ecs, m->guid);
        m->alive = e && kly_entity_alive(ecs, e);
        m->health = m->alive && kly_has(ecs, e, UHealth);
        m->marker = m->alive && kly_has(ecs, e, UMarker);
        m->current = m->health ? kly_get(ecs, e, UHealth)->current : 0;
        KlyEntity p = m->alive ? kly_target(ecs, e, KLY_ID(ChildOf), 0) : 0;
        m->parent = p ? kly_entity_guid(ecs, p) : 0;
        if (!m->alive) m->parent = 0;
    }
}

static bool um_equal(const UmState *a, const UmState *b) {
    if (a->n != b->n) return false;
    for (uint32_t i = 0; i < a->n; i++) {
        const UmEnt *x = &a->e[i], *y = &b->e[i];
        if (x->alive != y->alive) return false;
        if (!x->alive) continue;
        if (x->health != y->health || x->marker != y->marker || x->parent != y->parent) return false;
        if (x->health && x->current != y->current) return false;
    }
    return true;
}

static KlyEntity um_pick(KlyEcs *ecs, const UmState *s, uint64_t *rng) {
    if (!s->n) return 0;
    for (int tries = 0; tries < 8; tries++) {
        const UmEnt *m = &s->e[um_rand(rng) % s->n];
        KlyEntity e = kly_entity_by_guid(ecs, m->guid);
        if (e && kly_entity_alive(ecs, e)) return e;
    }
    return 0;
}

KLY_TEST(editor_undo_matches_model) {
    for (uint64_t seed = 1; seed <= 12; seed++) {
        KlyEcs *ecs = mk();
        KlyUndoStack *u = kly_undo_create(ecs);
        uint64_t rng = seed;
        UmState known = { .n = 0 };       /* every entity ever created (GUIDs) */
        UmState *hist = KLY_NEW_ARRAY(UmState, 400);
        uint32_t hist_len = 1, cursor = 0; /* hist[cursor] = state with `cursor` entries applied */
        um_capture(ecs, &known, &hist[0]);
        for (uint32_t step = 0; step < 250; step++) {
            uint32_t r = (uint32_t)(um_rand(&rng) % 100);
            bool recorded = false;
            if (r < 12 && kly_undo_can_undo(u)) {
                KLY_REQUIRE(kly_undo_undo(u));
                cursor--;
            } else if (r < 20 && kly_undo_can_redo(u)) {
                KLY_REQUIRE(kly_undo_redo(u));
                cursor++;
            } else {
                /* One recorded entry: a single edit or a group of two or three. */
                bool group = um_rand(&rng) % 4 == 0;
                uint32_t edits = group ? 2 + (uint32_t)(um_rand(&rng) % 2) : 1;
                if (group) kly_undo_begin(u, "Group");
                uint32_t before = kly_undo_depth(u);
                for (uint32_t k = 0; k < edits; k++) {
                    uint32_t what = (uint32_t)(um_rand(&rng) % 6);
                    KlyEntity e = um_pick(ecs, &known, &rng);
                    if (what == 0 || !e) {
                        if (known.n >= UM_MAX) continue;
                        KlyId ids[2] = { KLY_ID(UHealth), 0 };
                        uint32_t nid = 1;
                        if (e && um_rand(&rng) % 2) ids[nid++] = kly_pair(KLY_ID(ChildOf), e);
                        KlyEntity c = kly_undo_create_entity(u, "e", ids, nid);
                        known.e[known.n++] = (UmEnt){ .guid = kly_entity_guid(ecs, c) };
                    } else if (what == 1) {
                        kly_undo_delete_entity(u, e);
                    } else if (what == 2 && kly_has(ecs, e, UHealth)) {
                        float v = (float)(um_rand(&rng) % 1000);
                        kly_undo_set_field(u, e, KLY_ID(UHealth), "current", &v);
                    } else if (what == 3) {
                        if (kly_has(ecs, e, UMarker)) kly_undo_remove_component(u, e, KLY_ID(UMarker));
                        else kly_undo_add_component(u, e, KLY_ID(UMarker), NULL);
                    } else if (what == 4) {
                        if (kly_has(ecs, e, UHealth)) {
                            kly_undo_remove_component(u, e, KLY_ID(UHealth));
                        } else {
                            UHealth h = { .current = (float)(um_rand(&rng) % 50), .max = 100 };
                            kly_undo_add_component(u, e, KLY_ID(UHealth), &h);
                        }
                    } else if (kly_has(ecs, e, UHealth)) {
                        /* An inspector-style gesture: capture, edit, commit. */
                        kly_undo_capture(u, e, KLY_ID(UHealth));
                        kly_get_mut(ecs, e, UHealth)->current += 1;
                        kly_undo_commit(u, e, KLY_ID(UHealth), "nudge");
                    }
                }
                if (group) kly_undo_end(u);
                recorded = kly_undo_depth(u) == before + 1;
                if (recorded) {
                    cursor++;
                    hist_len = cursor + 1;
                    KLY_REQUIRE(hist_len <= 400);
                    um_capture(ecs, &known, &hist[cursor]);
                }
            }
            KLY_REQUIRE(kly_undo_depth(u) == cursor);
            UmState now;
            um_capture(ecs, &known, &now);
            /* The model may know newer GUIDs than the snapshot: compare on the common prefix. */
            UmState want = hist[cursor];
            for (uint32_t i = want.n; i < now.n; i++) want.e[i] = (UmEnt){ .guid = now.e[i].guid };
            want.n = now.n;
            if (!um_equal(&now, &want)) {
                kly_test_fail(__FILE__, __LINE__, "seed %llu step %u: world differs from the model at cursor %u",
                              (unsigned long long)seed, step, cursor);
                break;
            }
        }
        KLY_EXPECT(hist_len >= 1);
        kly_free(hist);
        kly_undo_destroy(u);
        kly_ecs_destroy(ecs);
    }
}

/* ---- tool math ---- */

KLY_TEST(editor_snap_grid_and_angles) {
    KLY_EXPECT_NEAR(kly_snap_value(1.26f, 0.25f), 1.25f, 1e-6);
    KlyVec3 p = kly_snap_grid(kly_v3(0.4f, -0.6f, 2.51f), 0.5f);
    KLY_EXPECT_NEAR(p.x, 0.5, 1e-6);
    KLY_EXPECT_NEAR(p.y, -0.5, 1e-6);
    KLY_EXPECT_NEAR(p.z, 2.5, 1e-6);
    KLY_EXPECT_NEAR(kly_snap_angle(0.30f, 15.0f), 15.0f * KLY_DEG2RAD, 1e-6);
    KLY_EXPECT_NEAR(kly_snap_unit(1.0f, 0.25f), 0.25, 1e-6);
    KLY_EXPECT_NEAR(kly_snap_unit(1.0f, 0.0f), 1.0, 1e-6);
}

KLY_TEST(editor_snap_objects) {
    KlyMat4 box = kly_mat4_trs(kly_v3(10, 0, 0), kly_quat_identity(), kly_v3(2, 2, 2));
    KlySnapHit h;
    KLY_REQUIRE(kly_snap_object(KLY_SNAP_OBJECT_VERTEX, kly_v3(11.2f, 0.9f, 1.1f), &box, 1, 1.0f, &h));
    KLY_EXPECT(kly_v3_near(h.point, kly_v3(11, 1, 1), 1e-5f));
    KLY_REQUIRE(kly_snap_object(KLY_SNAP_OBJECT_EDGE, kly_v3(11.2f, 0.2f, 1.1f), &box, 1, 1.0f, &h));
    KLY_EXPECT(kly_v3_near(h.point, kly_v3(11, 0.2f, 1), 1e-5f));
    KLY_REQUIRE(kly_snap_object(KLY_SNAP_OBJECT_FACE, kly_v3(10.2f, 1.5f, 0.3f), &box, 1, 1.0f, &h));
    KLY_EXPECT(kly_v3_near(h.point, kly_v3(10.2f, 1, 0.3f), 1e-5f));
    KLY_EXPECT(kly_v3_near(h.normal, kly_v3(0, 1, 0), 1e-5f));
    KLY_REQUIRE(kly_snap_object(KLY_SNAP_OBJECT_PIVOT, kly_v3(10.5f, 0, 0), &box, 1, 1.0f, &h));
    KLY_EXPECT(kly_v3_near(h.point, kly_v3(10, 0, 0), 1e-5f));
    KLY_EXPECT(!kly_snap_object(KLY_SNAP_OBJECT_PIVOT, kly_v3(20, 0, 0), &box, 1, 1.0f, &h));
    /* Surface alignment turns +Y onto the normal. */
    KlyQuat q = kly_snap_align_to_normal(kly_quat_identity(), kly_v3(1, 0, 0));
    KLY_EXPECT(kly_v3_near(kly_quat_rotate(q, kly_v3(0, 1, 0)), kly_v3(1, 0, 0), 1e-5f));
}

KLY_TEST(editor_gizmo_rays) {
    float t, s;
    KLY_EXPECT(kly_ray_aabb(kly_v3(0, 0, -5), kly_v3(0, 0, 1), (KlyAabb){ kly_v3(-1, -1, -1), kly_v3(1, 1, 1) }, &t));
    KLY_EXPECT_NEAR(t, 4.0, 1e-5);
    KLY_EXPECT(!kly_ray_box(kly_v3(5, 5, -5), kly_v3(0, 0, 1), kly_mat4_identity(), &t));
    KLY_EXPECT(kly_ray_axis_closest(kly_v3(3, 5, 0), kly_v3(0, -1, 0), kly_v3(0, 0, 0), kly_v3(1, 0, 0), &s));
    KLY_EXPECT_NEAR(s, 3.0, 1e-4);
    KLY_EXPECT_NEAR(kly_point_segment_distance(kly_v2(5, 3), kly_v2(0, 0), kly_v2(10, 0)), 3.0, 1e-5);
}

/* An extension unloaded while a group is open: its commands leave the group
 * (their code is about to go), what came before them stays undoable. */
static int g_freed;
static void c_free_count(void *d) {
    g_freed++;
    kly_free(d);
}

KLY_TEST(editor_undo_open_group_drops_unloaded_owner) {
    KlyEcs *ecs = mk();
    KlyUndoStack *u = kly_undo_create(ecs);
    g_custom = 0;
    g_freed = 0;
    KlyEntity e = kly_entity_new(ecs);
    kly_ensure(ecs, e, UHealth)->current = 10;
    kly_undo_begin(u, "Mixed");
    float v = 20;
    KLY_EXPECT(kly_undo_set_field(u, e, KLY_ID(UHealth), "current", &v));
    for (int i = 0; i < 2; i++) {
        int *d = kly_alloc(sizeof(int));
        *d = 5;
        g_custom += 5;
        kly_undo_push(u, &(KlyUndoCommandDesc){ .label = "Ext", .redo = c_redo, .undo = c_undo, .free = c_free_count,
                                                .data = d, .owner = 9 });
    }
    kly_undo_remove_owner(u, 9);
    KLY_EXPECT_EQ_INT(g_freed, 2);
    kly_undo_end(u);
    KLY_EXPECT_EQ_INT(kly_undo_depth(u), 1);
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT_NEAR(kly_get(ecs, e, UHealth)->current, 10, 0);
    KLY_EXPECT_EQ_INT(g_custom, 10); /* the dropped commands are not undone */
    kly_undo_destroy(u);
    kly_ecs_destroy(ecs);
}

/* The component's layout changed between capture and commit (a module
 * reload re-registered it): the capture is dropped, not diffed. */
typedef struct UHealth2 {
    KlyString label;
    double current;
    KlyString note;
    float max;
} UHealth2;

KLY_TEST(editor_undo_commit_after_layout_change) {
    KlyEcs *ecs = mk();
    KlyUndoStack *u = kly_undo_create(ecs);
    KlyEntity e = kly_entity_new(ecs);
    UHealth *h = kly_ensure(ecs, e, UHealth);
    h->current = 10;
    h->max = 100;
    h->label = kly_strdup("before");
    kly_undo_begin(u, "Drag");
    KLY_REQUIRE(kly_undo_capture(u, e, KLY_ID(UHealth)));
    /* Same name, new layout (strings where floats were). */
    static const KlyFieldDesc fields[] = {
        { .name = "label", .type = KLY_TYPE_STRING, .offset = offsetof(UHealth2, label) },
        { .name = "current", .type = KLY_TYPE_F64, .offset = offsetof(UHealth2, current) },
        { .name = "note", .type = KLY_TYPE_STRING, .offset = offsetof(UHealth2, note) },
        { .name = "max", .type = KLY_TYPE_F32, .offset = offsetof(UHealth2, max) },
    };
    KlyTypeDesc d2 = { .name = UHealth__kly_desc()->name, .kind = KLY_KIND_STRUCT, .size = sizeof(UHealth2),
                       .align = _Alignof(UHealth2), .fields = fields, .field_count = 4 };
    KLY_REQUIRE(kly_component_register(ecs, &(KlyComponentDesc){ .type = &d2 }) == KLY_ID(UHealth));
    UHealth2 *h2 = kly_get_mut_id(ecs, e, KLY_ID(UHealth));
    KLY_REQUIRE(h2);
    h2->current = 55;
    KLY_EXPECT(!kly_undo_commit(u, e, KLY_ID(UHealth), "Drag"));
    kly_undo_end(u);
    KLY_EXPECT_EQ_INT(kly_undo_depth(u), 0);
    /* A gesture against the new layout records normally. */
    KLY_REQUIRE(kly_undo_capture(u, e, KLY_ID(UHealth)));
    h2 = kly_get_mut_id(ecs, e, KLY_ID(UHealth));
    h2->current = 60;
    KLY_EXPECT(kly_undo_commit(u, e, KLY_ID(UHealth), "Set"));
    KLY_EXPECT(kly_undo_undo(u));
    KLY_EXPECT_NEAR(((const UHealth2 *)kly_get_id(ecs, e, KLY_ID(UHealth)))->current, 55, 0);
    kly_undo_destroy(u);
    kly_ecs_destroy(ecs);
}
