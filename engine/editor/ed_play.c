/* Klytotech editor — play mode, editor side (kly/editor_play.h).
 *
 * Writes the snapshot, starts the child, pumps the message ring every
 * frame, shows the child's frames in the viewport, forwards input while
 * the viewport is hovered, and turns a dead child into a crash report with
 * Restart. Nothing the child does can change editor state: the only data
 * coming back are log lines, profiler samples and field values. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "ed_ipc.h"
#include "kly/ecs.h"
#include "kly/editor_play.h"
#include "kly/log.h"
#include "kly/thread.h"
#include "kly/world.h"

#include <float.h>
#include <stdio.h>

typedef struct FieldValue {
    uint64_t guid;
    char comp[64];
    char *text;
} FieldValue;

struct EdPlay {
    KlyEditor *ed;
    KlyPlayState state;
    EdShm *shm;
    EdPlayShared *sh;
    EdProc *proc;
    char shm_name[96];
    uint64_t frames_seen, last_seq;
    uint64_t ticks;
    EdProfileSample prof[120];
    uint32_t prof_count;
    KlyStrBuf crash;
    KlyVec(FieldValue) values;
    bool forward_input;
    uint32_t session;
    int exit_code;
};

const char *kly_play_state_name(KlyPlayState s) {
    static const char *n[] = { "Stopped", "Starting", "Running", "Paused", "Crashed" };
    return s <= KLY_PLAY_CRASHED ? n[s] : "?";
}

/* ---- snapshot ---- */

static void snapshot(KlyEditor *ed, KlyStrBuf *out) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *h = kly_kdl_add(&doc, &doc.root, "snapshot");
    kly_kdl_prop(&doc, h, "version", kly_kdl_int(1));
    kly_kdl_prop(&doc, h, "root", kly_kdl_str(&doc, ed->root));
    kly_kdl_prop(&doc, h, "world", kly_kdl_str(&doc, kly_world_key(ed->zones.world)));
    KlyKdlNode *a = kly_kdl_add(&doc, &doc.root, "active");
    kly_kdl_arg(&doc, a, kly_kdl_int(ed->zones.anchor.x));
    kly_kdl_arg(&doc, a, kly_kdl_int(ed->zones.anchor.y));
    kly_kdl_arg(&doc, a, kly_kdl_int(ed->zones.anchor.z));
    KlyKdlNode *cam = kly_kdl_add(&doc, &doc.root, "camera");
    kly_kdl_arg(&doc, cam, kly_kdl_float(ed->vp.cam.pos.x));
    kly_kdl_arg(&doc, cam, kly_kdl_float(ed->vp.cam.pos.y));
    kly_kdl_arg(&doc, cam, kly_kdl_float(ed->vp.cam.pos.z));
    kly_kdl_prop(&doc, cam, "yaw", kly_kdl_float(ed->vp.cam.yaw));
    kly_kdl_prop(&doc, cam, "pitch", kly_kdl_float(ed->vp.cam.pitch));
    kly_kdl_prop(&doc, cam, "fov", kly_kdl_float(ed->vp.cam.fov_y));
    KlyStrBuf t = { 0 };
    kly_project_write_kproj(ed->project, &t);
    kly_kdl_arg(&doc, kly_kdl_add(&doc, &doc.root, "kproj"), kly_kdl_str(&doc, kly_sb_cstr(&t)));
    for (uint32_t i = 0; i < kly_project_world_count(ed->project); i++) {
        KlyWorld *w = kly_project_world_at(ed->project, i);
        kly_sb_clear(&t);
        kly_world_write_kworld(w, &t);
        KlyKdlNode *n = kly_kdl_add(&doc, &doc.root, "kworld");
        kly_kdl_arg(&doc, n, kly_kdl_str(&doc, kly_world_key(w)));
        kly_kdl_arg(&doc, n, kly_kdl_str(&doc, kly_sb_cstr(&t)));
    }
    kly_sb_clear(&t);
    kly_project_write_links(ed->project, &t);
    kly_kdl_arg(&doc, kly_kdl_add(&doc, &doc.root, "klinks"), kly_kdl_str(&doc, kly_sb_cstr(&t)));
    /* Loaded zones as they are now (unsaved edits included). */
    kly_vec_foreach(EdResident, r, &ed->zones.resident) {
        if (!r->loaded) continue;
        KlyWorld *w = NULL;
        if (!kly_project_zone_resolve(ed->project, r->key, &w) || !w) continue;
        kly_sb_clear(&t);
        if (!kly_zone_write(w, r->key, &t)) continue;
        char fq[KLY_ZONE_FQID_MAX];
        kly_world_zone_fqid(w, r->key, fq, sizeof fq);
        KlyKdlNode *n = kly_kdl_add(&doc, &doc.root, "zone");
        kly_kdl_arg(&doc, n, kly_kdl_str(&doc, fq));
        kly_kdl_arg(&doc, n, kly_kdl_str(&doc, kly_sb_cstr(&t)));
    }
    kly_sb_free(&t);
    kly_kdl_write(&doc.root, out);
    kly_kdl_free(&doc);
}

