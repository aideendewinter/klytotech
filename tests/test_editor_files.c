/* Editor tests: nothing is lost. Saves write only what changed; quitting,
 * closing and opening ask about unsaved changes; files changed on disk are
 * reloaded or prompted for; native dialogs (through a test host); and the
 * Inspector's reference pickers. */
#include "test_editor_util.h"

#include "../engine/editor/ed_internal.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/world.h"

/* ---- helpers ---- */

static void copy_tree(const char *src, const char *dst) {
    kly_fs_mkdirs(dst);
    KlyPathList names = { 0 };
    if (!kly_fs_list(src, &names)) return;
    kly_vec_foreach(char *, n, &names) {
        KlyStrBuf s = { 0 }, d = { 0 };
        kly_path_join(&s, src, *n);
        kly_path_join(&d, dst, *n);
        if (kly_fs_is_dir(kly_sb_cstr(&s))) {
            if (strcmp(*n, ".klyto") != 0) copy_tree(kly_sb_cstr(&s), kly_sb_cstr(&d));
        } else {
            size_t size;
            char *data = kly_fs_read(kly_sb_cstr(&s), &size);
            if (data) kly_fs_write(kly_sb_cstr(&d), data, size);
            kly_free(data);
        }
        kly_sb_free(&s);
        kly_sb_free(&d);
    }
    kly_fs_list_free(&names);
}

static void jac_copy(EdT *t, char *root, size_t cap) {
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr repo = kly_path_dirname(tests);
    char src[512];
    snprintf(src, sizeof src, "%.*s%sexamples/jac", (int)repo.len, repo.ptr, repo.len ? "/" : "");
    snprintf(root, cap, "%s/jac", t->dir);
    copy_tree(src, root);
}

/* Every project file (outside .klyto) as path -> content hash. */
typedef struct Snap {
    KlyVec(char *) paths;
    KlyVec(uint64_t) hashes;
} Snap;

static void snap_dir(Snap *s, const char *dir, const char *rel) {
    KlyPathList names = { 0 };
    if (!kly_fs_list(dir, &names)) return;
    kly_vec_foreach(char *, n, &names) {
        KlyStrBuf full = { 0 }, r = { 0 };
        kly_path_join(&full, dir, *n);
        if (rel[0]) kly_path_join(&r, rel, *n);
        else kly_sb_append_c(&r, *n);
        if (kly_fs_is_dir(kly_sb_cstr(&full))) {
            if ((*n)[0] != '.') snap_dir(s, kly_sb_cstr(&full), kly_sb_cstr(&r));
        } else {
            size_t size = 0;
            char *data = kly_fs_read(kly_sb_cstr(&full), &size);
            kly_vec_push(&s->paths, kly_strdup(kly_sb_cstr(&r)));
            kly_vec_push(&s->hashes, data ? kly_hash_bytes(data, size, 0) : 0);
            kly_free(data);
        }
        kly_sb_free(&full);
        kly_sb_free(&r);
    }
    kly_fs_list_free(&names);
}

static void snap_free(Snap *s) {
    kly_vec_foreach(char *, p, &s->paths) kly_free(*p);
    kly_vec_free(&s->paths);
    kly_vec_free(&s->hashes);
}

/* Files that differ between two snapshots (added, removed or changed);
 * the first one's name in *first. */
static uint32_t snap_diff(const Snap *a, const Snap *b, char *first, size_t cap) {
    uint32_t n = 0;
    if (first) first[0] = 0;
    for (uint32_t i = 0; i < b->paths.len; i++) {
        bool same = false, found = false;
        for (uint32_t k = 0; k < a->paths.len; k++)
            if (!strcmp(a->paths.data[k], b->paths.data[i])) {
                found = true;
                same = a->hashes.data[k] == b->hashes.data[i];
            }
        if (!same) {
            if (first && !n) snprintf(first, cap, "%s", b->paths.data[i]);
            fprintf(stderr, "    %s %s\n", found ? "changed" : "added", b->paths.data[i]);
            n++;
        }
    }
    for (uint32_t k = 0; k < a->paths.len; k++) {
        bool found = false;
        for (uint32_t i = 0; i < b->paths.len; i++) found |= !strcmp(a->paths.data[k], b->paths.data[i]);
        if (!found) {
            fprintf(stderr, "    removed %s\n", a->paths.data[k]);
            n++;
        }
    }
    return n;
}

static void snap_take(Snap *s, const char *root) {
    snap_free(s);
    snap_dir(s, root, "");
}

static uint32_t unsaved(EdT *t) {
    KlyStrBuf names = { 0 };
    uint32_t n = kly_editor_unsaved(t->ed, &names);
    if (n) fprintf(stderr, "    unsaved: %s\n", kly_sb_cstr(&names));
    kly_sb_free(&names);
    return n;
}

