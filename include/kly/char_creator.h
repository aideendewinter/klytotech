/* Klytotech — the embeddable character creator (kgui).
 *
 * A complete creator screen built in a game's kgui context from the
 * parameter metadata (character.h): tabs of groups, sliders labelled by the
 * geometry they change with the labels of both ends, choices, toggles,
 * colour swatches, a skin-tone picker laid out along the perceptual tone
 * scale with the undertone beside it, randomize, presets (.kchar files),
 * undo / redo, and a live 3D preview. Games open it, feed it the kgui
 * events and read the result:
 *
 *   KlyCharCreator *cc = kly_char_creator_open(&(KlyCharCreatorDesc){
 *       .gui = gui, .initial = &player_look, .gates = gates,
 *       .preview_ecs = ecs, .preview_entity = mannequin, .camera_entity = cam, .anim = anim,
 *       .preset_dir = "presets" });
 *   per frame:  kly_gui_input(...) ...; kly_gui_update(gui, dt);
 *               while (kly_gui_poll(gui, &ev)) if (!kly_char_creator_event(cc, &ev)) game_event(&ev);
 *               if (kly_char_creator_update(cc, dt) != KLY_CHAR_CREATOR_EDITING) {
 *                   if (accepted) kly_char_copy(&player_look, kly_char_creator_character(cc));
 *                   kly_char_creator_close(cc);
 *               }
 *
 * Values (docs/design.md, "Character creator"):
 * - Presentation is one slider whose ends are its only gendered-looking
 *   labels ("Feminine" / "Masculine"); every other control is independent
 *   of it, named for geometry, and randomize never correlates anything
 *   with it. Nothing asks for or infers pronouns or voice.
 * - Anatomy controls exist only on adult bodies; genital controls and the
 *   character's "may appear unclothed" toggle are shown only when the
 *   project and the player allow nudity (KlyCharCreatorDesc.gates), and
 *   hide again the moment the age leaves the adult range.
 * - Accessibility: every control is focusable and reachable with a gamepad
 *   (spatial navigation; left/right adjust a focused slider, accept picks,
 *   back cancels); text is at least 16 px on high-contrast panels; state is
 *   never shown by colour alone (selected choices and swatches get a thick
 *   outline and a text mark, toggles say On/Off), and the accent colours
 *   are a blue / orange pair that colour-blind players can tell apart.
 *
 * Preview. With a preview ECS, the creator writes the edited character
 * into preview_entity's KlyCharacter (with live shape morphs, so dragging a
 * shape slider only changes morph weights: whoever bakes KlyCharacter
 * components, the runtime does, re-bakes in about a frame), plays a pose
 * clip on it (KlyAnimPlayer: rest, idle, wave) and sets expression
 * weights (kly_anim_set_morph), and places camera_entity (KlyTransform,
 * looking down its -Z) on an orbit around it so the character shows in the
 * preview area: drag there to orbit, wheel to zoom (the preview takes the
 * wheel, KLY_GUI_WHEEL), or use the orbit buttons (gamepad). The result keeps the character's own live_morphs.
 *
 * Theme. The look is a kgui style sheet (kly_char_creator_default_style)
 * over stable ids and classes: #cc-root, #cc-panel, #cc-tabs, .cc-tab,
 * .cc-page, .cc-row, .cc-label, .cc-value, .cc-ends, .cc-option,
 * .cc-swatch, .cc-tone, .cc-toggle, .cc-button, .cc-primary, #cc-preview,
 * :checked marks the current choice. KlyCharCreatorDesc.style is loaded
 * after it, so games restyle by overriding rules. */
#ifndef KLY_CHAR_CREATOR_H
#define KLY_CHAR_CREATOR_H

#include "anim.h"
#include "character.h"
#include "kgui.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyCharCreator KlyCharCreator;

typedef enum KlyCharCreatorState {
    KLY_CHAR_CREATOR_EDITING,
    KLY_CHAR_CREATOR_ACCEPTED,  /* "Done" */
    KLY_CHAR_CREATOR_CANCELLED, /* "Cancel" or back / Escape */
} KlyCharCreatorState;

typedef enum KlyCharPose {
    KLY_CHAR_POSE_REST,   /* the A-pose */
    KLY_CHAR_POSE_IDLE,   /* breathing, a slight sway */
    KLY_CHAR_POSE_WAVE,
    KLY_CHAR_POSE_COUNT,
} KlyCharPose;

typedef enum KlyCharExpression {
    KLY_CHAR_EXPR_NEUTRAL,
    KLY_CHAR_EXPR_SMILE,
    KLY_CHAR_EXPR_SURPRISE,
    KLY_CHAR_EXPR_BLINK,
    KLY_CHAR_EXPR_COUNT,
} KlyCharExpression;

/* A directory of .kchar presets with the label shown above them. */
typedef struct KlyCharPresetDir {
    const char *path;
    const char *label;   /* "Game", "Project", "Yours"... (NULL = "Presets") */
    bool writable;       /* "Save preset" writes into the first writable one */
} KlyCharPresetDir;

