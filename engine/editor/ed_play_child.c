/* Klytotech editor — the play-mode child process.
 *
 * The child is the game runtime (kly/runtime.h), the same object
 * klyto-player runs: it attaches to the editor's shared memory, creates a
 * KlyRuntime on the project, installs the snapshot's zone texts as
 * in-memory overrides (so unsaved edits play), starts a new game and then
 * ticks the runtime at its fixed step, rendering each frame offscreen into
 * shared textures (zero-copy, Vulkan external memory) or the shared frame
 * buffers. Unsaved terrain tiles from the snapshot are
 * adopted (and pinned) before the game starts, so the zones that stream in
 * find them resident instead of reading the files. The child reports its
 * startup stage in shared memory, so a slow start can be named. Forwarded input goes through the runtime's
 * input map; live reads and edits address entities by GUID and components
 * by reflected field. Crashes are caught by signal / exception handlers
 * that write a stack trace into shared memory.
 *
 * The loop is the editor protocol around the runtime rather than
 * kly_player_main itself, because commands (pause, step, field edits)
 * arrive between ticks. */
#include "ed_internal.h"
#include "ed_ipc.h"
#include "ed_types.h"
#include "kly/ecs.h"
#include "kly/fs.h"
#include "kly/kgui.h"
#include "kly/log.h"
#include "kly/module.h"
#include "kly/rhi.h"
#include "kly/runtime.h"
#include "kly/serial.h"
#include "kly/settings.h"
#include "kly/terrain.h"
#include "kly/thread.h"
#include "kly/world.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct Child {
    EdPlayShared *sh;
    KlyRuntime *rt;
    KlyEcs *ecs;
    bool paused, stop;
    uint32_t steps;
    char root[512];
    /* zero-copy frames (ed_ipc.h): exported textures the editor imports */
    bool zero_copy;
    KlyTexture ext[2];
    KlyExternalMemory ext_mem[2];
    uint32_t ext_w[2], ext_h[2];
    /* Record / Replay (kly_editor_play_record / _replay) */
    bool recording, replaying, replay_reported;
    char record_path[700];
    /* game sounds (kly/sound.h): the child's own device, none with
     * KLY_NO_AUDIO=1 or when there is none */
    KlyAudioDevice *audio;
} Child;

/* Zero-copy when the editor offers it on the same device and driver. */
static bool zero_copy_possible(Child *c) {
    KlyRhi *rhi = kly_runtime_rhi(c->rt);
    if (!rhi || !atomic_load(&c->sh->ext_editor)) return false;
    const KlyRhiInfo *info = kly_rhi_info(rhi);
    return info->external_memory && memcmp(info->device_uuid, c->sh->ext_device_uuid, 16) == 0 &&
           memcmp(info->driver_uuid, c->sh->ext_driver_uuid, 16) == 0;
}

static void ext_release(Child *c, uint32_t b) {
    KlyRhi *rhi = kly_runtime_rhi(c->rt);
    if (c->ext[b].id) {
        kly_runtime_forget_render_target(c->rt, c->ext[b]);
        kly_rhi_texture_destroy(rhi, c->ext[b]);
    }
    kly_rhi_external_close(&c->ext_mem[b]);
    c->ext[b] = (KlyTexture){ 0 };
}

/* A frame into exported buffer b (recreated at a new size); false: fall
 * back to pixels this time. */