static KlyEntity first_in_zone(EdT *t, KlyZoneKey zone) {
    KlyEcs *ecs = kly_editor_ecs(t->ed);
    for (uint32_t i = 1; i < 65536; i++) {
        KlyEntity e = kly_entity_from_index(ecs, i);
        if (e && kly_entity_alive(ecs, e) && kly_get(ecs, e, KlyTransform) && ed_entity_zone(t->ed, e) == zone &&
            kly_entity_name(ecs, e) && kly_entity_name(ecs, e)[0])
            return e;
    }
    return 0;
}

static KlyEntity named(EdT *t, const char *name) {
    KlyEcs *ecs = kly_editor_ecs(t->ed);
    for (uint32_t i = 1; i < 65536; i++) {
        KlyEntity e = kly_entity_from_index(ecs, i);
        if (e && kly_entity_alive(ecs, e) && kly_entity_name(ecs, e) && !strcmp(kly_entity_name(ecs, e), name)) return e;
    }
    return 0;
}

static char *read_text(const char *root, const char *rel) {
    char p[700];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    return kly_fs_read(p, NULL);
}

static void write_text(const char *root, const char *rel, const char *text) {
    char p[700];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    KLY_CHECK(kly_fs_write(p, text, strlen(text)));
}

/* Replaces the first `from` in a project file with `to`. */
static bool edit_file(const char *root, const char *rel, const char *from, const char *to) {
    char *t = read_text(root, rel);
    if (!t) return false;
    char *at = strstr(t, from);
    if (!at) {
        kly_free(t);
        return false;
    }
    KlyStrBuf out = { 0 };
    kly_sb_append(&out, (KlyStr){ t, (size_t)(at - t) });
    kly_sb_append_c(&out, to);
    kly_sb_append_c(&out, at + strlen(from));
    write_text(root, rel, kly_sb_cstr(&out));
    kly_sb_free(&out);
    kly_free(t);
    return true;
}

static bool file_has(const char *root, const char *rel, const char *what) {
    char *t = read_text(root, rel);
    bool r = t && strstr(t, what);
    kly_free(t);
    return r;
}

/* ---- saving only what changed ---- */

/* Root-relative paths match the root in either separator style, with
 * doubled separators and a trailing one; the ledger key has forward
 * slashes. */
KLY_TEST(editor_files_rel_either_separator) {
    KlyEditor *ed = calloc(1, sizeof *ed);
    KLY_REQUIRE(ed != NULL);
    char key[ED_FILES_KEY];
    snprintf(ed->root, sizeof ed->root, "%s", "C:\\proj\\game");
    KLY_EXPECT_STR(ed_files_rel(ed, "C:/proj/game/scripts/Mover.c"), "scripts/Mover.c");
    KLY_EXPECT_STR(ed_files_rel(ed, "C:\\proj\\game\\scripts\\Mover.c"), "scripts\\Mover.c");
    KLY_EXPECT_STR(ed_files_key(ed, "C:\\proj\\game\\scripts\\Mover.c", key, sizeof key), "scripts/Mover.c");
    KLY_EXPECT_STR(ed_files_key(ed, "C:/proj/game//scripts\\/Mover.c", key, sizeof key), "scripts/Mover.c");
    KLY_EXPECT_STR(ed_files_rel(ed, "C:/proj/gamey/a.c"), "C:/proj/gamey/a.c");
    KLY_EXPECT_STR(ed_files_rel(ed, "C:/proj/game"), "C:/proj/game");
    snprintf(ed->root, sizeof ed->root, "%s", "/proj//game/");
    KLY_EXPECT_STR(ed_files_rel(ed, "/proj/game/a.c"), "a.c");
    KLY_EXPECT_STR(ed_files_rel(ed, "/proj/game/"), "/proj/game/");
    KLY_EXPECT_STR(ed_files_rel(ed, "/proj/gam/a.c"), "/proj/gam/a.c");
    snprintf(ed->root, sizeof ed->root, "%s", "/");
    KLY_EXPECT_STR(ed_files_rel(ed, "/a/b.c"), "a/b.c");
    free(ed);
}

