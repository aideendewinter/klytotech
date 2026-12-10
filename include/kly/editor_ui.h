/* Klytotech editor — game UI layouts (.kui) and style sheets (.kstyle).
 *
 * The UI Layout panel edits one file of the project's ui/ folder at a time
 * (kgui, kly/kgui.h):
 *   layout  a hierarchy of widgets (box, text, image, button, slider, list,
 *           scroll, edit): add, remove, reorder; per widget its text, id,
 *           class, a binding to a component field ("player.JacVitals.health"
 *           with a format) and its inline style properties (layout, colours,
 *           fonts)
 *   style   rules (a selector and its properties): add, remove, edit
 * The UI Preview panel draws the layout with kgui, the project's sheets
 * applied, at a chosen resolution; a click selects the widget under it.
 *
 * Every edit is one undo step and writes the file at once, so a running
 * Play session (and klyto-player with --hot-reload) shows it within half a
 * second. The file is edited as a KDL document: nodes and properties the
 * editor doesn't know are kept; comments and formatting are not (the file
 * is written in KDL's canonical form).
 *
 * Widgets are addressed by index: depth-first document order from 1; 0 is
 * the file's top level. Values are KDL value text ("16", "\"absolute\"",
 * "#true"); text that isn't valid KDL is taken as a string ("#e8e0d0b0").
 * Main-thread only. */
#ifndef KLY_EDITOR_UI_H
#define KLY_EDITOR_UI_H

#include "editor.h"

KLY_EXTERN_C_BEGIN

/* Opens ui/<name>.kui, ui/<name>.kstyle or ui/strings/<lang>.kstrings
 * (path relative to the project). */
bool kly_editor_ui_open_file(KlyEditor *ed, const char *project_rel);
/* New files (false when one exists already): a layout with one box whose
 * id is the file's stem (ui/hud.kui: box id="hud"), or an empty sheet.
 * Opened in the panel. */
bool kly_editor_ui_new_layout(KlyEditor *ed, const char *project_rel);
bool kly_editor_ui_new_style(KlyEditor *ed, const char *project_rel);
/* Copies a TrueType / OpenType font into ui/fonts/ (a free name), where the
 * game UI and the preview load their fonts from (the panel's Add font,
 * Import Assets and drops route .ttf / .otf files here). */
bool kly_editor_ui_add_font(KlyEditor *ed, const char *path);
/* The open file ("" none) and its current text. */
const char *kly_editor_ui_file(const KlyEditor *ed);
const char *kly_editor_ui_file_text(const KlyEditor *ed);

/* ---- layouts ---- */
uint32_t kly_editor_layout_count(const KlyEditor *ed);
/* A new widget of a kind ("box", "text", ...) under parent at a position
 * among its children (UINT32_MAX = last); returns its index, 0 on failure. */
uint32_t kly_editor_layout_add(KlyEditor *ed, uint32_t parent, const char *kind, uint32_t at);
bool kly_editor_layout_remove(KlyEditor *ed, uint32_t node);
/* Moves a widget among its siblings by delta places. Returns its new index. */
uint32_t kly_editor_layout_move(KlyEditor *ed, uint32_t node, int32_t delta);
/* Moves a widget (with its children) under another parent: a container
 * widget (box, button, list, scroll), or 0 for the top level, at a position
 * among its children (UINT32_MAX = last). Refused (0) when the parent isn't
 * a container or is the widget itself or one of its descendants. One undo
 * step; returns the widget's new index. */
uint32_t kly_editor_layout_reparent(KlyEditor *ed, uint32_t node, uint32_t parent, uint32_t at);
/* A property (reserved or inline style); value NULL removes it. */
bool kly_editor_layout_set(KlyEditor *ed, uint32_t node, const char *key, const char *value);
/* The widget's text argument (text, button, edit); NULL removes it. */
bool kly_editor_layout_set_text(KlyEditor *ed, uint32_t node, const char *text);
/* bind and format in one step; path NULL removes both. */
bool kly_editor_layout_bind(KlyEditor *ed, uint32_t node, const char *path, const char *format);
uint32_t kly_editor_layout_by_id(const KlyEditor *ed, const char *id);
void kly_editor_layout_select(KlyEditor *ed, uint32_t node);
uint32_t kly_editor_layout_selected(const KlyEditor *ed);

/* ---- string tables ----
 * ui/strings/<lang>.kstrings (the runtime's localisation, kly/runtime.h):
 * new_strings makes one (lang: letters, digits, '-', '_'; name: what the
 * options screen lists, may be NULL) and opens it. strings_set sets a key
 * of the open table, one undo step (text NULL or "" removes it). */
bool kly_editor_ui_new_strings(KlyEditor *ed, const char *lang, const char *name);
bool kly_editor_ui_strings_set(KlyEditor *ed, const char *key, const char *text);
const char *kly_editor_ui_strings_get(const KlyEditor *ed, const char *key);

/* ---- style sheets ---- */
/* Sets a property of a rule (created at the end when missing); value NULL
 * removes the property. Values with several parts are space separated
 * ("4 8"). */
bool kly_editor_style_set(KlyEditor *ed, const char *selector, const char *prop, const char *value);
bool kly_editor_style_remove_rule(KlyEditor *ed, const char *selector);

/* The preview's widget tree after its last build, one line per widget
 * (depth, kind, #id, displayed text, rect at the preview resolution), like
 * the Play session's "@ui" query; "" before the first build. */
const char *kly_editor_ui_preview_tree(KlyEditor *ed);

KLY_EXTERN_C_END

#endif
