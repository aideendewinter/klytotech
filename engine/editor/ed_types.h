/* Klytotech editor — component types only the editor registers (the
 * play-mode child registers the same ones, so snapshots load).
 * KlyEditorProxy is editor-only display data. The templates' player start
 * and camera rig (KlyPlayerStart, KlyCameraRig) are the runtime's
 * (kly/runtime.h). */
#ifndef KLY_ED_TYPES_H
#define KLY_ED_TYPES_H

#include "kly/ecs.h"
#include "kly/runtime.h"

#define KLY_EDITOR_PROXY_FIELDS(F)                                   \
    F(KlyVec4, color, KLY_COLOR KLY_EDITOR_ONLY)                     \
    F(bool, hidden, KLY_EDITOR_ONLY)
KLY_COMPONENT(KlyEditorProxy, KLY_EDITOR_PROXY_FIELDS)

/* Registers the types above (and the physics components). */
void ed_register_types(KlyEcs *ecs);

#endif