static bool ext_frame(Child *c, uint32_t b, uint32_t w, uint32_t h) {
    EdPlayShared *sh = c->sh;
    KlyRhi *rhi = kly_runtime_rhi(c->rt);
    if (!c->ext[b].id || c->ext_w[b] != w || c->ext_h[b] != h) {
        ext_release(c, b);
        c->ext[b] = kly_rhi_texture_create_exportable(rhi, &(KlyTextureDesc){ .format = ED_PLAY_EXT_FORMAT, .width = w, .height = h,
                                                                                 .usage = ED_PLAY_EXT_USAGE, .name = "play frame" },
                                                      &c->ext_mem[b]);
        if (!c->ext[b].id) return false;
        c->ext_w[b] = w;
        c->ext_h[b] = h;
        /* the handle stays open here: the editor duplicates it */
        sh->ext[b].handle = c->ext_mem[b].handle;
        sh->ext[b].size = c->ext_mem[b].size;
        sh->ext[b].memory_type = c->ext_mem[b].memory_type;
        sh->ext[b].width = w;
        sh->ext[b].height = h;
        atomic_fetch_add(&sh->ext[b].generation, 1);
    }
    return kly_runtime_render_to_texture(c->rt, c->ext[b], true);
}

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

/* Unsaved terrain tiles (.kterr bytes in the snapshot's binary part). */
static uint32_t install_terrain(Child *c, const KlyKdlDoc *doc) {
    const uint8_t *blob = (const uint8_t *)c->sh + c->sh->blob_offset;
    uint32_t n = 0;
    kly_kdl_foreach_child(&doc->root, node) {
        if (strcmp(node->name, "terrain") != 0) continue;
        KlyWorld *w = kly_runtime_world(c->rt, kly_kdl_as_str(kly_kdl_get_arg(node, 0), ""));
        KlyTerrain *t = w ? kly_runtime_terrain(c->rt, w) : NULL;
        uint64_t off = (uint64_t)kly_kdl_as_int(kly_kdl_get_prop(node, "offset"), 0);
        uint64_t size = (uint64_t)kly_kdl_as_int(kly_kdl_get_prop(node, "size"), 0);
        if (!t || off + size > c->sh->blob_size) {
            kly_log_warn("play: terrain tile for a world without terrain (or out of range) skipped");
            continue;
        }
        KlyTerrainTileData d;
        KlyStrBuf err = { 0 };
        if (kly_kterr_decode(blob + off, (size_t)size, &d, &err)) {
            KlyTerrainColumn col = d.column;
            if (kly_terrain_tile_adopt(t, &d)) {
                kly_terrain_load_columns(t, &col, 1); /* pins it: streaming keeps this version */
                n++;
            }
            kly_terrain_tile_data_free(&d);
        } else {
            kly_log_warn("play: bad terrain tile in the snapshot: %s", kly_sb_cstr(&err));
        }
        kly_sb_free(&err);
    }
    return n;
}

