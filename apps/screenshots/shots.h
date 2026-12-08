/* klyto-screenshots: what main.c shares with the docs_*.c shot files.
 *
 * Each docs_<section>.c (one per manual section, docs/manual/<section>/)
 * defines docs_<section>_shots[], ended by { NULL, NULL }: a shot's name is
 * what --only selects; its function writes one or more images named as
 * docs/manual/images/WANTED-<section>.md lists them (save() or
 * editor_capture(), into c->out). Check wanted() before each image of a
 * shot that writes several, so --only NAME renders just that one. */
#pragma once

#include "editor/ed_internal.h"
#include "kly/editor.h"
#include "kly/runtime.h"

typedef struct Ctx {
    const char *out;      /* output directory */
    const char *look;     /* --look: one custom view */
    const char *only;     /* one shot by name, NULL = all */
    const char *set;      /* --set: readme (default) or docs */
    char example[1024];   /* the example's copy (fresh for every run, shared by its shots) */
    int failed;
} Ctx;

typedef struct Shot { const char *name; void (*fn)(Ctx *); } Shot;

extern const Shot docs_start_shots[], docs_walkthrough_shots[], docs_worlds_shots[], docs_gameplay_shots[],
    docs_look_shots[], docs_ship_shots[], docs_hero_shots[], docs_editor_shots[], docs_tools_shots[];

bool wanted(const Ctx *c, const char *name);
/* Writes c->out/NAME.png from RGBA pixels (alpha made opaque). */
void save(Ctx *c, const char *name, const uint8_t *px, uint32_t w, uint32_t h);
void copy_tree(const char *src, const char *dst);

/* ---- the runtime: the example (c->example) with the renderer, ultra preset ---- */
KlyRuntime *runtime(Ctx *c);
/* As runtime() with more of the desc (build_modules, ui, fonts, ...): the
 * project, workers, settings, renderer and cooking are filled in. */
KlyRuntime *runtime_with(Ctx *c, KlyRuntimeDesc d);
/* An entity in zone `cell` of `world` (zone-local position). */
KlyEntity place(KlyRuntime *rt, const char *world, KlyIVec3 cell, KlyVec3 pos, KlyQuat rot);
/* View 0 looks from `eye` at `at` through a new camera entity `name`. */
KlyEntity look(KlyRuntime *rt, const char *world, KlyIVec3 cell, const char *name, KlyVec3 eye, KlyVec3 at, float fov);
/* Spawns the (bodiless) player and settles streaming. */
void start_in(KlyRuntime *rt, const char *world, KlyIVec3 cell, KlyVec3 pos);
void start(KlyRuntime *rt, const char *world, KlyVec3 pos);
/* Runs `ticks`, waits for streaming, shaders and textures, saves NAME.png. */
void capture(Ctx *c, KlyRuntime *rt, const char *name, uint32_t w, uint32_t h, int ticks);
/* Character i of the README lineup at pos in the Outdoors Meadow, playing clip at time t. */
KlyEntity character(KlyRuntime *rt, int i, KlyVec3 pos, float yaw, uint64_t clip, float t);
void pose_clips(KlyRuntime *rt); /* adds the creator's pose clips and STAND_CLIP_ID */
#define STAND_CLIP_ID 0x7374616e64ull

/* ---- the editor: the example opened in an offscreen editor ---- */
typedef struct Ed { KlyRhi *rhi; KlyEditor *ed; uint32_t w, h; char cfg[1200]; } Ed;
/* Opens the example with the default layout (config dir .klyto/screenshots-NAME). */
bool editor_open(Ctx *c, Ed *e, const char *name, uint32_t w, uint32_t h);
void editor_frames(Ed *e, int n);
/* A few frames, waits for textures, saves NAME.png. */
void editor_capture(Ctx *c, Ed *e, const char *name);
void editor_close(Ed *e);
/* Clicks the widget with this label or anchor (after a frame drew it), then 3 frames. */
bool click(Ed *e, const char *label);
/* Sets the viewport camera (zone-local position of the active zone; yaw, pitch in radians). */
void cam(Ed *e, KlyVec3 pos, float yaw, float pitch);

#define GREETER_GUID 0x4a41430000000500ull /* examples/jac/gen_jac.c */
#define INTRO_DIRECTOR 5350631499571922435ull
