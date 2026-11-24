/* Temporary: entry points not implemented yet. */
#include "ed_imgui.h"
#include "ed_internal.h"

void ed_zonemap_panel(KlyEditor *ed, void *user) { (void)ed; (void)user; }
void ed_zone_settings_panel(KlyEditor *ed, void *user) { (void)ed; (void)user; }
void ed_build_panel(KlyEditor *ed, void *user) { (void)ed; (void)user; }
void ed_play_panel(KlyEditor *ed, void *user) { (void)ed; (void)user; }
void ed_extensions_panel(KlyEditor *ed, void *user) { (void)ed; (void)user; }
void ed_graph_panel(KlyEditor *ed, void *user) { (void)ed; (void)user; }
EdBuild *ed_build_create(KlyEditor *ed) { (void)ed; return NULL; }
void ed_build_destroy(EdBuild *b) { (void)b; }
EdPlay *ed_play_create(KlyEditor *ed) { (void)ed; return NULL; }
void ed_play_destroy(EdPlay *p) { (void)p; }
void ed_play_update(KlyEditor *ed) { (void)ed; }
bool ed_play_running(const KlyEditor *ed) { (void)ed; return false; }
void ed_play_commands(KlyEditor *ed) { (void)ed; }
EdExtHost *ed_ext_create(KlyEditor *ed) { (void)ed; return NULL; }
void ed_ext_destroy(EdExtHost *h) { (void)h; }
void ed_ext_update(KlyEditor *ed) { (void)ed; }
EdGraphView *ed_graph_view_create(KlyEditor *ed) { (void)ed; return NULL; }
void ed_graph_view_destroy(EdGraphView *v) { (void)v; }
int kly_editor_play_child_main(const char *shm_name) { (void)shm_name; return 1; }

void ed_build_scene(KlyEditor *ed, EdScene *scene) { (void)ed; (void)scene; }
bool ed_build_viewport_input(KlyEditor *ed, KlyVec3 o, KlyVec3 d, bool p, bool dn, bool r) { (void)ed; (void)o; (void)d; (void)p; (void)dn; (void)r; return false; }
void ed_build_overlay(KlyEditor *ed, void *dl) { (void)ed; (void)dl; }
bool ed_build_tool_active(const KlyEditor *ed) { (void)ed; return false; }
bool ed_play_viewport(KlyEditor *ed, float x, float y, float w, float h) { (void)ed; (void)x; (void)y; (void)w; (void)h; return false; }
bool ed_ext_draw_inspector(KlyEditor *ed, const char *t, KlyEntity e, void *d) { (void)ed; (void)t; (void)e; (void)d; return false; }
bool ed_ext_draw_field(KlyEditor *ed, const char *t, const char *f, void *v, bool *c) { (void)ed; (void)t; (void)f; (void)v; (void)c; return false; }
void ed_ext_viewport_tools(KlyEditor *ed) { (void)ed; }