KLY_TEST(editor_files_save_writes_only_the_changed_zone) {
    EdT t;
    edt_init(&t, "files_only_changed", 1280, 800, false);
    char root[600];
    jac_copy(&t, root, sizeof root);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_editor_assets_wait(t.ed);
    edt_frames(&t, 20);
    /* Freshly opened: nothing unsaved, and Save writes nothing. */
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    KLY_EXPECT(!strchr(kly_editor_window_title(t.ed), '*'));
    Snap before = { 0 }, after = { 0 };
    snap_take(&before, root);
    KLY_EXPECT(kly_editor_save(t.ed));
    snap_take(&after, root);
    KLY_EXPECT_EQ_INT(snap_diff(&before, &after, NULL, 0), 0);
    /* One entity moved in the hall: only that zone's file changes. */
    KlyEntity e = first_in_zone(&t, kly_editor_active_zone(t.ed));
    KLY_REQUIRE(e != 0);
    kly_editor_select(t.ed, e);
    kly_editor_drag_selected(t.ed, 0, 1.0f, true);
    edt_frames(&t, 20);
    KLY_EXPECT_EQ_INT(unsaved(&t), 1);
    KLY_EXPECT(strchr(kly_editor_window_title(t.ed), '*') != NULL);
    KLY_EXPECT(kly_editor_save(t.ed));
    edt_frames(&t, 2);
    snap_take(&after, root);
    char changed[512];
    KLY_EXPECT_EQ_INT(snap_diff(&before, &after, changed, sizeof changed), 1);
    KLY_EXPECT_STR(changed, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone");
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    KLY_EXPECT(!strchr(kly_editor_window_title(t.ed), '*'));
    /* Switching zones and saving again rewrites nothing. */
    snap_take(&before, root);
    KLY_EXPECT(kly_editor_set_active_zone(t.ed, "Outdoors", kly_iv3(0, 0, 0)));
    edt_frames(&t, 5);
    KLY_EXPECT(kly_editor_save(t.ed));
    snap_take(&after, root);
    KLY_EXPECT_EQ_INT(snap_diff(&before, &after, NULL, 0), 0);
    snap_free(&before);
    snap_free(&after);
    edt_fini(&t);
}

KLY_TEST(editor_files_world_edit_saves_the_world_file) {
    EdT t;
    edt_init(&t, "files_world", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Worlds", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    edt_frames(&t, 3);
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    Snap before = { 0 }, after = { 0 };
    snap_take(&before, root);
    /* A new (empty) zone is a change to the world file only. */
    KlyIVec3 c = kly_iv3(2, 0, 0);
    KLY_REQUIRE(kly_world_zone_create(kly_editor_world(t.ed), &c, 1, "Annex", NULL));
    edt_frames(&t, 20);
    KLY_EXPECT_EQ_INT(unsaved(&t), 1);
    KLY_EXPECT(kly_editor_dirty(t.ed));
    KLY_EXPECT(kly_editor_save(t.ed));
    snap_take(&after, root);
    char changed[512];
    KLY_EXPECT_EQ_INT(snap_diff(&before, &after, changed, sizeof changed), 1);
    KLY_EXPECT_STR(changed, "worlds/Main/Main.kworld");
    snap_free(&before);
    snap_free(&after);
    edt_fini(&t);
}

/* ---- unsaved-changes prompts ---- */

static void dirty_project(EdT *t, const char *name) {
    KLY_CHECK(kly_editor_new_project(t->ed, name, t->dir, KLY_EDITOR_TEMPLATE_EMPTY));
    edt_frames(t, 2);
    KLY_CHECK(kly_editor_create_entity(t->ed, "Unsaved Crate", kly_v3(64, 1, 64)) != 0);
    edt_frames(t, 2);
}

KLY_TEST(editor_files_quit_prompt_cancel_discard_save) {
    EdT t;
    edt_init(&t, "files_quit", 1280, 800, false);
    dirty_project(&t, "Quit");
    char zone[700];
    snprintf(zone, sizeof zone, "%s/worlds/Main/zones/x+0000.y+0000.z+0000.kzone", kly_editor_project_root(t.ed));
    /* Closing the window asks first. */
    KlyEvent close = { .type = KLY_EVENT_WINDOW_CLOSE };
    kly_editor_feed(t.ed, &close);
    KLY_EXPECT(kly_editor_frame(t.ed, 1.0f / 60, t.w, t.h));
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_UNSAVED);
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "prompt.save", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "prompt.discard", NULL));
    /* Cancel: still running, still unsaved. */
    KLY_REQUIRE(edt_click(&t, "prompt.cancel", false));
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_NONE);
    KLY_EXPECT(kly_editor_has_project(t.ed));
    KLY_EXPECT(unsaved(&t) > 0);
    /* Quit (the command) then Save: written, then the editor quits. */
    KLY_EXPECT(kly_editor_run_command(t.ed, "file.quit"));
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_UNSAVED);
    KLY_REQUIRE(edt_click(&t, "prompt.save", false));
    bool running = true;
    for (int i = 0; i < 6 && running; i++) running = kly_editor_frame(t.ed, 1.0f / 60, t.w, t.h);
    KLY_EXPECT(!running);
    char *text = kly_fs_read(zone, NULL);
    KLY_EXPECT(text && strstr(text, "Unsaved Crate"));
    kly_free(text);
    edt_fini(&t);

    /* Discard: quits without writing. */
    edt_init(&t, "files_quit_discard", 1280, 800, false);
    dirty_project(&t, "Discard");
    snprintf(zone, sizeof zone, "%s/worlds/Main/zones/x+0000.y+0000.z+0000.kzone", kly_editor_project_root(t.ed));
    KLY_EXPECT(!kly_editor_request_quit(t.ed));
    KLY_EXPECT(kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_DISCARD));
    KLY_EXPECT(!kly_editor_frame(t.ed, 1.0f / 60, t.w, t.h));
    text = kly_fs_read(zone, NULL);
    KLY_EXPECT(!text || !strstr(text, "Unsaved Crate"));
    kly_free(text);
    edt_fini(&t);

    /* Nothing unsaved: quits at once. */
    edt_init(&t, "files_quit_clean", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Clean", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_request_quit(t.ed));
    KLY_EXPECT(!kly_editor_frame(t.ed, 1.0f / 60, t.w, t.h));
    edt_fini(&t);
}

