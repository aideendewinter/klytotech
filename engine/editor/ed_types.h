/* Klytotech editor — component types the editor and its project templates
 * register (the play-mode child registers the same ones, so snapshots load).
 *
 * KlyPlayerStart and KlyCameraRig stand in for what a template's game module
 * would define; between them they use every field attribute the inspector
 * understands (ranges, units, colour, entity and asset references, enum,
 * read-only, hidden). KlyEditorProxy is editor-only display data. */
#ifndef KLY_ED_TYPES_H
#define KLY_ED_TYPES_H

#include "kly/ecs.h"

typedef enum KlyCameraMode {
    KLY_CAMERA_FIRST_PERSON,
    KLY_CAMERA_THIRD_PERSON,
    KLY_CAMERA_ORBIT,
} KlyCameraMode;

#define KLY_PLAYER_START_FIELDS(F)                                   \
    F(float, move_speed, KLY_RANGE(0.0, 50.0) KLY_UNITS("m/s"))      \
    F(float, jump_height, KLY_RANGE(0.0, 10.0) KLY_UNITS("m"))       \
    F(uint64_t, camera, KLY_ENTITY_REF)                              \
    F(uint64_t, model, KLY_ASSET_REF)                                \
    F(KlyVec4, tint, KLY_COLOR)                                      \
    F(uint32_t, spawn_count, KLY_READ_ONLY)                          \
    F(uint32_t, internal_flags, KLY_HIDDEN)
KLY_COMPONENT(KlyPlayerStart, KLY_PLAYER_START_FIELDS)

#define KLY_CAMERA_RIG_FIELDS(F)                                     \
    F(KlyCameraMode, mode, KLY_NONE)                                 \
    F(float, fov, KLY_RANGE(20.0, 120.0) KLY_UNITS("deg"))           \
    F(float, distance, KLY_RANGE(0.0, 50.0) KLY_UNITS("m"))          \
    F(uint64_t, target, KLY_ENTITY_REF)
KLY_COMPONENT(KlyCameraRig, KLY_CAMERA_RIG_FIELDS)

#define KLY_EDITOR_PROXY_FIELDS(F)                                   \
    F(KlyVec4, color, KLY_COLOR KLY_EDITOR_ONLY)                     \
    F(bool, hidden, KLY_EDITOR_ONLY)
KLY_COMPONENT(KlyEditorProxy, KLY_EDITOR_PROXY_FIELDS)

/* Registers the types above (and the physics components). */
void ed_register_types(KlyEcs *ecs);

#endif