typedef struct KlyCharCreatorDesc {
    KlyGuiCtx *gui;              /* required */
    KlyEntity parent;            /* KLY_ENTITY_NULL = a new root filling the viewport */
    const KlyCharacter *initial; /* NULL = defaults */
    KlyCharGates gates;          /* project + player (kly_char_gates_from_settings) */
    /* live preview (all optional) */
    KlyEcs *preview_ecs;
    KlyEntity preview_entity;
    KlyEntity camera_entity;
    KlyAnim *anim;               /* poses and expressions; its library gets the pose clips */
    float fov_y_deg;             /* of the view showing camera_entity; 0 = 70 */
    /* Presets: the .kchar files of preset_dirs in order (game-provided,
     * project, user...), then of preset_dir (labelled "Saved", writable). */
    const KlyCharPresetDir *preset_dirs;
    uint32_t preset_dir_count;
    const char *preset_dir;      /* NULL = none */
    const char *style;           /* .kstyle text loaded after the default look */
    uint64_t seed;               /* randomize stream */
    const char *title;           /* NULL = "Create your character" */
    /* The parts and wear offered (Body and Clothing tabs); borrowed, must
     * outlive the creator. NULL = none ("No parts installed"). */
    const KlyCharLibrary *library;
} KlyCharCreatorDesc;

/* Builds the screen. NULL (logged) without a kgui context. */
KlyCharCreator *kly_char_creator_open(const KlyCharCreatorDesc *desc);
/* Destroys its nodes and pose clips (the preview entity keeps its last character). */
void kly_char_creator_close(KlyCharCreator *cc);

/* One kgui event; true if it was the creator's. */
bool kly_char_creator_event(KlyCharCreator *cc, const KlyGuiEvent *ev);
/* Per frame (after the events): preview and camera; returns the state. */
KlyCharCreatorState kly_char_creator_update(KlyCharCreator *cc, float dt);
KlyCharCreatorState kly_char_creator_state(const KlyCharCreator *cc);

const KlyCharacter *kly_char_creator_character(const KlyCharCreator *cc);
/* Replaces the character (one undo step). */
void kly_char_creator_set_character(KlyCharCreator *cc, const KlyCharacter *c);
void kly_char_creator_set_gates(KlyCharCreator *cc, const KlyCharGates *g);

/* What the buttons do. */
void kly_char_creator_randomize(KlyCharCreator *cc);
bool kly_char_creator_undo(KlyCharCreator *cc);
bool kly_char_creator_redo(KlyCharCreator *cc);
bool kly_char_creator_can_undo(const KlyCharCreator *cc);
bool kly_char_creator_can_redo(const KlyCharCreator *cc);
/* Presets are the .kchar files of the preset directories, directory by
 * directory in order, sorted by name within each (the list shows each
 * directory's label above its presets). Names are file stems: letters,
 * digits, spaces, '-' and '_'. Saving writes into the first writable
 * directory and lists them again. */
uint32_t kly_char_creator_preset_count(const KlyCharCreator *cc);
const char *kly_char_creator_preset_name(const KlyCharCreator *cc, uint32_t i);
const char *kly_char_creator_preset_label(const KlyCharCreator *cc, uint32_t i);
bool kly_char_creator_load_preset(KlyCharCreator *cc, uint32_t i);
bool kly_char_creator_save_preset(KlyCharCreator *cc, const char *name);
void kly_char_creator_select_tab(KlyCharCreator *cc, uint32_t tab);
uint32_t kly_char_creator_tab(const KlyCharCreator *cc);
uint32_t kly_char_creator_tab_count(void);
const char *kly_char_creator_tab_label(uint32_t tab);
/* Whether a tab has anything to show for this character and gates. */
bool kly_char_creator_tab_visible(const KlyCharCreator *cc, uint32_t tab);
void kly_char_creator_set_pose(KlyCharCreator *cc, KlyCharPose pose);
void kly_char_creator_set_expression(KlyCharCreator *cc, KlyCharExpression e);
/* What the Pose and Expression buttons chose (hosts that show the preview
 * themselves read them). */
KlyCharPose kly_char_creator_pose(const KlyCharCreator *cc);
KlyCharExpression kly_char_creator_expression(const KlyCharCreator *cc);
/* The expression shapes a preset expression sets (kly_char_expression_name)
 * and their weights, NaN for the ones it leaves to clips (every preset
 * writes the same names, so a change of preset clears the last one's): up
 * to cap of them; returns how many there are. */
uint32_t kly_char_creator_expression_weights(KlyCharExpression e, const char **names, float *weights, uint32_t cap);
/* Orbit the preview camera: yaw and pitch in radians, zoom as a change of
 * the distance relative to the one that fits the whole body (1; 0.2 is a
 * close-up of the face). Games map a stick to it. */
void kly_char_creator_orbit(KlyCharCreator *cc, float yaw, float pitch, float zoom);

/* Nodes, for games that add their own controls and for tests: the root,
 * and a node by id ("cc-done", "cc-p-hip_width" for a parameter slider,
 * "cc-row-hip_width" its row, "cc-c-hair_style-3" a choice option,
 * "cc-t-nudity" a toggle, "cc-tab-2"). */
KlyEntity kly_char_creator_root(const KlyCharCreator *cc);
KlyEntity kly_char_creator_node(const KlyCharCreator *cc, const char *id);

/* The default style sheet (KDL .kstyle text). */
const char *kly_char_creator_default_style(void);

/* Pose clips the preview plays (also usable by games): a looping clip on
 * the character skeleton, ids kly_char_pose_clip_id(pose). */
uint64_t kly_char_pose_clip_id(KlyCharPose pose);
void kly_char_pose_clip(KlyCharPose pose, KlyClip *out); /* out uninitialised */

KLY_EXTERN_C_END

#endif
