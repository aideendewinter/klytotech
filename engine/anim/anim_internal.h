/* Klytotech animation — internals shared by the anim module's .c files. */
#ifndef KLY_ANIM_INTERNAL_H
#define KLY_ANIM_INTERNAL_H

#include "kly/anim.h"
#include "kly/log.h"

/* Blender inserts keys with handles one frame away; at 24 fps. */
#define ANIM_DEFAULT_HANDLE (1.0f / 24.0f)
/* Blender's default elastic period (4.1 frames) at 24 fps. */
#define ANIM_DEFAULT_PERIOD (4.1f / 24.0f)
#define ANIM_MAX_MODS 16u

/* Value of a bezier segment from k0 to k1 at time t (Blender's handle
 * correction + solve). */
float anim_bezier_segment(const KlyKeyframe *k0, const KlyKeyframe *k1, float t);

#endif
