/* Klytotech editor — the play-mode child process.
 *
 * Attaches to the editor's shared memory, rebuilds the project and the
 * loaded zones from the snapshot into its own ECS, loads the project's game
 * modules when built (<project>/.klyto/bin/<module>.<ext>), then ticks the
 * simulation at a fixed step, renders the scene offscreen into the shared
 * frame buffers and answers commands. Crashes are caught by signal /
 * exception handlers that write a stack trace into shared memory.
 *
 * After the runtime integration lands this loop is replaced by the player
 * runtime in child mode (same snapshot and protocol); the built-in "player
 * controller" below stands in for template game code until then: it moves
 * KlyPlayerStart entities with the forwarded WASD / arrow keys. */
#include "ed_internal.h"
#include "ed_ipc.h"
#include "ed_types.h"
#include "kly/ecs.h"
#include "kly/log.h"
#include "kly/module.h"
#include "kly/serial.h"
#include "kly/thread.h"
#include "kly/world.h"

#include <stdio.h>
#include <stdlib.h>

typedef struct Child {
    EdPlayShared *sh;
    KlyEcs *ecs;
    KlyProject *project;
    KlyWorld *world;
    KlyIVec3 anchor;
    EdCamera cam;
    KlyModuleHost *modules;
    EdOffscreen *gpu;
    EdScene scene;
    bool keys[KLY_KEY_COUNT];
    bool paused, stop;
    uint32_t steps;
    char root[512];
} Child;

static EdPlayShared *g_sh;

static void log_sink(KlyLogLevel level, const char *file, int line, const char *msg, void *user) {
    (void)file, (void)line, (void)user;
    if (!g_sh) return;
    char buf[512];
    buf[0] = (char)level;
    size_t n = strlen(msg);
    if (n > sizeof buf - 2) n = sizeof buf - 2;
    memcpy(buf + 1, msg, n);
    buf[n + 1] = 0;
    ed_ring_send(&g_sh->to_editor, ED_MSG_LOG, buf, (uint32_t)(n + 2));
}

static bool load_snapshot(Child *c, KlyStr text) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (!kly_kdl_parse(&doc, text)) {
        kly_log_error("play: snapshot: %s", doc.error);
        kly_kdl_free(&doc);
        return false;
    }
    c->ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    ed_register_types(c->ecs);
    c->project = kly_project_create(&(KlyProjectDesc){ .ecs = c->ecs });
    const char *world_key = "Main";
    KlyStrBuf err = { 0 };
    bool ok = true;
    kly_kdl_foreach_child(&doc.root, n) {
        const char *a0 = kly_kdl_as_str(kly_kdl_get_arg(n, 0), "");
        if (strcmp(n->name, "snapshot") == 0) {
            snprintf(c->root, sizeof c->root, "%s", kly_kdl_as_str(kly_kdl_get_prop(n, "root"), ""));
            world_key = kly_kdl_as_str(kly_kdl_get_prop(n, "world"), "Main");
        } else if (strcmp(n->name, "active") == 0) {
            c->anchor = kly_iv3((int32_t)kly_kdl_as_int(kly_kdl_get_arg(n, 0), 0), (int32_t)kly_kdl_as_int(kly_kdl_get_arg(n, 1), 0),
                                (int32_t)kly_kdl_as_int(kly_kdl_get_arg(n, 2), 0));
        } else if (strcmp(n->name, "camera") == 0) {
            c->cam.pos = kly_v3((float)kly_kdl_as_float(kly_kdl_get_arg(n, 0), 0), (float)kly_kdl_as_float(kly_kdl_get_arg(n, 1), 0),
                                (float)kly_kdl_as_float(kly_kdl_get_arg(n, 2), 0));
            c->cam.yaw = (float)kly_kdl_as_float(kly_kdl_get_prop(n, "yaw"), 0);
            c->cam.pitch = (float)kly_kdl_as_float(kly_kdl_get_prop(n, "pitch"), 0);
            c->cam.fov_y = (float)kly_kdl_as_float(kly_kdl_get_prop(n, "fov"), 1.0);
        } else if (strcmp(n->name, "kproj") == 0) {
            ok &= kly_project_read_kproj(c->project, kly_str(a0), "snapshot.kproj", &err);
        } else if (strcmp(n->name, "kworld") == 0) {
            KlyWorld *w = kly_project_world(c->project, a0);
            const char *t = kly_kdl_as_str(kly_kdl_get_arg(n, 1), "");
            ok &= w && kly_world_read_kworld(w, kly_str(t), "snapshot.kworld", &err);
        } else if (strcmp(n->name, "klinks") == 0) {
            ok &= kly_project_read_links(c->project, kly_str(a0), "snapshot.klinks", &err);
        } else if (strcmp(n->name, "zone") == 0) {
            KlyWorld *w = NULL;
            KlyZoneKey z = kly_project_zone_find(c->project, kly_str(a0), &w);
            const char *t = kly_kdl_as_str(kly_kdl_get_arg(n, 1), "");
            ok &= z && w && kly_zone_read(w, z, kly_str(t), a0, &err);
        }
    }
    c->world = kly_project_world(c->project, world_key);
    if (!ok) kly_log_error("play: snapshot: %s", kly_sb_cstr(&err));
    kly_sb_free(&err);
    kly_kdl_free(&doc);
    return ok && c->world;
}