/* Creates the runtime on the snapshot's project and installs the zones. */
static bool start_runtime(Child *c, KlyStr text) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (!kly_kdl_parse(&doc, text)) {
        kly_log_error("play: snapshot: %s", doc.error);
        kly_kdl_free(&doc);
        return false;
    }
    const KlyKdlNode *h = kly_kdl_child(&doc.root, "snapshot");
    snprintf(c->root, sizeof c->root, "%s", h ? kly_kdl_as_str(kly_kdl_get_prop(h, "root"), "") : "");
    /* Game modules are built from the project's sources and hot-reloaded by
     * the runtime, with the engine headers the editor resolved (and built
     * them with before starting this process, so this build is a cache
     * hit). */
    const char *rec = h ? kly_kdl_as_str(kly_kdl_get_prop(h, "record"), NULL) : NULL;
    const char *rep = h ? kly_kdl_as_str(kly_kdl_get_prop(h, "replay"), NULL) : NULL;
    if (rec || rep) snprintf(c->record_path, sizeof c->record_path, "%s", rec ? rec : rep);
    c->recording = rec != NULL;
    c->replaying = rep != NULL;
    char include_dir[700] = { 0 };
    snprintf(include_dir, sizeof include_dir, "%s", h ? kly_kdl_as_str(kly_kdl_get_prop(h, "engine_include"), "") : "");
    /* the player's settings: the editor's per-project file (an older
     * snapshot without one plays with none, as before) */
    char settings[700] = { 0 };
    snprintf(settings, sizeof settings, "%s", h ? kly_kdl_as_str(kly_kdl_get_prop(h, "settings"), "") : "");
    /* and the game's defaults as the editor holds them (unsaved edits play) */
    const KlyKdlNode *sd = kly_kdl_child(&doc.root, "settings_default");
    const char *defaults = sd ? kly_kdl_as_str(kly_kdl_get_arg(sd, 0), NULL) : NULL;
    atomic_store(&c->sh->stage, ED_STAGE_RUNTIME);
    uint64_t t0 = kly_time_ns(); // determinism: startup timing for the log (presentation only)
    const char *no_audio = getenv("KLY_NO_AUDIO");
    bool audio = !(no_audio && no_audio[0] == '1');
    c->rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = c->root, .renderer = true, .settings_path = settings,
                                                  .build_modules = true, .hot_reload = true, .ui = true, .audio = audio,
                                                  .engine_include = include_dir[0] ? include_dir : NULL,
                                                  .settings_default_text = defaults });
    if (!c->rt) {
        kly_log_error("play: cannot start the runtime on %s", c->root);
        kly_kdl_free(&doc);
        return false;
    }
    kly_log_info("play: runtime ready in %.0f ms", (double)(kly_time_ns() - t0) / 1e6); // determinism: log only
    KlyAudio *mix = kly_runtime_audio(c->rt);
    if (mix)
        c->audio = kly_platform_audio_open(NULL, kly_audio_sample_rate(mix), kly_audio_channels(mix),
                                           kly_audio_device_callback, mix);
    atomic_store(&c->sh->stage, ED_STAGE_WORLD);
    c->ecs = kly_runtime_ecs(c->rt);
    ed_register_types(c->ecs); /* template components the zones may hold */
    uint32_t tiles = install_terrain(c, &doc);
    KlyProject *p = kly_runtime_project(c->rt);
    uint32_t zones = 0;
    kly_kdl_foreach_child(&doc.root, n) {
        if (strcmp(n->name, "zone") != 0) continue;
        const char *fq = kly_kdl_as_str(kly_kdl_get_arg(n, 0), "");
        KlyWorld *w = NULL;
        KlyZoneKey z = kly_project_zone_find(p, kly_str(fq), &w);
        if (!z) {
            kly_log_warn("play: zone %s is not in the saved world file", fq);
            continue;
        }
        kly_runtime_zone_override(c->rt, z, kly_kdl_as_str(kly_kdl_get_arg(n, 1), ""));
        zones++;
    }
    /* Play from here: the zone the editor had active */
    const char *start = h ? kly_kdl_as_str(kly_kdl_get_prop(h, "start"), NULL) : NULL;
    KlyZoneKey sz = start ? kly_project_zone_find(p, kly_str(start), NULL) : 0;
    if (start && !sz) kly_log_warn("play: start zone %s is not in the saved world file", start);
    kly_kdl_free(&doc);
    KlyModuleHost *mh = kly_runtime_modules(c->rt);
    uint32_t listed = kly_project_module_count(p);
    bool scripts = mh && kly_module_host_find(mh, KLY_SCRIPTS_MODULE);
    for (uint32_t i = 0; i < listed; i++) scripts &= strcmp(kly_project_module(p, i), KLY_SCRIPTS_MODULE) != 0;
    for (uint32_t i = 0; mh && i < listed + scripts; i++) {
        const char *name = i < listed ? kly_project_module(p, i) : KLY_SCRIPTS_MODULE;
        char msg[256];
        if (kly_module_host_find(mh, name)) snprintf(msg, sizeof msg, "%s loaded", name);
        else snprintf(msg, sizeof msg, "%s is not running (see the log)", name);
        ed_ring_send(&c->sh->to_editor, ED_MSG_RELOAD, msg, (uint32_t)strlen(msg) + 1);
    }
    if (sz) kly_project_set_start_zone(p, sz);
    kly_runtime_new_game(c->rt);
    kly_log_info("play: %u zone(s) and %u terrain tile(s) from the editor, %u entities", zones, tiles,
                 kly_entity_count(c->ecs));
    /* from the first tick, as klyto-player --record / --replay --verify */
    char msg[800];
    if (c->recording) {
        c->recording = kly_runtime_record_start(c->rt, c->record_path, KLY_DIGEST_ALL);
        snprintf(msg, sizeof msg, c->recording ? "Recording (saved when the session stops)" : "Recording could not start (see the log)");
        ed_ring_send(&c->sh->to_editor, ED_MSG_REPLAY, msg, (uint32_t)strlen(msg) + 1);
    } else if (c->replaying) {
        c->replaying = kly_runtime_replay_start(c->rt, c->record_path, true);
        snprintf(msg, sizeof msg, c->replaying ? "Replaying the last recording" : "Replay could not start (see the log)");
        ed_ring_send(&c->sh->to_editor, ED_MSG_REPLAY, msg, (uint32_t)strlen(msg) + 1);
    }
    return true;
}

