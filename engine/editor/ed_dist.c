/* Klytotech editor — what an installed editor ships (kly/editor.h): the
 * example project (opened as a copy in the projects folder), the starter
 * content packs (File > Add Starter Content, and ticked under New Project)
 * and the About window (version, licence, third-party notices, credits).
 * Everything is found relative to the executable; nothing is written into
 * the install. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/fs.h"
#include "kly/kdl.h"
#include "kly/log.h"
#include "kly/module.h"
#include "kly/platform.h"

#include <stdio.h>
#include <stdlib.h>

#define EXAMPLE_COPY_NAME "Jacs-First-Session"
#define PACK_META "pack.kdl"
#define MAX_PACKS 64

typedef struct DistPack {
    char *dir, *id, *title, *author, *license, *url, *description, *credit;
    uint32_t files;
} DistPack;

typedef struct EdDist {
    bool scanned;
    KlyVec(DistPack) packs;
    uint64_t unticked;          /* New Project: packs not to add (bit per pack) */
    bool about, starter;        /* windows shown */
    char example[1024];
    bool example_scanned;
    /* About: the notices folder, its files and the one shown */
    char notices[1024];
    KlyPathList notice_files;
    int notice_sel;             /* -1 none, else index; -2 the credits */
    char *notice_text;
} EdDist;

static EdDist *dist(KlyEditor *ed) {
    if (!ed->dist) ed->dist = KLY_NEW(EdDist);
    return ed->dist;
}

/* ---- files ---- */

static char *dup_str(const char *s) { return kly_strdup(s ? s : ""); }

static uint32_t count_files(const char *dir) {
    KlyPathList names = { 0 };
    uint32_t n = 0;
    if (kly_fs_list(dir, &names)) {
        kly_vec_foreach(char *, it, &names) {
            KlyStrBuf p = { 0 };
            kly_path_join(&p, dir, *it);
            if (kly_fs_is_dir(kly_sb_cstr(&p))) n += count_files(kly_sb_cstr(&p));
            else if (strcmp(*it, PACK_META) != 0) n++;
            kly_sb_free(&p);
        }
    }
    kly_fs_list_free(&names);
    return n;
}

/* Copies the tree src into dst; files dst already has are kept unless
 * `replace`. `skip_meta` leaves out a pack's pack.kdl at the top. Returns
 * the files copied, -1 on a read or write failure. */
static int copy_tree(const char *src, const char *dst, bool replace, bool skip_meta, KlyEditor *ed) {
    KlyPathList names = { 0 };
    if (!kly_fs_list(src, &names)) return -1;
    if (!kly_fs_mkdirs(dst)) {
        kly_fs_list_free(&names);
        return -1;
    }
    int copied = 0;
    kly_vec_foreach(char *, it, &names) {
        if (skip_meta && strcmp(*it, PACK_META) == 0) continue;
        KlyStrBuf s = { 0 }, d = { 0 };
        kly_path_join(&s, src, *it);
        kly_path_join(&d, dst, *it);
        if (kly_fs_is_dir(kly_sb_cstr(&s))) {
            int n = copy_tree(kly_sb_cstr(&s), kly_sb_cstr(&d), replace, false, ed);
            copied = n < 0 || copied < 0 ? -1 : copied + n;
        } else if (replace || !kly_fs_exists(kly_sb_cstr(&d))) {
            size_t n = 0;
            char *data = kly_fs_read(kly_sb_cstr(&s), &n);
            bool ok = data || n == 0;
            ok = ok && kly_fs_write(kly_sb_cstr(&d), data ? data : "", n);
            kly_free(data);
            if (!ok) kly_log_error("editor: can't copy %s to %s", kly_sb_cstr(&s), kly_sb_cstr(&d));
            copied = ok && copied >= 0 ? copied + 1 : -1;
        }
        kly_sb_free(&s);
        kly_sb_free(&d);
    }
    kly_fs_list_free(&names);
    (void)ed;
    return copied;
}

/* An installed folder: $env, else <install>/rel. */
static bool find_installed(const char *env, const char *rel, char *out, size_t cap) {
    const char *e = getenv(env);
    if (e && e[0]) {
        snprintf(out, cap, "%s", e);
        return kly_fs_is_dir(out);
    }
    return kly_module_install_path(rel, true, out, cap);
}

/* ---- packs ---- */