/* ---- lifetime ---- */

EdPlay *ed_play_create(KlyEditor *ed) {
    EdPlay *p = KLY_NEW(EdPlay);
    p->ed = ed;
    return p;
}

static void values_clear(EdPlay *p) {
    kly_vec_foreach(FieldValue, v, &p->values) kly_free(v->text);
    kly_vec_clear(&p->values);
}

static void end_session(EdPlay *p) {
    if (p->proc) {
        int code;
        if (!ed_proc_wait(p->proc, 2000, &code)) ed_proc_kill(p->proc);
        ed_proc_free(p->proc);
        p->proc = NULL;
    }
    if (p->shm) ed_shm_close(p->shm);
    p->shm = NULL;
    p->sh = NULL;
}

void ed_play_destroy(EdPlay *p) {
    if (!p) return;
    if (p->sh) {
        ed_ring_send(&p->sh->to_child, ED_MSG_STOP, NULL, 0);
        atomic_store(&p->sh->editor_alive, 0);
    }
    end_session(p);
    values_clear(p);
    kly_vec_free(&p->values);
    kly_sb_free(&p->crash);
    kly_free(p);
}

bool ed_play_running(const KlyEditor *ed) {
    return ed->play && (ed->play->state == KLY_PLAY_STARTING || ed->play->state == KLY_PLAY_RUNNING ||
                        ed->play->state == KLY_PLAY_PAUSED);
}

KlyPlayState kly_editor_play_state(const KlyEditor *ed) { return ed->play ? ed->play->state : KLY_PLAY_STOPPED; }
uint64_t kly_editor_play_ticks(const KlyEditor *ed) { return ed->play ? ed->play->ticks : 0; }
uint64_t kly_editor_play_frames(const KlyEditor *ed) { return ed->play ? ed->play->frames_seen : 0; }
const char *kly_editor_play_crash_report(const KlyEditor *ed) { return ed->play ? kly_sb_cstr(&ed->play->crash) : ""; }

bool kly_editor_play_start(KlyEditor *ed) {
    EdPlay *p = ed->play;
    if (!p || !ed->project || ed_play_running(ed)) return false;
    end_session(p);
    kly_sb_clear(&p->crash);
    values_clear(p);
    p->frames_seen = p->last_seq = p->ticks = 0;
    p->prof_count = 0;
    /* The child's runtime reads the project and world files from disk, so
     * structural edits (new zones, edges, names) are saved first; zone
     * content, saved or not, travels in the snapshot. */
    kly_project_save(ed->project, ed->root);
    KlyStrBuf snap = { 0 };
    snapshot(ed, &snap);
    p->session++;
#if defined(_WIN32)
    snprintf(p->shm_name, sizeof p->shm_name, "Local\\klyto-play-%u-%u", ed_self_pid(), p->session);
#else
    snprintf(p->shm_name, sizeof p->shm_name, "/klyto-play-%u-%u", ed_self_pid(), p->session);
#endif
    p->shm = ed_shm_create(p->shm_name, ed_play_shared_size(snap.len + 1));
    if (!p->shm) {
        ed_toast(ed, "Play: could not create shared memory");
        kly_sb_free(&snap);
        return false;
    }
    EdPlayShared *sh = ed_shm_ptr(p->shm);
    sh->magic = ED_PLAY_MAGIC;
    sh->version = ED_PLAY_VERSION;
    sh->snapshot_offset = KLY_ALIGN_UP(sizeof(EdPlayShared), (size_t)64);
    sh->snapshot_size = snap.len;
    sh->frames_offset = sh->snapshot_offset + KLY_ALIGN_UP(snap.len + 1, (size_t)64);
    memcpy((uint8_t *)sh + sh->snapshot_offset, snap.data, snap.len);
    atomic_store(&sh->editor_alive, 1);
    atomic_store(&sh->want_w, ed->vp.w > 16 ? (uint32_t)ed->vp.w : 640);
    atomic_store(&sh->want_h, ed->vp.h > 16 ? (uint32_t)ed->vp.h : 360);
    p->sh = sh;
    kly_sb_free(&snap);
    /* The child: the host's play_child_exe and args, or this executable with
     * --play-child. The shared memory name goes in KLY_PLAY_SHM. */
    char exe[1024];
    if (ed->desc.play_child_exe) snprintf(exe, sizeof exe, "%s", ed->desc.play_child_exe);
    else if (!ed_self_exe(exe, sizeof exe)) exe[0] = 0;
    const char *argv[16];
    uint32_t n = 0;
    argv[n++] = exe;
    if (ed->play_args.len) {
        for (uint32_t i = 0; i < ed->play_args.len && n < 14; i++) argv[n++] = ed->play_args.data[i];
    } else {
        argv[n++] = "--play-child";
        argv[n++] = p->shm_name;
    }
    argv[n] = NULL;
    p->proc = exe[0] ? ed_proc_spawn(exe, argv, "KLY_PLAY_SHM", p->shm_name) : NULL;
    if (!p->proc) {
        ed_toast(ed, "Play: could not start %s", exe);
        end_session(p);
        return false;
    }
    p->state = KLY_PLAY_STARTING;
    ed_console_add(ed, KLY_LOG_INFO, "[play] session started");
    return true;
}