static void load_modules(Child *c) {
    c->modules = kly_module_host_create(&(KlyModuleHostDesc){ .ecs = c->ecs, .first_module_id = 100 });
    for (uint32_t i = 0; i < kly_project_module_count(c->project); i++) {
        const char *name = kly_project_module(c->project, i);
        char path[700];
        snprintf(path, sizeof path, "%s/.klyto/bin/%s%s", c->root, name, kly_module_lib_extension());
        FILE *f = fopen(path, "rb");
        if (!f) {
            kly_log_info("play: game module '%s' is not built (%s); running without it", name, path);
            continue;
        }
        fclose(f);
        if (kly_module_host_open(c->modules, name, path)) {
            char msg[256];
            snprintf(msg, sizeof msg, "%s loaded", name);
            ed_ring_send(&c->sh->to_editor, ED_MSG_RELOAD, msg, (uint32_t)strlen(msg) + 1);
        }
    }
}

/* The template player controller (stand-in for game module code). */
static void player_controller(Child *c, float dt) {
    KlyQuery *q = kly_query_new(c->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyTransform), KLY_ACCESS_WRITE },
                                                                   { KLY_ID(KlyPlayerStart), KLY_ACCESS_READ } } });
    for (KlyIter it = kly_query_iter(c->ecs, q); kly_query_next(&it);) {
        KlyTransform *t = kly_field(&it, KlyTransform, 0);
        const KlyPlayerStart *ps = kly_field(&it, KlyPlayerStart, 1);
        for (uint32_t i = 0; i < it.count; i++) {
            float turn = (c->keys[KLY_KEY_LEFT] ? 1.0f : 0.0f) - (c->keys[KLY_KEY_RIGHT] ? 1.0f : 0.0f);
            if (turn != 0.0f) t[i].rot = kly_quat_norm(kly_quat_mul(kly_quat_axis_angle(kly_v3(0, 1, 0), turn * 2.0f * dt), t[i].rot));
            float fwd = (c->keys[KLY_KEY_W] || c->keys[KLY_KEY_UP] ? 1.0f : 0.0f) - (c->keys[KLY_KEY_S] || c->keys[KLY_KEY_DOWN] ? 1.0f : 0.0f);
            float side = (c->keys[KLY_KEY_D] ? 1.0f : 0.0f) - (c->keys[KLY_KEY_A] ? 1.0f : 0.0f);
            KlyVec3 f = kly_quat_rotate(t[i].rot, kly_v3(0, 0, -1)), r = kly_quat_rotate(t[i].rot, kly_v3(1, 0, 0));
            KlyVec3 mv = kly_v3_add(kly_v3_scale(f, fwd), kly_v3_scale(r, side));
            t[i].pos = kly_v3_add(t[i].pos, kly_v3_scale(mv, ps[i].move_speed * dt));
        }
    }
    kly_query_free(c->ecs, q);
}

