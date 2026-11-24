/* Temporary: entry points not implemented yet. */
#include "ed_imgui.h"
#include "ed_internal.h"

void ed_extensions_panel(KlyEditor *ed, void *user) { (void)ed; (void)user; }
void ed_graph_panel(KlyEditor *ed, void *user) { (void)ed; (void)user; }
EdExtHost *ed_ext_create(KlyEditor *ed) { (void)ed; return NULL; }
void ed_ext_destroy(EdExtHost *h) { (void)h; }
void ed_ext_update(KlyEditor *ed) { (void)ed; }
EdGraphView *ed_graph_view_create(KlyEditor *ed) { (void)ed; return NULL; }
void ed_graph_view_destroy(EdGraphView *v) { (void)v; }

bool ed_ext_draw_inspector(KlyEditor *ed, const char *t, KlyEntity e, void *d) { (void)ed; (void)t; (void)e; (void)d; return false; }
bool ed_ext_draw_field(KlyEditor *ed, const char *t, const char *f, void *v, bool *c) { (void)ed; (void)t; (void)f; (void)v; (void)c; return false; }
void ed_ext_viewport_tools(KlyEditor *ed) { (void)ed; }