/* A replay's outcome, once: its end, or the first divergence. */
static void replay_report(Child *c) {
    if (!c->replaying || c->replay_reported) return;
    KlyReplayResult r;
    kly_runtime_replay_result(c->rt, &r);
    bool done = kly_runtime_replay_finished(c->rt);
    if (!r.diverged && !done) return;
    char msg[400];
    if (r.diverged)
        snprintf(msg, sizeof msg, "Replay diverged at tick %llu: %s of entity %016llx (expected %016llx, got %016llx)",
                 (unsigned long long)r.tick, r.component, (unsigned long long)r.guid, (unsigned long long)r.expected,
                 (unsigned long long)r.actual);
    else snprintf(msg, sizeof msg, "Replay verified: %llu ticks match the recording", (unsigned long long)r.verified);
    kly_log_info("play: %s", msg);
    ed_ring_send(&c->sh->to_editor, ED_MSG_REPLAY, msg, (uint32_t)strlen(msg) + 1);
    c->replay_reported = true;
    if (done) c->paused = true; /* the recording ends here: hold the last frame */
}

/* "@terrain <world> <x> <z>": the terrain height at a world position, as
 * the game sees it (live inspection of terrain edits). */
static void terrain_query(Child *c, const char *q, KlyStrBuf *out) {
    char world[64];
    double x, z;
    if (sscanf(q, "@terrain %63s %lf %lf", world, &x, &z) != 3) {
        kly_sb_append_c(out, "(bad terrain query)");
        return;
    }
    KlyWorld *w = kly_runtime_world(c->rt, world);
    KlyTerrain *t = w ? kly_runtime_terrain(c->rt, w) : NULL;
    float h;
    if (t && kly_terrain_height_at(t, x, z, &h)) kly_sb_appendf(out, "height %.4f", (double)h);
    else kly_sb_append_c(out, "(no terrain)");
}

/* "@ui": the game UI's HUD as the player shows it, one line per node in
 * depth-first order: depth, kind, id, displayed text and rect ("1 text
 * #health \"Health 100\" 24 24 80 16"). */
static void ui_query(Child *c, KlyStrBuf *out) {
    KlyGuiCtx *g = kly_runtime_gui(c->rt);
    KlyEntity hud = kly_runtime_ui_hud(c->rt);
    if (!g || !hud) {
        kly_sb_append_c(out, g ? "(no hud)" : "(no ui)");
        return;
    }
    KlyVec(KlyEntity) stack = { 0 };
    KlyVec(uint32_t) depth = { 0 };
    kly_vec_push(&stack, hud);
    kly_vec_push(&depth, 0u);
    while (stack.len) {
        KlyEntity e = stack.data[--stack.len];
        uint32_t d = depth.data[--depth.len];
        const char *id = kly_gui_id(g, e), *text = kly_gui_text(g, e);
        KlyGuiRect r = kly_gui_rect(g, e);
        kly_sb_appendf(out, "%u %s #%s \"%s\" %.0f %.0f %.0f %.0f\n", d, kly_gui_kind_name(kly_gui_node_kind(g, e)),
                       id ? id : "", text ? text : "", (double)r.x, (double)r.y, (double)r.w, (double)r.h);
        for (uint32_t i = kly_gui_child_count(g, e); i-- > 0;) {
            kly_vec_push(&stack, kly_gui_child(g, e, i));
            kly_vec_push(&depth, d + 1);
        }
    }
    kly_vec_free(&stack);
    kly_vec_free(&depth);
}