void kly_editor_play_stop(KlyEditor *ed) {
    EdPlay *p = ed->play;
    if (!p || !p->sh) return;
    if (ed_play_running(ed)) ed_ring_send(&p->sh->to_child, ED_MSG_STOP, NULL, 0);
    end_session(p);
    if (p->state != KLY_PLAY_CRASHED) p->state = KLY_PLAY_STOPPED;
    ed_console_add(ed, KLY_LOG_INFO, "[play] session stopped");
}

void kly_editor_play_pause(KlyEditor *ed, bool paused) {
    EdPlay *p = ed->play;
    if (p && p->sh && ed_play_running(ed)) ed_ring_send(&p->sh->to_child, paused ? ED_MSG_PAUSE : ED_MSG_RESUME, NULL, 0);
}

void kly_editor_play_step(KlyEditor *ed) {
    EdPlay *p = ed->play;
    if (p && p->sh && ed_play_running(ed)) ed_ring_send(&p->sh->to_child, ED_MSG_STEP, NULL, 0);
}

void kly_editor_play_debug_crash(KlyEditor *ed) {
    EdPlay *p = ed->play;
    if (p && p->sh && ed_play_running(ed)) ed_ring_send(&p->sh->to_child, ED_MSG_CRASH, NULL, 0);
}

static void send_guid_comp(EdPlay *p, uint16_t type, uint64_t guid, const char *comp, const char *extra) {
    uint8_t buf[4096];
    size_t cl = strlen(comp) + 1, el = extra ? strlen(extra) + 1 : 0;
    if (8 + cl + el > sizeof buf) return;
    memcpy(buf, &guid, 8);
    memcpy(buf + 8, comp, cl);
    if (extra) memcpy(buf + 8 + cl, extra, el);
    ed_ring_send(&p->sh->to_child, type, buf, (uint32_t)(8 + cl + el));
}

void kly_editor_play_request_component(KlyEditor *ed, uint64_t guid, const char *component) {
    EdPlay *p = ed->play;
    if (p && p->sh && ed_play_running(ed)) send_guid_comp(p, ED_MSG_READ, guid, component, NULL);
}

void kly_editor_play_write_fields(KlyEditor *ed, uint64_t guid, const char *component, const char *kdl_fields) {
    EdPlay *p = ed->play;
    if (p && p->sh && ed_play_running(ed)) send_guid_comp(p, ED_MSG_WRITE, guid, component, kdl_fields);
}

const char *kly_editor_play_component_text(const KlyEditor *ed, uint64_t guid, const char *component) {
    if (!ed->play) return NULL;
    kly_vec_foreach(FieldValue, v, &ed->play->values) if (v->guid == guid && strcmp(v->comp, component) == 0) return v->text;
    return NULL;
}

