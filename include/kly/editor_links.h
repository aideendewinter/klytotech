/* Klytotech — linking worlds in the editor: portals, links, shift effects
 * and the viewport tools for fields that hold places.
 *
 * Portals. Add Portal (Create > Portal, command "portal.add") places a
 * model that has portal faces (a glTF primitive marked KLY_PORTAL) in the
 * active zone as a portal: KlyPortal (mesh, face), the frame's mesh
 * (KlyStaticMesh) and a static body whose collider is the model's
 * triangle mesh, so the frame stops you and the opening doesn't. The
 * viewport draws every portal's face (the rectangle and the arrow of its
 * front) and, for a linked one, where it leads; "Look through" moves the
 * camera to the view the portal shows: the camera carried through the link
 * into the partner's zone (its world becomes the active one).
 *
 * Links. A portal link joins two portals of any zones of any worlds. It
 * is kept where the runtime reads it: links inside one world in that
 * world's .kworld, links between worlds in links.klinks, both as
 * `portal a=<guid> b=<guid> zone-a="w:..." zone-b="w:..." [one-way=#true]`
 * (two-way links with a < b). A portal takes part in at most one link. The
 * link tool links the selected portal to the next portal clicked (in the
 * viewport or the outliner, after switching zone or world as needed); the
 * Inspector's KlyPortal section has a picker of every portal of the
 * project, a one-way switch, Unlink and Look through. The Links panel
 * lists every link of the project, explicit zone links (kly/world.h) and
 * portal links, and the Zone Map draws both. Every link edit is one undo
 * step.
 *
 * Shift effects. The Effects panel edits .kfx files (kly/shift_fx.h):
 * composite, duration, curves (the blend's "t", extra composite
 * parameters, camera shake and fov), post settings per world and audio
 * cues, with undo; New Effect writes assets/fx/<name>.kfx. Preview plays
 * the effect over the viewport: the scene blends with the effect's
 * composite and curve into the empty sky, looping over its duration, or
 * held at a scrubbed time.
 *
 * Places. Vector fields tagged KLY_POINT / KLY_POINT_IN (kly/reflect.h)
 * have a "pick position" button: the next click in the viewport sets them
 * to the point under the mouse; a point of another zone (KLY_POINT_IN)
 * makes that zone active for the click and comes back. Fields tagged
 * KLY_HALF_EXTENTS draw their box around the selected entity, with a
 * handle on each face to drag. */
#ifndef KLY_EDITOR_LINKS_H
#define KLY_EDITOR_LINKS_H

#include "editor.h"
#include "shift_fx.h"

KLY_EXTERN_C_BEGIN

/* ---- portals ---- */

/* Portal faces of a cooked model (0 when it has none or isn't cooked). */
uint32_t kly_editor_model_portal_faces(KlyEditor *ed, uint64_t model);
/* Add Portal: a portal entity of model's face `face` standing on a
 * zone-local point of the active zone (created on first edit), clamped to
 * its placement limit; one undo step. Returns the entity (selected) or 0. */
KlyEntity kly_editor_add_portal(KlyEditor *ed, uint64_t model, uint32_t face, KlyVec3 local_pos);

/* Every portal of the project: loaded zones from the editor's entities
 * (unsaved edits included), the others from their zone files. */
typedef struct KlyEditorPortal {
    uint64_t guid;            /* the portal GUID links use (KlyPortal.guid, else the entity's) */
    uint64_t entity_guid;
    KlyZoneKey zone;
    const char *name;         /* KlyName, "" if none; valid until the next call */
    const char *world;        /* world key */
    bool loaded;              /* its zone is loaded in the editor for editing (not a read-only zone of another world a portal view shows) */
} KlyEditorPortal;
uint32_t kly_editor_portal_count(KlyEditor *ed);
bool kly_editor_portal_at(KlyEditor *ed, uint32_t i, KlyEditorPortal *out);
bool kly_editor_portal_find(KlyEditor *ed, uint64_t guid, KlyEditorPortal *out);

/* ---- portal links ---- */

typedef struct KlyEditorPortalLink {
    uint64_t a, b;            /* portal GUIDs; a is the source of a one-way link */
    KlyZoneKey zone_a, zone_b;
    bool one_way;
} KlyEditorPortalLink;
/* Links two portals (in any zones and worlds) as one undo step. False
 * (with a toast) when either is unknown, already linked, or they are the
 * same portal. */