static KlyMat4 world_matrix(Child *c, KlyEntity e, bool proxy) {
    const KlyTransform *t = kly_get(c->ecs, e, KlyTransform);
    KlyMat4 m = t ? kly_transform_matrix(*t) : kly_mat4_identity();
    KlyEntity p = kly_target(c->ecs, e, KLY_ID(ChildOf), 0);
    for (int d = 0; p && d < 16; d++) {
        const KlyTransform *pt = kly_get(c->ecs, p, KlyTransform);
        if (pt) {
            KlyTransform pr = *pt;
            if (proxy) pr.scale = kly_v3(1, 1, 1);
            m = kly_mat4_mul(kly_transform_matrix(pr), m);
        }
        p = kly_target(c->ecs, p, KLY_ID(ChildOf), 0);
    }
    KlyEntity zent = kly_target(c->ecs, e, KLY_ID(InZone), 0);
    KlyZoneRef zr = zent ? kly_world_zone_ref_of_entity(c->world, zent) : (KlyZoneRef){ 0 };
    if (zr.world) m = kly_mat4_mul(kly_mat4_translate(kly_world_camera_offset(c->world, zr.anchor, c->anchor)), m);
    return m;
}

static void build_scene(Child *c, uint32_t w, uint32_t h) {
    EdScene *s = &c->scene;
    kly_vec_clear(&s->zones);
    kly_vec_clear(&s->boxes);
    static const uint32_t palette[] = { 0x8fa3bfff, 0xb39b7dff, 0x8fb39bff, 0xa98fbfff, 0xbfae8fff, 0x8fb7bfff };
    KlyQuery *q = kly_query_new(c->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyTransform), KLY_ACCESS_READ } } });
    KlyEntity rig = 0;
    for (KlyIter it = kly_query_iter(c->ecs, q); kly_query_next(&it);) {
        for (uint32_t i = 0; i < it.count; i++) {
            KlyEntity e = it.entities[i];
            if (kly_has(c->ecs, e, KlyCameraRig)) {
                rig = e;
                continue; /* the camera itself is not drawn */
            }
            const KlyEditorProxy *px = kly_get(c->ecs, e, KlyEditorProxy);
            uint32_t col = palette[kly_hash_u64(kly_entity_guid(c->ecs, e)) % 6];
            if (px && (px->color.x > 0 || px->color.y > 0 || px->color.z > 0))
                col = ((uint32_t)(px->color.x * 255) << 24) | ((uint32_t)(px->color.y * 255) << 16) | ((uint32_t)(px->color.z * 255) << 8) | 0xff;
            if (kly_has(c->ecs, e, KlyPlayerStart)) col = 0xf28c33ff;
            kly_vec_push(&s->boxes, (EdSceneBox){ .model = world_matrix(c, e, true), .color = col, .zone = 0 });
        }
    }
    kly_query_free(c->ecs, q);
    kly_vec_push(&s->zones, (EdSceneZone){ .key = 1, .tier = KLY_EDITOR_TIER_ACTIVE, .box_count = s->boxes.len });
    /* Camera: the rig's entity if there is one, else the editor camera. */
    KlyVec3 pos = c->cam.pos, fwd;
    if (rig) {
        KlyMat4 m = world_matrix(c, rig, true);
        pos = kly_v3(m.m[12], m.m[13], m.m[14]);
        fwd = kly_v3_norm(kly_mat4_mul_dir(m, kly_v3(0, -0.25f, -1)));
    } else {
        fwd = kly_v3(-sinf(c->cam.yaw) * cosf(c->cam.pitch), sinf(c->cam.pitch), -cosf(c->cam.yaw) * cosf(c->cam.pitch));
    }
    s->view = kly_mat4_look_at(pos, kly_v3_add(pos, fwd), kly_v3(0, 1, 0));
    s->proj = kly_mat4_perspective(c->cam.fov_y > 0.1f ? c->cam.fov_y : 1.0f, (float)w / (float)h, 0.05f, 2000.0f);
    s->cam_pos = pos;
    s->width = w;
    s->height = h;
    s->clear = 0x2a3a52ff;
}