/* ---- per frame ---- */

static void last_log_lines(KlyEditor *ed, KlyStrBuf *out, uint32_t n) {
    uint32_t start = ed->log_count > n ? ed->log_count - n : 0;
    for (uint32_t i = start; i < ed->log_count; i++) {
        const EdLogLine *l = &ed->log[(ed->log_head + i) % ED_LOG_LINES];
        if (strncmp(l->text, "[play]", 6) == 0) kly_sb_appendf(out, "%s\n", l->text);
    }
}

static void pump(EdPlay *p) {
    KlyEditor *ed = p->ed;
    EdPlayShared *sh = p->sh;
    static uint8_t buf[64 * 1024];
    EdMsgHeader h;
    while (ed_ring_recv(&sh->to_editor, &h, buf, sizeof buf - 1)) {
        buf[h.size] = 0;
        switch (h.type) {
        case ED_MSG_LOG: {
            char line[300];
            snprintf(line, sizeof line, "[play] %s", (const char *)buf + 1);
            ed_console_add(ed, buf[0], line);
            break;
        }
        case ED_MSG_PROFILE:
            if (h.size == sizeof(EdProfileSample)) {
                if (p->prof_count == KLY_ARRAY_COUNT(p->prof)) {
                    memmove(p->prof, p->prof + 1, sizeof p->prof - sizeof p->prof[0]);
                    p->prof_count--;
                }
                memcpy(&p->prof[p->prof_count++], buf, sizeof(EdProfileSample));
            }
            break;
        case ED_MSG_VALUE: {
            uint64_t guid;
            memcpy(&guid, buf, 8);
            const char *comp = (const char *)buf + 8;
            const char *text = comp + strlen(comp) + 1;
            FieldValue *slot = NULL;
            kly_vec_foreach(FieldValue, v, &p->values) if (v->guid == guid && strcmp(v->comp, comp) == 0) slot = v;
            if (!slot) {
                slot = kly_vec_push_zero(&p->values);
                slot->guid = guid;
                snprintf(slot->comp, sizeof slot->comp, "%s", comp);
            }
            kly_free(slot->text);
            slot->text = kly_strdup(text);
            break;
        }
        case ED_MSG_RELOAD: ed_toast(ed, "Hot reload: %s", (const char *)buf); break;
        case ED_MSG_READY: ed_console_add(ed, KLY_LOG_INFO, "[play] child ready"); break;
        default: break;
        }
    }
    uint32_t cs = atomic_load(&sh->state);
    if (cs == ED_CHILD_RUNNING) p->state = KLY_PLAY_RUNNING;
    if (cs == ED_CHILD_PAUSED) p->state = KLY_PLAY_PAUSED;
    p->ticks = atomic_load(&sh->ticks);
    uint64_t seq = atomic_load(&sh->frame_seq);
    if (seq != p->last_seq) {
        p->frames_seen += seq - p->last_seq;
        p->last_seq = seq;
    }
}

void ed_play_update(KlyEditor *ed) {
    EdPlay *p = ed->play;
    if (!p || !p->sh || !p->proc) return;
    pump(p);
    /* Forward input while the play viewport has the mouse. */
    if (p->forward_input)
        kly_vec_foreach(KlyEvent, e, &ed->queued) {
            if (e->type >= KLY_EVENT_KEY_DOWN && e->type <= KLY_EVENT_MOUSE_WHEEL)
                ed_ring_send(&p->sh->to_child, ED_MSG_INPUT, e, sizeof *e);
        }
    int code = 0;
    if (ed_proc_poll(p->proc, &code)) {
        pump(p); /* last messages */
        bool crashed = atomic_load(&p->sh->state) == ED_CHILD_CRASHED || (p->state != KLY_PLAY_STOPPED && code != 0);
        p->exit_code = code;
        if (crashed) {
            kly_sb_clear(&p->crash);
            kly_sb_appendf(&p->crash, "The play session crashed (exit code %d). The editor is unaffected.\n\n", code);
            if (p->sh->crash[0]) kly_sb_append_c(&p->crash, p->sh->crash);
            else kly_sb_append_c(&p->crash, "(no stack trace captured)\n");
            kly_sb_append_c(&p->crash, "\nLast log lines:\n");
            last_log_lines(ed, &p->crash, 24);
            p->state = KLY_PLAY_CRASHED;
            ed_console_add(ed, KLY_LOG_ERROR, "[play] child crashed");
            snprintf(ed->message, sizeof ed->message, "%s", "The play session crashed. See the Play panel for the stack trace; Restart is there.");
            EdPanel *pp = ed_find_panel(ed, "Play");
            if (pp) {
                pp->open = true;
                pp->focus = 3;
            }
        } else {
            p->state = KLY_PLAY_STOPPED;
        }
        end_session(p);
    }
}