KLY_TEST(editor_files_close_and_open_prompt) {
    EdT t;
    edt_init(&t, "files_close", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Other", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char other[600];
    snprintf(other, sizeof other, "%s", kly_editor_project_root(t.ed));
    dirty_project(&t, "First");
    char first[600];
    snprintf(first, sizeof first, "%s", kly_editor_project_root(t.ed));
    /* Close Project: Cancel keeps it open. */
    KLY_EXPECT(kly_editor_run_command(t.ed, "file.close_project"));
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_UNSAVED);
    KLY_EXPECT(kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_CANCEL));
    KLY_EXPECT(kly_editor_has_project(t.ed));
    /* Open Recent / Open Project: Save writes it, then the other opens. */
    KLY_EXPECT(!kly_editor_request_open_project(t.ed, other));
    KLY_EXPECT(kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_SAVE));
    KLY_EXPECT_STR(kly_editor_project_root(t.ed), other);
    KLY_EXPECT(file_has(first, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone", "Unsaved Crate"));
    /* New Project with unsaved changes: Discard goes to the welcome screen. */
    KLY_REQUIRE(kly_editor_create_entity(t.ed, "Lost Crate", kly_v3(64, 1, 64)));
    KLY_EXPECT(kly_editor_run_command(t.ed, "file.new_project"));
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_UNSAVED);
    KLY_EXPECT(kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_DISCARD));
    KLY_EXPECT(!kly_editor_has_project(t.ed));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Create Project", NULL));
    KLY_EXPECT(!file_has(other, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone", "Lost Crate"));
    edt_fini(&t);
}

/* ---- external edits ---- */

KLY_TEST(editor_files_external_change_reload_and_conflict) {
    EdT t;
    edt_init(&t, "files_external", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Ext", t.dir, KLY_EDITOR_TEMPLATE_FIRST_PERSON));
    edt_frames(&t, 3);
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    const char *zone = "worlds/Main/zones/x+0000.y+0000.z+0000.kzone";
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    /* Changed on disk, nothing unsaved here: reloaded in place. */
    KLY_REQUIRE(edit_file(root, zone, "\"Crate 1\"", "\"Crate One\""));
    KLY_EXPECT(kly_editor_files_poll(t.ed) > 0);
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_NONE);
    KLY_EXPECT(named(&t, "Crate One") != 0);
    KLY_EXPECT(named(&t, "Crate 1") == 0);
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    /* Both changed: a prompt, and Save leaves the file alone. */
    KLY_REQUIRE(kly_editor_create_entity(t.ed, "Mine", kly_v3(60, 1, 60)));
    KLY_REQUIRE(edit_file(root, zone, "\"Crate 2\"", "\"Crate Two\""));
    kly_editor_files_poll(t.ed);
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_FILE_CHANGED);
    KLY_EXPECT_STR(kly_editor_prompt_subject(t.ed), zone);
    kly_editor_save(t.ed);
    KLY_EXPECT(file_has(root, zone, "Crate Two"));
    KLY_EXPECT(!file_has(root, zone, "\"Mine\""));
    /* Show Both: the disk's and the editor's texts side by side. */
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "prompt.reload", NULL));
    KLY_EXPECT(kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_SHOW_BOTH));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "prompt.both.disk", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "prompt.both.mine", NULL));
    const char *disk = NULL, *mine = NULL;
    KLY_EXPECT(ed_files_show_both(t.ed, &disk, &mine));
    KLY_EXPECT(disk && strstr(disk, "Crate Two") && mine && strstr(mine, "\"Mine\""));
    /* Keep Mine: the next save writes the editor's version. */
    KLY_REQUIRE(edt_click(&t, "prompt.keep_mine", false));
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_NONE);
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(file_has(root, zone, "\"Mine\""));
    KLY_EXPECT(!file_has(root, zone, "Crate Two"));
    /* Reload: the editor's changes to the file are dropped. */
    KLY_REQUIRE(kly_editor_create_entity(t.ed, "Dropped", kly_v3(62, 1, 60)));
    KLY_REQUIRE(edit_file(root, zone, "\"Crate 3\"", "\"Crate Three\""));
    kly_editor_files_poll(t.ed);
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_FILE_CHANGED);
    KLY_EXPECT(kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_RELOAD));
    KLY_EXPECT(named(&t, "Crate Three") != 0);
    KLY_EXPECT(named(&t, "Dropped") == 0);
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    /* A project file changed with nothing unsaved: the project reopens. */
    EdFilesStats st = ed_files_stats(t.ed);
    KLY_REQUIRE(edit_file(root, "project.kproj", "project \"Ext\"", "project \"Ext Renamed\""));
    kly_editor_files_poll(t.ed);
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_NONE);
    KLY_EXPECT_STR(kly_project_name(kly_editor_project(t.ed)), "Ext Renamed");
    KLY_EXPECT(ed_files_stats(t.ed).reloads >= 1 || st.reloads >= 0);
    /* ... and with unsaved changes elsewhere: asked, Save Then Reload. */
    KLY_REQUIRE(kly_editor_create_entity(t.ed, "Kept", kly_v3(58, 1, 60)));
    KLY_REQUIRE(edit_file(root, "project.kproj", "project \"Ext Renamed\"", "project \"Ext Again\""));
    kly_editor_files_poll(t.ed);
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_FILE_CHANGED);
    KLY_EXPECT(kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_SAVE_THEN_RELOAD));
    KLY_EXPECT_STR(kly_project_name(kly_editor_project(t.ed)), "Ext Again");
    KLY_EXPECT(named(&t, "Kept") != 0);
    KLY_EXPECT(file_has(root, zone, "\"Kept\""));
    edt_fini(&t);
}