static void free_pack(DistPack *p) {
    kly_free(p->dir);
    kly_free(p->id);
    kly_free(p->title);
    kly_free(p->author);
    kly_free(p->license);
    kly_free(p->url);
    kly_free(p->description);
    kly_free(p->credit);
}

static void scan_packs(KlyEditor *ed) {
    EdDist *d = dist(ed);
    if (d->scanned) return;
    d->scanned = true;
    char root[1024];
    if (!find_installed("KLY_PACKS_DIR", "share/klytotech/packs", root, sizeof root)) return;
    KlyPathList names = { 0 };
    kly_fs_list(root, &names);
    kly_vec_foreach(char *, it, &names) {
        if (d->packs.len >= MAX_PACKS) break;
        KlyStrBuf dir = { 0 }, meta = { 0 };
        kly_path_join(&dir, root, *it);
        kly_path_join(&meta, kly_sb_cstr(&dir), PACK_META);
        KlyKdlDoc doc;
        kly_kdl_init(&doc);
        const KlyKdlNode *n = kly_kdl_parse_file(&doc, kly_sb_cstr(&meta)) ? kly_kdl_child(&doc.root, "pack") : NULL;
        if (n) {
            DistPack p = { 0 };
            p.dir = kly_strdup(kly_sb_cstr(&dir));
            p.id = dup_str(kly_kdl_as_str(kly_kdl_get_arg(n, 0), *it));
            p.title = dup_str(kly_kdl_as_str(kly_kdl_get_prop(n, "title"), p.id));
            p.author = dup_str(kly_kdl_as_str(kly_kdl_get_prop(n, "author"), ""));
            p.license = dup_str(kly_kdl_as_str(kly_kdl_get_prop(n, "license"), ""));
            p.url = dup_str(kly_kdl_as_str(kly_kdl_get_prop(n, "url"), ""));
            p.description = dup_str(kly_kdl_as_str(kly_kdl_get_arg(kly_kdl_child(n, "description"), 0), ""));
            p.credit = dup_str(kly_kdl_as_str(kly_kdl_get_arg(kly_kdl_child(n, "credit"), 0), ""));
            p.files = count_files(p.dir);
            kly_vec_push(&d->packs, p);
        }
        kly_kdl_free(&doc);
        kly_sb_free(&dir);
        kly_sb_free(&meta);
    }
    kly_fs_list_free(&names);
}

uint32_t kly_editor_pack_count(KlyEditor *ed) {
    scan_packs(ed);
    return dist(ed)->packs.len;
}

bool kly_editor_pack(KlyEditor *ed, uint32_t i, KlyEditorPack *out) {
    scan_packs(ed);
    EdDist *d = dist(ed);
    if (i >= d->packs.len) return false;
    const DistPack *p = &d->packs.data[i];
    *out = (KlyEditorPack){ p->id, p->title, p->author, p->license, p->url, p->description, p->files };
    return true;
}

/* Adds the pack's credit to the project's CREDITS.md (created if missing),
 * once: a game build ships that file. */
static void add_credit(KlyEditor *ed, const DistPack *p) {
    if (!p->credit[0]) return;
    KlyStrBuf path = { 0 }, text = { 0 };
    kly_path_join(&path, ed->root, "CREDITS.md");
    size_t n = 0;
    char *old = kly_fs_read(kly_sb_cstr(&path), &n);
    if (old) kly_sb_append(&text, (KlyStr){ old, n });
    else kly_sb_append_c(&text, "# Credits\n\n");
    if (!strstr(kly_sb_cstr(&text), p->credit)) {
        if (text.len && text.data[text.len - 1] != '\n') kly_sb_append_c(&text, "\n");
        kly_sb_appendf(&text, "- %s\n", p->credit);
        kly_fs_write(kly_sb_cstr(&path), text.data, text.len);
    }
    kly_free(old);
    kly_sb_free(&path);
    kly_sb_free(&text);
}