bool kly_editor_link_portals(KlyEditor *ed, uint64_t a, uint64_t b, bool one_way);
/* Removes the link holding this portal (one undo step). */
bool kly_editor_unlink_portal(KlyEditor *ed, uint64_t portal);
/* Flips a link between two-way and one-way (from the given portal). */
bool kly_editor_portal_set_one_way(KlyEditor *ed, uint64_t portal, bool one_way);
uint32_t kly_editor_portal_link_count(KlyEditor *ed);
bool kly_editor_portal_link_at(KlyEditor *ed, uint32_t i, KlyEditorPortalLink *out);
bool kly_editor_portal_link_find(KlyEditor *ed, uint64_t portal, KlyEditorPortalLink *out);
/* The link tool: armed with a portal (0 = the selected entity's), the next
 * portal clicked is linked to it. */
bool kly_editor_portal_link_tool(KlyEditor *ed, uint64_t from, bool one_way);
/* The portal the link tool waits to link (0 = not armed). */
uint64_t kly_editor_portal_link_tool_from(const KlyEditor *ed);
/* Look through: the camera moves to the view the portal shows, in its
 * partner's zone (made active). False when it isn't linked. */
bool kly_editor_portal_look_through(KlyEditor *ed, uint64_t portal);

/* ---- shift effects (Effects panel) ---- */

/* New Effect: assets/fx/<name>.kfx (a dissolve), opened in the panel.
 * *guid (optional) is its asset GUID once the database has scanned it. */
bool kly_editor_new_effect(KlyEditor *ed, const char *name, uint64_t *guid);
/* Opens an effect by asset GUID or path relative to assets/ ("fx/x.kfx").
 * While another one has unsaved changes it returns false and asks first
 * (the unsaved-changes prompt, KLY_EDITOR_PROMPT_UNSAVED: Save writes that
 * effect, Discard drops its changes; either then opens this one). */
bool kly_editor_open_effect(KlyEditor *ed, uint64_t guid, const char *path);
/* The open effect (NULL if none) and its path relative to assets/. */
const KlyShiftFx *kly_editor_effect(const KlyEditor *ed, const char **path);
/* Replaces the open effect as one undo step (what the panel's widgets do). */
bool kly_editor_effect_set(KlyEditor *ed, const KlyShiftFx *fx);
bool kly_editor_effect_unsaved(const KlyEditor *ed);
/* Writes the open effect (also part of Save All). */
bool kly_editor_effect_save(KlyEditor *ed);
/* The viewport preview: on, and the normalised time (u < 0: loop over
 * the effect's duration). */
void kly_editor_effect_preview(KlyEditor *ed, bool on, float u);
/* The blend the viewport previews this frame (false when off). */
bool kly_editor_effect_preview_blend(const KlyEditor *ed, float *u, float *t);
/* What the preview does to the viewport's camera this frame, as the game
 * does to its own: degrees added to the field of view (the "fov" curve)
 * and the shake's turn, applied after the camera's rotation (the "shake"
 * curve; identity without one). False when off. */
bool kly_editor_effect_preview_camera(const KlyEditor *ed, float *fov_offset_deg, KlyQuat *shake);
/* Cues the preview has passed since it started (each time it loops), and
 * the last one's name: their sounds play through KlyEditorDesc.audio. */
uint32_t kly_editor_effect_preview_cues(const KlyEditor *ed, const char **last);

/* ---- places: KLY_POINT and KLY_HALF_EXTENTS fields ---- */

/* Arms a position pick for a vector field of the selected entity's
 * component (what its pick button does); a KLY_POINT_IN field makes its
 * zone active until the pick ends. */
bool kly_editor_pick_point_begin(KlyEditor *ed, const char *component, const char *field);
/* Ends an armed pick at a point of the active zone (what a click in the
 * viewport does, with the point under the mouse): sets the field (one undo
 * step) and returns to the entity's zone. */
bool kly_editor_pick_point_at(KlyEditor *ed, KlyVec3 local_pos);
void kly_editor_pick_point_cancel(KlyEditor *ed);
bool kly_editor_picking_point(const KlyEditor *ed);
/* Drags the handle on face `face` (0..5: -X, +X, -Y, +Y, -Z, +Z) of the
 * selected entity's box field outwards by `distance` metres, through the
 * viewport's path (one undo step). */
bool kly_editor_drag_extent(KlyEditor *ed, const char *component, const char *field, uint32_t face, float distance);

KLY_EXTERN_C_END

#endif