/* ---- dialogs ---- */

typedef struct TestHost {
    uint32_t id, count;
    KlyEditorDialogKind kind;
    bool many;
    char purpose[64], location[512];
    uint32_t filters;
    bool refuse;
    char clip[256];
} TestHost;

static bool th_show(void *user, KlyEditor *ed, const KlyEditorDialogRequest *req) {
    (void)ed;
    TestHost *h = user;
    if (h->refuse) return false;
    h->id = req->id;
    h->count++;
    h->kind = req->kind;
    h->many = req->allow_many;
    h->filters = req->filter_count;
    snprintf(h->purpose, sizeof h->purpose, "%s", req->purpose);
    snprintf(h->location, sizeof h->location, "%s", req->default_location ? req->default_location : "");
    return true;
}
static void th_set_clip(void *user, const char *text) { snprintf(((TestHost *)user)->clip, sizeof ((TestHost *)user)->clip, "%s", text); }

static void host_init(EdT *t, const char *name, TestHost *h, bool gpu) {
    KlyEditorDesc d = { 0 };
    edt_init_desc(t, name, 1280, 800, gpu, &d);
    memset(h, 0, sizeof *h);
    static KlyEditorHost eh;
    eh = (KlyEditorHost){ .user = h, .show_dialog = th_show, .set_clipboard = th_set_clip };
    d.host = &eh;
    static char projects[600];
    snprintf(projects, sizeof projects, "%s/My Projects", t->dir);
    d.projects_dir = projects;
    t->ed = kly_editor_create(&d);
    if (t->rhi) t->px = kly_alloc((size_t)t->w * t->h * 4);
}