int kly_editor_add_pack(KlyEditor *ed, const char *id, char *why, size_t why_cap) {
    scan_packs(ed);
    EdDist *d = dist(ed);
    if (why && why_cap) why[0] = 0;
    if (!ed->project || !ed->root[0]) {
        if (why) snprintf(why, why_cap, "no project is open");
        return -1;
    }
    const DistPack *p = NULL;
    kly_vec_foreach(DistPack, it, &d->packs) if (strcmp(it->id, id) == 0) p = it;
    if (!p) {
        if (why) snprintf(why, why_cap, "there is no starter pack \"%s\"", id);
        return -1;
    }
    /* Tilesets go through the Tileset panel's import (they become the
     * editor's tilesets at once); everything else is copied as files. */
    int copied = 0;
    KlyPathList names = { 0 };
    kly_fs_list(p->dir, &names);
    kly_vec_foreach(char *, it, &names) {
        if (strcmp(*it, PACK_META) == 0) continue;
        KlyStrBuf s = { 0 }, dst = { 0 };
        kly_path_join(&s, p->dir, *it);
        kly_path_join(&dst, ed->root, *it);
        int n = 0;
        if (strcmp(*it, "tilesets") == 0 && kly_fs_is_dir(kly_sb_cstr(&s))) {
            KlyPathList ts = { 0 };
            kly_fs_list(kly_sb_cstr(&s), &ts);
            kly_fs_mkdirs(kly_sb_cstr(&dst));
            kly_vec_foreach(char *, t, &ts) {
                KlyStrBuf from = { 0 }, to = { 0 };
                kly_path_join(&from, kly_sb_cstr(&s), *t);
                kly_path_join(&to, kly_sb_cstr(&dst), *t);
                if (!kly_fs_exists(kly_sb_cstr(&to))) {
                    if (kly_editor_import_tileset(ed, kly_sb_cstr(&from))) n++;
                    else n = -1;
                }
                kly_sb_free(&from);
                kly_sb_free(&to);
                if (n < 0) break;
            }
            kly_fs_list_free(&ts);
        } else if (kly_fs_is_dir(kly_sb_cstr(&s))) {
            n = copy_tree(kly_sb_cstr(&s), kly_sb_cstr(&dst), false, false, ed);
        } else if (!kly_fs_exists(kly_sb_cstr(&dst))) {
            size_t sz = 0;
            char *data = kly_fs_read(kly_sb_cstr(&s), &sz);
            n = data && kly_fs_write(kly_sb_cstr(&dst), data, sz) ? 1 : -1;
            kly_free(data);
        }
        kly_sb_free(&s);
        kly_sb_free(&dst);
        if (n < 0) {
            copied = -1;
            break;
        }
        copied += n;
    }
    kly_fs_list_free(&names);
    if (copied < 0) {
        if (why) snprintf(why, why_cap, "copying %s into the project failed (see the console)", p->title);
        return -1;
    }
    add_credit(ed, p);
    kly_editor_assets_poll(ed);
    ed_toast(ed, "Added %s: %d file%s", p->title, copied, copied == 1 ? "" : "s");
    return copied;
}

/* ---- the example ---- */

const char *kly_editor_example_dir(KlyEditor *ed) {
    EdDist *d = dist(ed);
    if (!d->example_scanned) {
        d->example_scanned = true;
        char exe[1024];
        if (!find_installed("KLY_EXAMPLE_DIR", "examples/jac", d->example, sizeof d->example)) {
            d->example[0] = 0;
            /* a source checkout: zig-out/bin/klyto-editor -> examples/jac */
            if (kly_editor_self_exe(exe, sizeof exe)) {
                KlyStr bin = kly_path_dirname(kly_str(exe));
                snprintf(d->example, sizeof d->example, "%.*s/../../examples/jac", KLY_STR_ARG(bin));
                KlyStrBuf k = { 0 };
                kly_path_join(&k, d->example, "project.kproj");
                if (!kly_fs_exists(kly_sb_cstr(&k))) d->example[0] = 0;
                kly_sb_free(&k);
            }
        }
    }
    return d->example[0] ? d->example : NULL;
}

bool kly_editor_open_example(KlyEditor *ed) {
    const char *src = kly_editor_example_dir(ed);
    if (!src) {
        snprintf(ed->welcome_error, sizeof ed->welcome_error, "The example isn't installed with this editor");
        return false;
    }
    KlyStrBuf dst = { 0 }, kproj = { 0 };
    kly_path_join(&dst, ed_projects_dir(ed), EXAMPLE_COPY_NAME);
    kly_path_join(&kproj, kly_sb_cstr(&dst), "project.kproj");
    bool ok = true;
    if (!kly_fs_exists(kly_sb_cstr(&kproj))) {
        ok = copy_tree(src, kly_sb_cstr(&dst), false, false, ed) >= 0;
        if (!ok) snprintf(ed->welcome_error, sizeof ed->welcome_error, "Could not copy the example to %s", kly_sb_cstr(&dst));
    }
    if (ok) ok = kly_editor_open_project(ed, kly_sb_cstr(&dst));
    if (ok) ed_toast(ed, "Opened the example (your copy: %s)", kly_sb_cstr(&dst));
    kly_sb_free(&dst);
    kly_sb_free(&kproj);
    return ok;
}