static void answer_read(Child *c, const uint8_t *buf) {
    uint64_t guid;
    memcpy(&guid, buf, 8);
    const char *comp = (const char *)buf + 8;
    KlyEntity e = kly_entity_by_guid(c->ecs, guid);
    KlyId id = kly_component_lookup(c->ecs, comp);
    const void *v = e && id ? kly_get_id(c->ecs, e, id) : NULL;
    KlyStrBuf text = { 0 };
    if (v) {
        KlyKdlDoc doc;
        kly_kdl_init(&doc);
        KlySerialCtx sc = kly_serial_ctx(kly_ecs_types(c->ecs));
        KlyKdlNode *n = kly_kdl_add(&doc, &doc.root, comp);
        kly_serial_write_kdl(&sc, kly_component_type(c->ecs, id)->id, v, NULL, &doc, n);
        kly_kdl_write(&doc.root, &text);
        kly_kdl_free(&doc);
    } else {
        kly_sb_append_c(&text, "(missing)");
    }
    KlyStrBuf msg = { 0 };
    kly_sb_append(&msg, (KlyStr){ (const char *)buf, 8 });
    kly_sb_append(&msg, (KlyStr){ comp, strlen(comp) + 1 });
    kly_sb_append(&msg, (KlyStr){ kly_sb_cstr(&text), text.len + 1 });
    ed_ring_send(&c->sh->to_editor, ED_MSG_VALUE, msg.data, (uint32_t)msg.len);
    kly_sb_free(&msg);
    kly_sb_free(&text);
}

static void apply_write(Child *c, const uint8_t *buf) {
    uint64_t guid;
    memcpy(&guid, buf, 8);
    const char *comp = (const char *)buf + 8;
    const char *fields = comp + strlen(comp) + 1;
    KlyEntity e = kly_entity_by_guid(c->ecs, guid);
    KlyId id = kly_component_lookup(c->ecs, comp);
    void *v = e && id ? kly_get_mut_id(c->ecs, e, id) : NULL;
    if (!v) return;
    KlyStrBuf text = { 0 };
    kly_sb_appendf(&text, "c { %s }", fields);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (kly_kdl_parse(&doc, kly_sb_str(&text))) {
        KlySerialCtx sc = kly_serial_ctx(kly_ecs_types(c->ecs));
        kly_serial_read_kdl(&sc, kly_component_type(c->ecs, id)->id, v, kly_kdl_child(&doc.root, "c"));
    } else {
        kly_log_warn("play: bad field edit: %s", doc.error);
    }
    kly_kdl_free(&doc);
    kly_sb_free(&text);
}

/* Debug crash: a write through a pointer the compiler can't prove null. */
volatile uintptr_t ed_play_crash_address;

static void commands(Child *c) {
    static uint8_t buf[8192];
    EdMsgHeader h;
    while (ed_ring_recv(&c->sh->to_child, &h, buf, sizeof buf - 1)) {
        buf[h.size] = 0;
        switch (h.type) {
        case ED_MSG_PAUSE: c->paused = true; break;
        case ED_MSG_RESUME: c->paused = false; break;
        case ED_MSG_STEP: c->steps++; break;
        case ED_MSG_STOP: c->stop = true; break;
        case ED_MSG_INPUT: {
            KlyEvent ev;
            if (h.size != sizeof ev) break;
            memcpy(&ev, buf, sizeof ev);
            if ((ev.type == KLY_EVENT_KEY_DOWN || ev.type == KLY_EVENT_KEY_UP) && ev.key.key < KLY_KEY_COUNT)
                c->keys[ev.key.key] = ev.type == KLY_EVENT_KEY_DOWN;
            break;
        }
        case ED_MSG_READ: answer_read(c, buf); break;
        case ED_MSG_WRITE: apply_write(c, buf); break;
        case ED_MSG_CRASH:
            kly_log_error("play: crashing on request (debug)");
            *(volatile int *)ed_play_crash_address = 42;
            break;
        default: break;
        }
    }
}