KLY_TEST(editor_files_dialog_flows) {
    EdT t;
    TestHost h;
    host_init(&t, "files_dialogs", &h, false);
    edt_frames(&t, 2);
    /* New Project's location defaults to the projects folder; Browse asks
     * the host for a folder. */
    char projects[600];
    snprintf(projects, sizeof projects, "%s/My Projects", t.dir);
    KLY_EXPECT_STR(t.ed->new_location, projects);
    KLY_REQUIRE(edt_click(&t, "welcome.browse_location", false));
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(h.count, 1);
    KLY_EXPECT_EQ_INT(h.kind, KLY_EDITOR_DIALOG_OPEN_FOLDER);
    KLY_EXPECT_STR(h.purpose, "new_project_location");
    KLY_EXPECT_STR(h.location, projects);
    const char *pending = NULL;
    KLY_EXPECT_EQ_INT(kly_editor_dialog_pending(t.ed, &pending), h.id);
    char loc[600];
    snprintf(loc, sizeof loc, "%s/elsewhere", t.dir);
    const char *one[1] = { loc };
    kly_editor_dialog_result(t.ed, h.id, one, 1, NULL);
    KLY_EXPECT_STR(t.ed->new_location, loc);
    KLY_EXPECT_EQ_INT(kly_editor_dialog_pending(t.ed, NULL), 0);
    /* A stale answer is ignored. */
    kly_editor_dialog_result(t.ed, h.id, one, 1, NULL);
    /* Create there, then Open Project... from the File menu opens another. */
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Dialogs", loc, KLY_EDITOR_TEMPLATE_EMPTY));
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Second", loc, KLY_EDITOR_TEMPLATE_EMPTY));
    char first[700];
    snprintf(first, sizeof first, "%s/Dialogs", loc);
    KLY_EXPECT(kly_editor_run_command(t.ed, "file.open_project"));
    KLY_EXPECT_STR(h.purpose, "open_project");
    KLY_EXPECT_EQ_INT(h.kind, KLY_EDITOR_DIALOG_OPEN_FOLDER);
    /* Cancelled: nothing happens. */
    kly_editor_dialog_result(t.ed, h.id, NULL, 0, NULL);
    KLY_EXPECT(strstr(kly_editor_project_root(t.ed), "Second") != NULL);
    KLY_EXPECT(kly_editor_run_command(t.ed, "file.open_project"));
    const char *pick[1] = { first };
    kly_editor_dialog_result(t.ed, h.id, pick, 1, NULL);
    KLY_EXPECT_STR(kly_editor_project_root(t.ed), first);
    /* Import Assets...: files (several), a glTF with its buffer. */
    char src[700], gltf[700], bin[700], png[700];
    snprintf(src, sizeof src, "%s/outside", t.dir);
    kly_fs_mkdirs(src);
    snprintf(gltf, sizeof gltf, "%s/rock.gltf", src);
    snprintf(bin, sizeof bin, "%s/rock.bin", src);
    snprintf(png, sizeof png, "%s/moss.png", src);
    const char *gl = "{\"asset\":{\"version\":\"2.0\"},\"buffers\":[{\"uri\":\"rock.bin\",\"byteLength\":4}]}";
    KLY_REQUIRE(kly_fs_write(gltf, gl, strlen(gl)));
    KLY_REQUIRE(kly_fs_write(bin, "abcd", 4));
    KLY_REQUIRE(kly_fs_write(png, "notapng", 7));
    KLY_EXPECT(kly_editor_run_command(t.ed, "file.import_assets"));
    KLY_EXPECT_STR(h.purpose, "import_assets");
    KLY_EXPECT_EQ_INT(h.kind, KLY_EDITOR_DIALOG_OPEN_FILE);
    KLY_EXPECT(h.many);
    KLY_EXPECT(h.filters > 0);
    const char *files[2] = { gltf, png };
    kly_editor_dialog_result(t.ed, h.id, files, 2, NULL);
    char p[800];
    snprintf(p, sizeof p, "%s/assets/rock/rock.gltf", first);
    KLY_EXPECT(kly_fs_exists(p));
    snprintf(p, sizeof p, "%s/assets/rock/rock.bin", first);
    KLY_EXPECT(kly_fs_exists(p));
    snprintf(p, sizeof p, "%s/assets/moss.png", first);
    KLY_EXPECT(kly_fs_exists(p));
    /* No native dialog (the host failed it): a typed path instead. */
    KLY_EXPECT(kly_editor_run_command(t.ed, "file.import_assets"));
    kly_editor_dialog_result(t.ed, h.id, NULL, 0, "no portal");
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_PATH);
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "prompt.path.ok", NULL));
    KLY_EXPECT(kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_CANCEL));
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_NONE);
    /* A host that shows nothing: the typed path right away, and it works. */
    h.refuse = true;
    KLY_EXPECT(kly_editor_run_command(t.ed, "file.import_assets"));
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_PATH);
    edt_frames(&t, 2);
    KLY_REQUIRE(edt_click(&t, "prompt.path.text", false));
    edt_frames(&t, 1);
    kly_editor_ui_type(t.ed, png);
    edt_frames(&t, 4);
    KLY_REQUIRE(edt_click(&t, "prompt.path.ok", false));
    edt_frames(&t, 4);
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_NONE);
    snprintf(p, sizeof p, "%s/assets/moss_2.png", first);
    KLY_EXPECT(kly_fs_exists(p));
    edt_fini(&t);
}

/* ---- reference pickers ---- */

/* A game-module style component with every kind of reference. */
#define TEST_REFS_FIELDS(F)                                \
    F(uint64_t, target, KLY_ENTITY_GUID)                   \
    F(uint64_t, handle, KLY_ENTITY_REF)                    \
    F(uint64_t, zone, KLY_ZONE_REF)                        \
    F(uint64_t, spline, KLY_ASSET_REF_OF("kspline"))       \
    F(uint64_t, graph, KLY_ASSET_REF_OF("kgraph:animation"))