/* ---- Welcome screen and New Project ---- */

void ed_dist_welcome(KlyEditor *ed) {
    if (!kly_editor_example_dir(ed)) return;
    igSpacing();
    if (kui_button(KUI_ICON_HOUSE " Open the Example")) kly_editor_open_example(ed);
    ed_kui_anchor("welcome.open_example");
    kui_tooltip("Jac's First Session, the project the tutorial rebuilds. It opens as your own copy in the "
                "projects folder; the installed one is never changed.");
}

void ed_dist_new_project_packs(KlyEditor *ed) {
    uint32_t n = kly_editor_pack_count(ed);
    EdDist *d = dist(ed);
    for (uint32_t i = 0; i < n; i++) {
        const DistPack *p = &d->packs.data[i];
        kui_prop_label(i == 0 ? "Starter content" : "", "Copied into the new project (File > Add Starter Content adds more later)");
        bool on = !(d->unticked >> i & 1);
        char label[200];
        snprintf(label, sizeof label, "%s##pack%u", p->title, i);
        if (kui_checkbox(label, &on)) d->unticked = on ? d->unticked & ~(1ull << i) : d->unticked | (1ull << i);
        kui_tooltip(p->description);
    }
}

void ed_dist_after_new_project(KlyEditor *ed) {
    EdDist *d = dist(ed);
    for (uint32_t i = 0; i < d->packs.len; i++) {
        if (d->unticked >> i & 1) continue;
        char why[256];
        if (kly_editor_add_pack(ed, d->packs.data[i].id, why, sizeof why) < 0) ed_toast(ed, "%s", why);
    }
}

/* ---- windows: Add Starter Content, About ---- */

static void starter_window(KlyEditor *ed, EdDist *d) {
    if (!d->starter) return;
    if (!ed->project) {
        d->starter = false;
        return;
    }
    igSetNextWindowSize(ed_v2(560, 380), ImGuiCond_FirstUseEver);
    if (igBegin("Add Starter Content", &d->starter, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse)) {
        kui_text_dim("Copies a pack's files into this project (files it already has are kept) and credits it in CREDITS.md.");
        igSpacing();
        if (!d->packs.len) kui_text_dim("No starter content is installed with this editor.");
        for (uint32_t i = 0; i < d->packs.len; i++) {
            const DistPack *p = &d->packs.data[i];
            igPushID_Int((int)i);
            kui_heading(p->title);
            kui_text_dim("%s", p->description);
            kui_text_dim("%s, %s, %u files", p->author, p->license, p->files);
            if (kui_button(KUI_ICON_PLUS " Add to Project")) {
                char why[256];
                if (kly_editor_add_pack(ed, p->id, why, sizeof why) < 0) ed_toast(ed, "%s", why);
            }
            ed_kui_anchor(p->id);
            if (p->url[0]) {
                igSameLine(0, -1);
                if (kui_button(KUI_ICON_LINK " Website")) kly_platform_open_url(p->url);
            }
            igSpacing();
            igPopID();
        }
    }
    igEnd();
}

static void about_load(EdDist *d, const char *path) {
    kly_free(d->notice_text);
    size_t n = 0;
    char *t = kly_fs_read(path, &n);
    d->notice_text = t ? t : kly_strdup("(this file can't be read)");
}

/* The notices: <install>/licenses (the whole install), else the licences a
 * game build ships (share/klytotech/licenses, a development build). */
static void about_scan(EdDist *d) {
    if (d->notices[0]) return;
    char dir[1024];
    if (!kly_module_install_path("licenses", true, dir, sizeof dir) &&
        !kly_module_install_path("share/klytotech/licenses", true, dir, sizeof dir))
        snprintf(dir, sizeof dir, "-");
    snprintf(d->notices, sizeof d->notices, "%s", dir);
    d->notice_sel = -1;
    KlyStrBuf tp = { 0 };
    kly_path_join(&tp, dir, "third-party");
    kly_fs_list(kly_sb_cstr(&tp), &d->notice_files);
    kly_sb_free(&tp);
}