typedef struct ChildIds {
    KlyVec(KlyId) ids;
} ChildIds;
static void child_collect(KlyId id, void *user) { kly_vec_push(&((ChildIds *)user)->ids, id); }

static void answer_read(Child *c, const uint8_t *buf) {
    uint64_t guid;
    memcpy(&guid, buf, 8);
    const char *comp = (const char *)buf + 8;
    bool terrain = strncmp(comp, "@terrain ", 9) == 0, ui = strcmp(comp, "@ui") == 0;
    bool env = strncmp(comp, "@environment ", 13) == 0;
    bool settings = strcmp(comp, "@settings") == 0;
    bool comps = strcmp(comp, "@components") == 0;
    terrain |= env | settings; /* not an entity's either */
    KlyEntity e = terrain || ui ? 0 : kly_entity_by_guid(c->ecs, guid);
    KlyId id = terrain || ui ? 0 : kly_component_lookup(c->ecs, comp);
    const void *v = e && id ? kly_get_id(c->ecs, e, id) : NULL;
    KlyStrBuf text = { 0 };
    KlyEnvironmentDesc ed;
    if (comps) {
        /* the entity's components, a name a line (the Inspector's live view) */
        KlyEntity ce = kly_entity_by_guid(c->ecs, guid);
        if (ce) {
            ChildIds ids = { 0 };
            kly_entity_each_id(c->ecs, ce, child_collect, &ids);
            kly_vec_foreach(KlyId, idp, &ids.ids) {
                if (kly_id_is_pair(*idp) || *idp == KLY_ID(KlyGuid) || *idp == KLY_ID(KlyName)) continue;
                const KlyTypeDesc *t = kly_component_type(c->ecs, *idp);
                if (t && t->name) kly_sb_appendf(&text, "%s\n", t->name);
            }
            kly_vec_free(&ids.ids);
        } else {
            kly_sb_append_c(&text, "(missing)");
        }
    } else if (settings) {
        /* the player's settings as the game holds them (settings.user's text) */
        KlySettings *st = kly_runtime_settings(c->rt);
        if (st) kly_settings_write_kdl(st, &text);
        else kly_sb_append_c(&text, "(missing)");
    } else if (env) {
        if (kly_runtime_world_environment(c->rt, comp + 13, &ed)) {
            KlyKdlDoc doc;
            kly_kdl_init(&doc);
            kly_environment_write(&ed, &doc, NULL);
            kly_kdl_write(&doc.root, &text);
            kly_kdl_free(&doc);
        } else {
            kly_sb_append_c(&text, "(missing)");
        }
    } else if (terrain) {
        terrain_query(c, comp, &text);
    } else if (ui) {
        ui_query(c, &text);
    } else if (v) {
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

static void apply_settings(Child *c, const char *fields);

/* Field edits, between ticks (commands() runs before the tick): fields as
 * children ("pos 1.0 2.0 3.0", ED_MSG_WRITE) or a whole node with them as
 * properties and children (ED_MSG_WRITE_NODE). */
static void apply_write(Child *c, const uint8_t *buf, bool node) {
    uint64_t guid;
    memcpy(&guid, buf, 8);
    const char *comp = (const char *)buf + 8;
    const char *fields = comp + strlen(comp) + 1;
    if (!node && strcmp(comp, "@settings") == 0) {
        apply_settings(c, fields);
        return;
    }
    /* a debug edit: applied now and, when recording, kept for the replay */
    KlyStrBuf text = { 0 };
    if (node) kly_sb_append_c(&text, fields);
    else kly_sb_appendf(&text, "c { %s }", fields);
    if (!kly_runtime_debug_edit(c->rt, KLY_DEBUG_EDIT_SET, guid, comp, kly_sb_cstr(&text)) && !c->replaying)
        kly_log_info("play: could not edit %s of %016llx", comp, (unsigned long long)guid);
    kly_sb_free(&text);
}

/* Player settings changed from the editor ("@settings", ED_MSG_WRITE: one
 * `key value` line each, as settings.user writes them), as the options
 * screen would; the runtime saves them at the next frame boundary. */
static void apply_settings(Child *c, const char *fields) {
    KlySettings *st = kly_runtime_settings(c->rt);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (st && kly_kdl_parse(&doc, kly_str(fields))) {
        kly_kdl_foreach_child(&doc.root, n) {
            const KlyKdlValue *v = kly_kdl_get_arg(n, 0);
            int32_t i = kly_settings_find(st, n->name);
            KlySettingInfo info;
            bool ok = v && i >= 0 && kly_settings_info(st, (uint32_t)i, &info);
            if (ok && info.type == KLY_SETTING_ENUM) ok = kly_setting_set_enum(st, n->name, kly_kdl_as_str(v, ""));
            else if (ok && info.type == KLY_SETTING_BOOL) ok = kly_setting_set_bool(st, n->name, kly_kdl_as_bool(v, false));
            else if (ok) ok = kly_setting_set(st, n->name, kly_kdl_as_float(v, 0));
            if (!ok) kly_log_warn("play: setting %s not changed", n->name);
        }
    } else {
        kly_log_warn("play: bad settings edit: %s", doc.error);
    }
    kly_kdl_free(&doc);
}

/* A component added to (or removed from) an entity in the editor while the
 * game runs (between ticks): added with the editor's fields over its
 * defaults, or set to them if the game's entity has it already. */
static void apply_add(Child *c, const uint8_t *buf, bool add) {
    uint64_t guid;
    memcpy(&guid, buf, 8);
    const char *comp = (const char *)buf + 8;
    const char *fields = comp + strlen(comp) + 1;
    KlyEntity e = kly_entity_by_guid(c->ecs, guid);
    KlyId id = kly_component_lookup(c->ecs, comp);
    if (!e || !id) {
        kly_log_warn("play: cannot %s %s: %s", add ? "add" : "remove", comp, e ? "the game has no such component" : "no such entity in the game");
        return;
    }
    /* debug edits, recorded like field edits */
    if (!kly_runtime_debug_edit(c->rt, add ? KLY_DEBUG_EDIT_ADD : KLY_DEBUG_EDIT_REMOVE, guid, comp, fields)) {
        if (!c->replaying) kly_log_warn("play: could not %s %s", add ? "add" : "remove", comp);
        return;
    }
    kly_log_info("play: %s %s (edited in the editor)", add ? "added" : "removed", comp);
}

/* A world's environment edited in the editor (presentation only). */
static void apply_environment(Child *c, const uint8_t *buf) {
    const char *world = (const char *)buf;
    const char *text = world + strlen(world) + 1;
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (!text[0] || kly_kdl_parse(&doc, kly_str(text))) {
        const KlyKdlNode *env = text[0] ? kly_kdl_child(&doc.root, "environment") : NULL;
        if (kly_runtime_set_world_environment(c->rt, world, env))
            kly_log_info("play: took the edited environment of %s", world);
    } else {
        kly_log_warn("play: bad environment edit: %s", doc.error);
    }
    kly_kdl_free(&doc);
}

static void apply_water(Child *c, const uint8_t *buf) {
    const char *world = (const char *)buf;
    const char *text = world + strlen(world) + 1;
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (!text[0] || kly_kdl_parse(&doc, kly_str(text))) {
        if (kly_runtime_set_world_water(c->rt, world, kly_kdl_child(&doc.root, "wind"), kly_kdl_child(&doc.root, "ocean")))
            kly_log_info("play: took the edited wind and ocean of %s", world);
    } else {
        kly_log_warn("play: bad water edit: %s", doc.error);
    }
    kly_kdl_free(&doc);
}

/* Debug crash, the way gameplay code would crash: a fatal signal (a null
 * write would be caught by UBSan first in sanitizer builds). */
volatile uintptr_t ed_play_crash_address;
static void debug_crash(void) {
    kly_log_error("play: crashing on request (debug)");
#if defined(_WIN32)
    *(volatile int *)ed_play_crash_address = 42;
#else
    raise(SIGSEGV);
#endif
}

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
            kly_runtime_feed_event(c->rt, &ev);
            break;
        }
        case ED_MSG_READ: answer_read(c, buf); break;
        case ED_MSG_WRITE: apply_write(c, buf, false); break;
        case ED_MSG_WRITE_NODE: apply_write(c, buf, true); break;
        case ED_MSG_ENVIRONMENT: apply_environment(c, buf); break;
        case ED_MSG_ADD_COMPONENT: apply_add(c, buf, true); break;
        case ED_MSG_REMOVE_COMPONENT: apply_add(c, buf, false); break;
        case ED_MSG_WATER: apply_water(c, buf); break;
        case ED_MSG_CRASH: debug_crash(); break;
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
    atomic_store(&sh->stage, ED_STAGE_ATTACHED);
    ed_crash_handlers_install(sh->crash, ED_CRASH_TEXT, &sh->state);
    kly_log_set_stderr(false);
    int sink = kly_log_add_sink(log_sink, NULL);
    Child c = { .sh = sh, .ext_mem = { { -1, 0, 0 }, { -1, 0, 0 } } };
    KlyStr snap = { (const char *)sh + sh->snapshot_offset, (size_t)sh->snapshot_size };
    if (!start_runtime(&c, snap)) {
        atomic_store(&sh->state, ED_CHILD_EXITED);
        kly_log_remove_sink(sink);
        g_sh = NULL;
        ed_shm_close(shm);
        return 1;
    }
    c.zero_copy = zero_copy_possible(&c);
    sh->child_pid = ed_self_pid();
    if (c.zero_copy) kly_log_info("play: frames through shared textures (zero-copy)");
    ed_ring_send(&sh->to_editor, ED_MSG_READY, NULL, 0);
    atomic_store(&sh->stage, ED_STAGE_RUNNING);
    atomic_store(&sh->state, ED_CHILD_RUNNING);
    uint32_t back = 1;
    uint64_t idle = 0;
    uint32_t shader_errors = 0; /* background compile failures passed on */
    const float tick_s = kly_runtime_dt(c.rt);
    while (!c.stop) {
        /* Slang errors of the child's background compiles: badges in the editor */
        for (; shader_errors < kly_runtime_shader_error_count(c.rt); shader_errors++) {
            uint64_t graph = 0;
            const KlyGraphDiagList *dl = kly_runtime_shader_error(c.rt, shader_errors, &graph);
            uint32_t n = dl ? KLY_MIN(dl->len, 256u) : 0;
            size_t bytes = 12 + (size_t)n * sizeof(KlyGraphDiag);
            uint8_t *msg = kly_alloc(bytes);
            memcpy(msg, &graph, 8);
            memcpy(msg + 8, &n, 4);
            if (n) memcpy(msg + 12, dl->data, (size_t)n * sizeof(KlyGraphDiag));
            ed_ring_send(&sh->to_editor, ED_MSG_SHADER_DIAGS, msg, (uint32_t)bytes);
            kly_free(msg);
        }
        uint64_t t0 = kly_time_ns(); // determinism: frame pacing and profiler only
        commands(&c);
        if (!atomic_load(&sh->editor_alive)) break;
        atomic_store(&sh->state, c.paused ? ED_CHILD_PAUSED : ED_CHILD_RUNNING);
        float tick_ms = 0;
        if (!c.paused || c.steps) {
            if (c.steps) c.steps--;
            uint64_t tt = kly_time_ns(); // determinism: profiler sample (presentation only)
            kly_runtime_tick(c.rt);
            kly_runtime_frame_boundary(c.rt);
            tick_ms = (float)((double)(kly_time_ns() - tt) / 1e6); // determinism: profiler sample
            atomic_store(&sh->ticks, kly_runtime_tick_index(c.rt));
            replay_report(&c);
        }
        uint32_t w = KLY_CLAMP(atomic_load(&sh->want_w), 16u, ED_PLAY_MAX_W);
        uint32_t h = KLY_CLAMP(atomic_load(&sh->want_h), 16u, ED_PLAY_MAX_H);
        /* the game UI (HUD, options screen) at the viewport's size, as
         * kly_runtime_frame does in klyto-player; its files hot-reload */
        kly_runtime_ui_update(c.rt, tick_s, w, h);
        /* Zero-copy into an exported texture the editor imports, else a CPU
         * readback into shared memory. Never into the buffer the editor is
         * copying (ext_reading). */
        bool shared = c.zero_copy && !atomic_load(&sh->ext_failed);
        if (shared && atomic_load(&sh->ext_reading) == back + 1) {
            /* the editor holds it: next time */
        } else if (shared && ext_frame(&c, back, w, h)) {
            sh->frame_w[back] = w;
            sh->frame_h[back] = h;
            atomic_store(&sh->frame_ext, 1);
            atomic_store(&sh->frame_front, back);
            atomic_fetch_add(&sh->frame_seq, 1);
            back ^= 1;
        } else if (kly_runtime_render_offscreen(c.rt, w, h, ed_play_frame(sh, back))) {
            sh->frame_w[back] = w;
            sh->frame_h[back] = h;
            atomic_store(&sh->frame_ext, 0);
            atomic_store(&sh->frame_front, back);
            atomic_fetch_add(&sh->frame_seq, 1);
            back ^= 1;
        }
        float frame_ms = (float)((double)(kly_time_ns() - t0) / 1e6); // determinism: profiler sample
        uint64_t ticks = kly_runtime_tick_index(c.rt);
        if (ticks % 15 == 0 || c.paused) {
            EdProfileSample ps = { ticks, tick_ms, frame_ms, kly_entity_count(c.ecs), 0 };
            if (!c.paused || (idle++ % 30) == 0) ed_ring_send(&sh->to_editor, ED_MSG_PROFILE, &ps, sizeof ps);
        }
        atomic_fetch_add(&sh->heartbeat, 1);
        float budget = tick_s * 1000.0f;
        if (frame_ms < budget) kly_thread_sleep_ms((uint32_t)(budget - frame_ms));
    }
    kly_log_info("play: stopping after %llu ticks", (unsigned long long)kly_runtime_tick_index(c.rt));
    if (c.recording) {
        bool saved = kly_runtime_record_stop(c.rt);
        char msg[800];
        if (saved) snprintf(msg, sizeof msg, "Recorded %llu ticks: Replay plays them again", (unsigned long long)kly_runtime_tick_index(c.rt));
        else snprintf(msg, sizeof msg, "The recording could not be saved");
        kly_log_info("play: %s", msg);
        ed_ring_send(&sh->to_editor, ED_MSG_REPLAY, msg, (uint32_t)strlen(msg) + 1);
    }
    if (c.replaying) {
        replay_report(&c);
        kly_runtime_replay_stop(c.rt);
    }
    if (kly_runtime_rhi(c.rt)) kly_rhi_wait_idle(kly_runtime_rhi(c.rt));
    for (uint32_t b = 0; b < 2; b++) ext_release(&c, b);
    kly_platform_audio_close(c.audio); /* before the mixer goes */
    kly_runtime_destroy(c.rt);
    atomic_store(&sh->state, ED_CHILD_EXITED);
    kly_log_remove_sink(sink);
    g_sh = NULL;
    ed_shm_close(shm);
    return 0;
}