int kly_editor_play_child_main(const char *shm_name) {
    if (!shm_name) shm_name = getenv("KLY_PLAY_SHM");
    if (!shm_name) return 2;
    EdShm *shm = ed_shm_open(shm_name);
    if (!shm) {
        fprintf(stderr, "play child: cannot open %s\n", shm_name);
        return 2;
    }
    EdPlayShared *sh = ed_shm_ptr(shm);
    if (sh->magic != ED_PLAY_MAGIC || sh->version != ED_PLAY_VERSION) {
        ed_shm_close(shm);
        return 2;
    }
    g_sh = sh;
    ed_crash_handlers_install(sh->crash, ED_CRASH_TEXT, &sh->state);
    kly_log_set_stderr(false);
    int sink = kly_log_add_sink(log_sink, NULL);
    Child c = { .sh = sh };
    c.cam.fov_y = 1.0f;
    KlyStr snap = { (const char *)sh + sh->snapshot_offset, (size_t)sh->snapshot_size };
    if (!load_snapshot(&c, snap)) {
        atomic_store(&sh->state, ED_CHILD_EXITED);
        kly_log_remove_sink(sink);
        return 1;
    }
    load_modules(&c);
    c.gpu = ed_offscreen_create();
    if (!c.gpu) kly_log_warn("play: no GPU in the play process; the viewport shows no frames");
    kly_log_info("play: %u entities, %u game module(s)", kly_entity_count(c.ecs), kly_project_module_count(c.project));
    ed_ring_send(&sh->to_editor, ED_MSG_READY, NULL, 0);
    atomic_store(&sh->state, ED_CHILD_RUNNING);
    const float dt = 1.0f / 60.0f;
    uint32_t back = 1;
    uint64_t idle = 0;
    while (!c.stop) {
        uint64_t t0 = kly_time_ns(); // determinism: frame pacing and profiler only
        commands(&c);
        if (!atomic_load(&sh->editor_alive)) break;
        atomic_store(&sh->state, c.paused ? ED_CHILD_PAUSED : ED_CHILD_RUNNING);
        float tick_ms = 0;
        if (!c.paused || c.steps) {
            if (c.steps) c.steps--;
            uint64_t tt = kly_time_ns(); // determinism: profiler sample (presentation only)
            player_controller(&c, dt);
            kly_ecs_progress(c.ecs, dt);
            tick_ms = (float)((double)(kly_time_ns() - tt) / 1e6); // determinism: profiler sample
            atomic_fetch_add(&sh->ticks, 1);
        }
        uint32_t w = atomic_load(&sh->want_w), h = atomic_load(&sh->want_h);
        w = KLY_CLAMP(w, 16u, ED_PLAY_MAX_W);
        h = KLY_CLAMP(h, 16u, ED_PLAY_MAX_H);
        if (c.gpu) {
            build_scene(&c, w, h);
            if (ed_offscreen_render(c.gpu, &c.scene, ed_play_frame(sh, back))) {
                sh->frame_w[back] = w;
                sh->frame_h[back] = h;
                atomic_store(&sh->frame_front, back);
                atomic_fetch_add(&sh->frame_seq, 1);
                back ^= 1;
            }
        }
        float frame_ms = (float)((double)(kly_time_ns() - t0) / 1e6); // determinism: profiler sample
        uint64_t ticks = atomic_load(&sh->ticks);
        if (ticks % 15 == 0 || c.paused) {
            EdProfileSample ps = { ticks, tick_ms, frame_ms, kly_entity_count(c.ecs), 0 };
            if (!c.paused || (idle++ % 30) == 0) ed_ring_send(&sh->to_editor, ED_MSG_PROFILE, &ps, sizeof ps);
        }
        atomic_fetch_add(&sh->heartbeat, 1);
        if (frame_ms < 16.0f) kly_thread_sleep_ms((uint32_t)(16.0f - frame_ms));
    }
    kly_log_info("play: stopping after %llu ticks", (unsigned long long)atomic_load(&sh->ticks));
    ed_offscreen_destroy(c.gpu);
    kly_module_host_destroy(c.modules);
    kly_project_destroy(c.project);
    kly_ecs_destroy(c.ecs);
    kly_vec_free(&c.scene.zones);
    kly_vec_free(&c.scene.boxes);
    atomic_store(&sh->state, ED_CHILD_EXITED);
    kly_log_remove_sink(sink);
    g_sh = NULL;
    ed_shm_close(shm);
    return 0;
}