static void about_window(KlyEditor *ed, EdDist *d) {
    if (!d->about) return;
    about_scan(d);
    ImGuiViewport *vp = igGetMainViewport();
    igSetNextWindowPos(ed_v2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing, ed_v2(0.5f, 0.5f));
    igSetNextWindowSize(ed_v2(760, 560), ImGuiCond_Appearing);
    if (igBegin("About Klytotech", &d->about, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse)) {
        if (ed->font_bold) igPushFont(ed->font_bold, igGetStyle()->FontSizeBase * 1.6f);
        igTextUnformatted(KUI_ICON_CUBES " Klytotech", NULL);
        if (ed->font_bold) igPopFont();
        kui_text("Version %s", kly_version());
        ed_kui_anchor("about.version");
        kui_text_dim("Zones, portals and worlds: an engine and editor for games. https://klytotech.dev");
        igSpacing();
        kui_text("Licensed under the GNU General Public License, version 3 or later, with a linking exception:");
        kui_text_dim("games you build with Klytotech, and your scripts and modules, can use any licence you choose.");
        igSpacing();
        bool has = strcmp(d->notices, "-") != 0;
        if (kui_button("License") && has) {
            KlyStrBuf p = { 0 };
            kly_path_join(&p, d->notices, "LICENSE");
            about_load(d, kly_sb_cstr(&p));
            d->notice_sel = -1;
            kly_sb_free(&p);
        }
        igSameLine(0, -1);
        if (kui_button("Linking Exception") && has) {
            KlyStrBuf p = { 0 };
            kly_path_join(&p, d->notices, "LINKING-EXCEPTION");
            about_load(d, kly_sb_cstr(&p));
            d->notice_sel = -1;
            kly_sb_free(&p);
        }
        igSameLine(0, -1);
        if (kui_button("Credits")) {
            char path[1024];
            if (kly_module_install_path("CREDITS.md", false, path, sizeof path)) about_load(d, path);
            else {
                kly_free(d->notice_text);
                d->notice_text = kly_strdup("CREDITS.md is in the installation folder (and the source repository).");
            }
            d->notice_sel = -2;
        }
        igSameLine(0, -1);
        if (kui_button("Third-Party Notices") && has) {
            KlyStrBuf p = { 0 };
            kly_path_join(&p, d->notices, "THIRD-PARTY-NOTICES.txt");
            if (!kly_fs_exists(kly_sb_cstr(&p))) {
                kly_sb_clear(&p);
                kly_path_join(&p, d->notices, "third-party/README.txt");
            }
            about_load(d, kly_sb_cstr(&p));
            d->notice_sel = -1;
            kly_sb_free(&p);
        }
        ed_kui_anchor("about.notices");
        igSpacing();
        /* the third-party licence files, and the one chosen */
        igBeginChild_Str("##notice_list", ed_v2(200, 0), ImGuiChildFlags_Borders, 0);
        if (!has) kui_text_dim("No notices installed.");
        for (uint32_t i = 0; i < d->notice_files.len; i++) {
            if (kui_selectable(d->notice_files.data[i], d->notice_sel == (int)i)) {
                KlyStrBuf p = { 0 }, tp = { 0 };
                kly_path_join(&tp, d->notices, "third-party");
                kly_path_join(&p, kly_sb_cstr(&tp), d->notice_files.data[i]);
                if (kly_fs_is_dir(kly_sb_cstr(&p))) { /* a folder of notices (Slang, Zig) */
                    KlyPathList inner = { 0 };
                    KlyStrBuf all = { 0 };
                    kly_fs_list(kly_sb_cstr(&p), &inner);
                    kly_vec_foreach(char *, f, &inner) {
                        KlyStrBuf fp = { 0 };
                        kly_path_join(&fp, kly_sb_cstr(&p), *f);
                        size_t n = 0;
                        char *t = kly_fs_read(kly_sb_cstr(&fp), &n);
                        if (t) kly_sb_appendf(&all, "==== %s ====\n\n%.*s\n\n", *f, (int)n, t);
                        else kly_sb_appendf(&all, "==== %s/ (see the installation folder) ====\n\n", *f);
                        kly_free(t);
                        kly_sb_free(&fp);
                    }
                    kly_fs_list_free(&inner);
                    kly_free(d->notice_text);
                    d->notice_text = kly_strdup(kly_sb_cstr(&all));
                    kly_sb_free(&all);
                } else {
                    about_load(d, kly_sb_cstr(&p));
                }
                d->notice_sel = (int)i;
                kly_sb_free(&p);
                kly_sb_free(&tp);
            }
        }
        igEndChild();
        igSameLine(0, -1);
        igBeginChild_Str("##notice_text", ed_v2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
        if (d->notice_text) igTextUnformatted(d->notice_text, NULL);
        else kui_text_dim("Choose a licence or a notice.");
        igEndChild();
    }
    igEnd();
}

void ed_dist_draw(KlyEditor *ed) {
    if (!ed->dist) return;
    starter_window(ed, ed->dist);
    about_window(ed, ed->dist);
}

void kly_editor_show_about(KlyEditor *ed, bool show) { dist(ed)->about = show; }
bool kly_editor_about_shown(const KlyEditor *ed) { return ed->dist && ed->dist->about; }

static bool cmd_about(KlyEditor *ed, void *u) {
    (void)u;
    kly_editor_show_about(ed, true);
    return true;
}

static bool cmd_starter(KlyEditor *ed, void *u) {
    (void)u;
    if (!ed->project) return false;
    scan_packs(ed);
    dist(ed)->starter = true;
    return true;
}

bool ed_blender_scripts_dir(char *out, size_t cap) {
    return kly_module_install_path("share/klytotech/blender", true, out, cap);
}

static bool cmd_blender_scripts(KlyEditor *ed, void *u) {
    (void)u;
    (void)ed;
    char dir[700];
    if (!ed_blender_scripts_dir(dir, sizeof dir)) {
        kly_log_warn("editor: the Blender scripts aren't installed (share/klytotech/blender next to the editor's bin/)");
        return false;
    }
    char url[800];
    snprintf(url, sizeof url, "file://%s%s", dir[0] == '/' ? "" : "/", dir);
    kly_log_info("editor: the Blender scripts: %s (parts/, blend_export.py, klytotech_kanim/)", dir);
    if (!kly_platform_open_url(url)) kly_log_warn("editor: can't open %s", dir);
    return true;
}

static bool cmd_part_guide(KlyEditor *ed, void *u) {
    (void)u;
    if (!ed->project) return false;
    ed_dialog_request(ed, ED_DIALOG_PART_GUIDE);
    return true;
}

void ed_dist_commands(KlyEditor *ed) {
    EdCommand c = { 0 };
    snprintf(c.name, sizeof c.name, "file.add_starter_content");
    snprintf(c.label, sizeof c.label, "%s", KUI_ICON_CUBES "  Add Starter Content...");
    snprintf(c.menu, sizeof c.menu, "File");
    c.fn = cmd_starter;
    ed_register_command(ed, &c);
    memset(&c, 0, sizeof c);
    snprintf(c.name, sizeof c.name, "help.about");
    snprintf(c.label, sizeof c.label, "About Klytotech");
    snprintf(c.menu, sizeof c.menu, "Help");
    c.fn = cmd_about;
    ed_register_command(ed, &c);
    memset(&c, 0, sizeof c);
    snprintf(c.name, sizeof c.name, "help.blender_scripts");
    snprintf(c.label, sizeof c.label, "%s", KUI_ICON_FOLDER_OPEN "  Open Blender Scripts Folder");
    snprintf(c.menu, sizeof c.menu, "Help");
    c.fn = cmd_blender_scripts;
    ed_register_command(ed, &c);
    memset(&c, 0, sizeof c);
    snprintf(c.name, sizeof c.name, "character.export_part_guide");
    snprintf(c.label, sizeof c.label, "%s", KUI_ICON_FILE "  Export Part Guide...");
    snprintf(c.menu, sizeof c.menu, "Tools");
    c.fn = cmd_part_guide;
    ed_register_command(ed, &c);
}

void ed_dist_free(KlyEditor *ed) {
    EdDist *d = ed->dist;
    if (!d) return;
    kly_vec_foreach(DistPack, p, &d->packs) free_pack(p);
    kly_vec_free(&d->packs);
    kly_fs_list_free(&d->notice_files);
    kly_free(d->notice_text);
    kly_free(d);
    ed->dist = NULL;
}