bool kly_editor_play_wait(KlyEditor *ed, bool (*pred)(const KlyEditor *ed), uint32_t timeout_ms) {
    for (uint32_t t = 0; t < timeout_ms; t += 5) {
        ed_play_update(ed);
        if (pred(ed)) return true;
        kly_thread_sleep_ms(5);
    }
    ed_play_update(ed);
    return pred(ed);
}

/* ---- viewport and panel ---- */

bool ed_play_viewport(KlyEditor *ed, float x, float y, float w, float h) {
    EdPlay *p = ed->play;
    if (!p || !p->sh) return false;
    EdPlayShared *sh = p->sh;
    atomic_store(&sh->want_w, (uint32_t)KLY_MIN(w, (float)ED_PLAY_MAX_W));
    atomic_store(&sh->want_h, (uint32_t)KLY_MIN(h, (float)ED_PLAY_MAX_H));
    ImDrawList *dl = igGetWindowDrawList();
    uint64_t seq = atomic_load(&sh->frame_seq);
    uint32_t front = atomic_load(&sh->frame_front) & 1;
    uint64_t tex = 0;
    if (seq) tex = ed_gpu_cpu_texture(ed->gpu, 0, ed_play_frame(sh, front), sh->frame_w[front], sh->frame_h[front], seq);
    if (tex) {
        ImTextureRef_c ref = { NULL, tex };
        igImage(ref, ed_v2(w, h), ed_v2(0, 0), ed_v2(1, 1));
    } else {
        igDummy(ed_v2(w, h));
        ImDrawList_AddRectFilled(dl, ed_v2(x, y), ed_v2(x + w, y + h), ed_rgba(0x101318ff), 0, 0);
        ImDrawList_AddText_Vec2(dl, ed_v2(x + 16, y + 16), ed_rgba(0xc0c6d0ff), "Starting play session...", NULL);
    }
    ed_kui_anchor("viewport.play");
    p->forward_input = igIsItemHovered(0);
    /* A play-mode frame around the viewport so it is never mistaken for editing. */
    const EdTheme *t = ed->light ? &ed->theme_light : &ed->theme_dark;
    ImDrawList_AddRect(dl, ed_v2(x + 1, y + 1), ed_v2(x + w - 1, y + h - 1), ed_rgba(t->colors[ED_COL_SUCCESS]), 0, 3.0f, 0);
    char label[96];
    snprintf(label, sizeof label, KUI_ICON_PLAY "  %s  tick %llu", kly_play_state_name(p->state), (unsigned long long)p->ticks);
    ImDrawList_AddText_Vec2(dl, ed_v2(x + 10, y + h - 24), ed_rgba(t->colors[ED_COL_SUCCESS]), label, NULL);
    return true;
}