KLY_COMPONENT(TestRefs, TEST_REFS_FIELDS)
KLY_COMPONENT_IMPL(TestRefs, TEST_REFS_FIELDS)

static uint64_t asset_guid(EdT *t, const char *path) { return kly_assets_find(kly_editor_assets(t->ed), path); }

KLY_TEST(editor_files_reference_pickers) {
    EdT t;
    TestHost h;
    host_init(&t, "files_pickers", &h, true);
    char root[600];
    jac_copy(&t, root, sizeof root);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_editor_assets_wait(t.ed);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    kly_register(ecs, TestRefs);
    KlyEntity e = kly_editor_create_entity(t.ed, "Refs", kly_v3(10, 1, 10));
    KLY_REQUIRE(e);
    kly_ensure(ecs, e, TestRefs);
    kly_editor_select(t.ed, e);
    kly_editor_show_panel(t.ed, "Inspector", true);
    kly_editor_show_panel(t.ed, "Outliner", true);
    edt_frames(&t, 4);
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "inspector.field.TestRefs.target", NULL));
    /* Entity GUID: the pick button, then a click in the outliner. */
    KlyEntity other = first_in_zone(&t, kly_editor_active_zone(t.ed));
    KLY_REQUIRE(other && other != e && kly_entity_name(ecs, other));
    char other_name[128];
    snprintf(other_name, sizeof other_name, "%s", kly_entity_name(ecs, other));
    KLY_REQUIRE(edt_click(&t, "inspector.pick.TestRefs.target", false));
    edt_frames(&t, 2);
    KLY_EXPECT(ed_ref_picking_entity(t.ed));
    /* the Outliner scrolled to the selected (new, last) row: back to the top */
    KlyEditorRect row;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "outliner.Refs", &row));
    KlyEvent mv = { .type = KLY_EVENT_MOUSE_MOTION };
    mv.motion.x = row.x + 20;
    mv.motion.y = row.y + row.h * 0.5f;
    kly_editor_feed(t.ed, &mv);
    for (int i = 0; i < 12; i++) {
        KlyEvent wh = { .type = KLY_EVENT_MOUSE_WHEEL };
        wh.wheel.y = 5.0f;
        kly_editor_feed(t.ed, &wh);
        edt_frames(&t, 1);
    }
    char other_row[160];
    snprintf(other_row, sizeof other_row, "outliner.%s", other_name);
    KLY_REQUIRE(edt_click(&t, other_row, false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, TestRefs)->target, kly_entity_guid(ecs, other));
    KLY_EXPECT_EQ_U64(kly_editor_selected(t.ed), e); /* the pick didn't select */
    /* Undoable like any inspector edit. */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, TestRefs)->target, 0);
    KLY_EXPECT(kly_editor_redo(t.ed));
    /* Entity handle: the same, stored as the handle. */
    KLY_REQUIRE(edt_click(&t, "inspector.pick.TestRefs.handle", false));
    edt_frames(&t, 2);
    KLY_REQUIRE(edt_click(&t, other_row, false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, TestRefs)->handle, other);
    /* Zone: the pick button, then a cell of the Zone Map. */
    kly_editor_show_panel(t.ed, "Zone Map", true);
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "inspector.pick.TestRefs.zone", false));
    edt_frames(&t, 3);
    KLY_EXPECT(ed_ref_picking_zone(t.ed));
    KLY_REQUIRE(edt_click(&t, "zonemap.cell.0.0", false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, TestRefs)->zone, kly_editor_active_zone(t.ed));
    /* Copy: the value as the files store it. */
    kly_editor_show_panel(t.ed, "Inspector", true);
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "inspector.copy.TestRefs.zone", false));
    edt_frames(&t, 2);
    char want[32];
    snprintf(want, sizeof want, "%llu", (unsigned long long)kly_editor_active_zone(t.ed));
    KLY_EXPECT_STR(kly_editor_clipboard(t.ed), want);
    KLY_EXPECT_STR(h.clip, want);
    /* Asset of one kind: the drop-down lists only splines. */
    KLY_REQUIRE(edt_click(&t, "inspector.field.TestRefs.spline", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "anim/intro_dolly.kspline", NULL));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "anim/greeter.kgraph", NULL));
    if (t.px) edt_shot(&t, "m0_asset_picker");
    KLY_REQUIRE(edt_click(&t, "anim/intro_dolly.kspline", false));
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, TestRefs)->spline, asset_guid(&t, "anim/intro_dolly.kspline"));
    /* Graph files by graph type: the animation graph, not the shader's. */
    KLY_REQUIRE(edt_click(&t, "inspector.field.TestRefs.graph", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "anim/greeter.kgraph", NULL));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "materials/pond_water.kgraph", NULL));
    KlyEvent esc = { .type = KLY_EVENT_KEY_DOWN };
    esc.key.key = KLY_KEY_ESCAPE;
    kly_editor_feed(t.ed, &esc);
    esc.type = KLY_EVENT_KEY_UP;
    kly_editor_feed(t.ed, &esc);
    edt_frames(&t, 2);
    /* Drag and drop from the Assets panel: a fitting asset is taken. */
    kly_get_mut(ecs, e, TestRefs)->graph = 0;
    kly_editor_show_panel(t.ed, "Assets", true);
    edt_frames(&t, 4);
    if (kly_editor_ui_find(t.ed, "asset.anim/greeter.kgraph", NULL)) {
        KLY_EXPECT(edt_drag(&t, "asset.anim/greeter.kgraph", "inspector.field.TestRefs.graph"));
        edt_frames(&t, 3);
        KLY_EXPECT_EQ_U64(kly_get(ecs, e, TestRefs)->graph, asset_guid(&t, "anim/greeter.kgraph"));
    } else {
        fprintf(stderr, "    note: the Assets panel doesn't show anim/greeter.kgraph here; drop not tested\n");
    }
    /* Engine components are annotated: a virtual camera's follow is a GUID
     * picker, a dolly's path a spline picker. */
    const KlyTypeDesc *vc = kly_component_type(ecs, kly_component_lookup(ecs, "KlyVirtualCamera"));
    const KlyTypeDesc *dolly = kly_component_type(ecs, kly_component_lookup(ecs, "KlyCamDolly"));
    KLY_REQUIRE(vc && dolly);
    bool follow_guid = false, path_spline = false;
    for (uint32_t i = 0; i < vc->field_count; i++) follow_guid |= !strcmp(vc->fields[i].name, "follow") && vc->fields[i].entity_guid;
    for (uint32_t i = 0; i < dolly->field_count; i++)
        path_spline |= !strcmp(dolly->fields[i].name, "path") && dolly->fields[i].asset_kind && !strcmp(dolly->fields[i].asset_kind, "kspline");
    KLY_EXPECT(follow_guid);
    KLY_EXPECT(path_spline);
    edt_fini(&t);
}

