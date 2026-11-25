/* Klytotech editor — Dear ImGui through cimgui, for editor files only.
 *
 * ImGui is confined to the editor module: no public header includes this,
 * and extensions reach widgets through the kui_ layer (kly/editor_kui.h).
 * cimgui is generated code; its header is included with warnings relaxed. */
#ifndef KLY_ED_IMGUI_H
#define KLY_ED_IMGUI_H

#define CIMGUI_DEFINE_ENUMS_AND_STRUCTS
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wstrict-prototypes"
#pragma clang diagnostic ignored "-Wunused-parameter"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wstrict-prototypes"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
#include <cimgui.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include "kly/base.h"
#include "kly/graph.h"

/* Drawn after each node of the Graph panel (node previews): a is the
 * node's top-left, b its bottom-right corner on screen. */
typedef struct KlyEditor KlyEditor;
typedef void (*EdGraphNodeHook)(KlyEditor *ed, const KlyGraph *g, KlyGraphId node, ImDrawList *dl, ImVec2 a, ImVec2 b,
                                float zoom, void *user);
void ed_graph_view_set_node_hook(KlyEditor *ed, EdGraphNodeHook fn, void *user);

static inline ImVec2 ed_v2(float x, float y) {
    ImVec2 v = { x, y };
    return v;
}
static inline ImVec4 ed_v4(float x, float y, float z, float w) {
    ImVec4 v = { x, y, z, w };
    return v;
}
static inline ImVec2 ed_v2_add(ImVec2 a, ImVec2 b) { return ed_v2(a.x + b.x, a.y + b.y); }
static inline ImVec2 ed_v2_sub(ImVec2 a, ImVec2 b) { return ed_v2(a.x - b.x, a.y - b.y); }
static inline ImVec2 ed_v2_scale(ImVec2 a, float s) { return ed_v2(a.x * s, a.y * s); }

/* 0xRRGGBBAA (theme files, graph pin colours) -> ImGui's packed ABGR. */
static inline ImU32 ed_rgba(uint32_t rgba) {
    uint32_t r = rgba >> 24, g = (rgba >> 16) & 0xff, b = (rgba >> 8) & 0xff, a = rgba & 0xff;
    return (a << 24) | (b << 16) | (g << 8) | r;
}
static inline ImVec4 ed_rgba_v4(uint32_t rgba) {
    return ed_v4((float)(rgba >> 24) / 255.0f, (float)((rgba >> 16) & 0xff) / 255.0f,
                 (float)((rgba >> 8) & 0xff) / 255.0f, (float)(rgba & 0xff) / 255.0f);
}
static inline uint32_t ed_v4_rgba(ImVec4 c) {
    uint32_t r = (uint32_t)(KLY_CLAMP(c.x, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint32_t g = (uint32_t)(KLY_CLAMP(c.y, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint32_t b = (uint32_t)(KLY_CLAMP(c.z, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint32_t a = (uint32_t)(KLY_CLAMP(c.w, 0.0f, 1.0f) * 255.0f + 0.5f);
    return (r << 24) | (g << 16) | (b << 8) | a;
}
static inline ImU32 ed_alpha(ImU32 c, float a) {
    uint32_t al = (uint32_t)((float)(c >> 24) * a);
    return (c & 0x00ffffffu) | (al << 24);
}

#endif