void ed_play_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdPlay *p = ed->play;
    if (!p || !ed->project) return;
    bool running = ed_play_running(ed);
    kui_text("%s  %s", running ? KUI_ICON_PLAY : KUI_ICON_STOP, kly_play_state_name(p->state));
    ed_kui_anchor("play.state");
    igSameLine(0, 16);
    if (!running) {
        if (kui_button_primary(p->state == KLY_PLAY_CRASHED ? KUI_ICON_REDO " Restart" : KUI_ICON_PLAY " Play")) kly_editor_play_start(ed);
    } else {
        if (kui_button(KUI_ICON_STOP " Stop")) kly_editor_play_stop(ed);
        igSameLine(0, -1);
        if (kui_button(p->state == KLY_PLAY_PAUSED ? KUI_ICON_PLAY " Resume" : KUI_ICON_PAUSE " Pause"))
            kly_editor_play_pause(ed, p->state != KLY_PLAY_PAUSED);
        igSameLine(0, -1);
        if (kui_button(KUI_ICON_STEP " Step")) kly_editor_play_step(ed);
        igSameLine(0, -1);
        if (kui_button(KUI_ICON_BUG " Crash child")) kly_editor_play_debug_crash(ed);
        kui_tooltip("Debug: makes the play process crash, to check that the editor survives it");
    }
    if (p->state == KLY_PLAY_CRASHED) {
        igSeparator();
        kui_text_error(KUI_ICON_ERROR " Play session crashed");
        igBeginChild_Str("##crash", ed_v2(0, igGetTextLineHeight() * 12), ImGuiChildFlags_Borders, 0);
        if (ed->font_mono) igPushFont(ed->font_mono, 0.0f);
        igTextUnformatted(kly_sb_cstr(&p->crash), NULL);
        if (ed->font_mono) igPopFont();
        igEndChild();
        ed_kui_anchor("play.crash");
    }
    if (p->prof_count) {
        float ms[120];
        for (uint32_t i = 0; i < p->prof_count; i++) ms[i] = p->prof[i].tick_ms;
        EdProfileSample *last = &p->prof[p->prof_count - 1];
        kui_text_dim("tick %llu  %.3f ms/tick  %u entities  frame %.2f ms  frames %llu", (unsigned long long)last->tick,
                     (double)last->tick_ms, last->entities, (double)last->frame_ms, (unsigned long long)p->frames_seen);
        igPlotLines_FloatPtr("##prof", ms, (int)p->prof_count, 0, "tick ms", 0.0f, FLT_MAX, ed_v2(-1, 60), sizeof(float));
        ed_kui_anchor("play.profiler");
    }
    /* Live inspector: the selection's components as the child sees them. */
    if (running && ed->selected && kly_entity_alive(ed->ecs, ed->selected)) {
        uint64_t guid = kly_entity_guid(ed->ecs, ed->selected);
        if ((ed->frame_index % 10) == 0) kly_editor_play_request_component(ed, guid, "KlyTransform");
        const char *txt = kly_editor_play_component_text(ed, guid, "KlyTransform");
        kui_heading(KUI_ICON_EYE "  Live: KlyTransform");
        kui_text_mono("%s", txt ? txt : "(waiting)");
    }
}

/* ---- commands ---- */

static bool c_start(KlyEditor *ed, void *u) { (void)u; return kly_editor_play_start(ed); }
static bool c_stop(KlyEditor *ed, void *u) { (void)u; kly_editor_play_stop(ed); return true; }
static bool c_pause(KlyEditor *ed, void *u) {
    (void)u;
    kly_editor_play_pause(ed, kly_editor_play_state(ed) != KLY_PLAY_PAUSED);
    return true;
}
static bool c_step(KlyEditor *ed, void *u) { (void)u; kly_editor_play_step(ed); return true; }
static bool c_crash(KlyEditor *ed, void *u) { (void)u; kly_editor_play_debug_crash(ed); return true; }

int ed_imgui_key(int kly_key);
void ed_play_commands(KlyEditor *ed);
void ed_play_commands(KlyEditor *ed) {
    struct { const char *name, *label, *sc; EdCommandFn fn; int key; uint32_t mods; } cmds[] = {
        { "play.start", KUI_ICON_PLAY "  Play", "F5", c_start, KLY_KEY_F5, 0 },
        { "play.stop", KUI_ICON_STOP "  Stop", "Shift+F5", c_stop, KLY_KEY_F5, ImGuiMod_Shift },
        { "play.pause", KUI_ICON_PAUSE "  Pause / Resume", "F6", c_pause, KLY_KEY_F6, 0 },
        { "play.step", KUI_ICON_STEP "  Step", "F7", c_step, KLY_KEY_F7, 0 },
        { "play.debug_crash", KUI_ICON_BUG "  Crash Play Session (debug)", NULL, c_crash, 0, 0 },
    };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(cmds); i++) {
        EdCommand c = { 0 };
        snprintf(c.name, sizeof c.name, "%s", cmds[i].name);
        snprintf(c.label, sizeof c.label, "%s", cmds[i].label);
        snprintf(c.menu, sizeof c.menu, "Play");
        snprintf(c.shortcut, sizeof c.shortcut, "%s", cmds[i].sc ? cmds[i].sc : "");
        c.fn = cmds[i].fn;
        c.key = cmds[i].key ? ed_imgui_key(cmds[i].key) : 0;
        c.mods = cmds[i].mods;
        ed_register_command(ed, &c);
    }
}

bool kly_editor_self_exe(char *buf, size_t cap) { return ed_self_exe(buf, cap); }