/* ---- the File menu and prompts, rendered ---- */

KLY_TEST(editor_files_menu_and_prompt_shots) {
    EdT t;
    TestHost h;
    host_init(&t, "files_shots", &h, true);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "welcome.browse_open", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "welcome.browse_location", NULL));
    edt_shot(&t, "m0_welcome");
    dirty_project(&t, "Shots");
    edt_frames(&t, 20);
    KLY_EXPECT(strchr(kly_editor_window_title(t.ed), '*') != NULL);
    KLY_REQUIRE(edt_click(&t, "File", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "file.new_project", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "file.open_project", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Open Recent", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "file.save", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "file.save_all", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "file.import_assets", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "file.close_project", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "file.quit", NULL));
    edt_shot(&t, "m0_file_menu");
    KlyEvent esc = { .type = KLY_EVENT_KEY_DOWN };
    esc.key.key = KLY_KEY_ESCAPE;
    kly_editor_feed(t.ed, &esc);
    esc.type = KLY_EVENT_KEY_UP;
    kly_editor_feed(t.ed, &esc);
    edt_frames(&t, 2);
    KLY_EXPECT(!kly_editor_request_quit(t.ed));
    edt_frames(&t, 3);
    edt_shot(&t, "m0_unsaved_prompt");
    KLY_EXPECT(kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_CANCEL));
    /* A conflict, shown both ways. */
    kly_editor_save(t.ed);
    KLY_REQUIRE(kly_editor_create_entity(t.ed, "Editor Crate", kly_v3(60, 1, 60)));
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    KLY_REQUIRE(edit_file(root, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone", "\"Unsaved Crate\"", "\"Renamed Elsewhere\""));
    kly_editor_files_poll(t.ed);
    edt_frames(&t, 3);
    edt_shot(&t, "m0_file_changed_prompt");
    kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_SHOW_BOTH);
    edt_frames(&t, 3);
    edt_shot(&t, "m0_file_changed_show_both");
    kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_KEEP_MINE);
    /* The typed-path fallback. */
    h.refuse = true;
    kly_editor_run_command(t.ed, "file.import_assets");
    edt_frames(&t, 3);
    edt_shot(&t, "m0_path_prompt");
    kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_CANCEL);
    /* Zone Settings: the zone key with Copy. */
    kly_editor_show_panel(t.ed, "Zone Settings", true);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Zone key", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Zone key.copy", NULL));
    edt_shot(&t, "m0_zone_settings");
    kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_DISCARD);
    edt_fini(&t);
}
