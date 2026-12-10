/* Klytotech settings — the engine's v1 settings table (graphics, and the
 * master volume).
 *
 * Defaults equal the High preset, so a fresh install reports "high".
 * Capabilities the renderer is expected to supply:
 *   display.max_width / display.max_height   largest mode of the display
 *   display.hdr                              HDR output available
 *   gpu.max_anisotropy                       sampler limit
 *   gpu.upscaler, gpu.upscaler.fsr/.temporal/.plugin  upscalers available */
#include "settings_internal.h"

#define PRESETS(l, m, h, u) .has_presets = true, .presets = { (l), (m), (h), (u) }

static const KlySettingOption window_modes[] = {
    { "windowed", "Windowed", NULL }, { "borderless", "Borderless", NULL }, { "fullscreen", "Fullscreen", NULL } };
static const KlySettingOption aa_modes[] = { { "off", "Off", NULL }, { "fxaa", "FXAA", NULL }, { "taa", "TAA", NULL } };
static const KlySettingOption upscalers[] = { { "off", "Off", NULL },
                                              { "fsr", "Spatial (FSR 1 style)", "gpu.upscaler.fsr" },
                                              { "temporal", "Temporal (FSR 2 style)", "gpu.upscaler.temporal" },
                                              { "plugin", "Game upscaler", "gpu.upscaler.plugin" } };
static const KlySettingOption quality4[] = {
    { "low", "Low", NULL }, { "medium", "Medium", NULL }, { "high", "High", NULL }, { "ultra", "Ultra", NULL } };
static const KlySettingOption shadow_q[] = { { "off", "Off", NULL },       { "low", "Low", NULL },
                                             { "medium", "Medium", NULL }, { "high", "High", NULL },
                                             { "ultra", "Ultra", NULL } };
static const KlySettingOption ao_modes[] = { { "off", "Off", NULL }, { "ssao", "SSAO", NULL }, { "gtao", "GTAO", NULL } };
static const KlySettingOption fog_q[] = { { "off", "Off", NULL }, { "low", "Low", NULL }, { "high", "High", NULL } };
static const KlySettingOption portal_q[] = { { "full", "Full", NULL }, { "reduced", "Reduced", NULL } };
static const KlySettingOption grading_q[] = { { "off", "Off", NULL }, { "basic", "Basic", NULL }, { "full", "Full", NULL } };
static const KlySettingOption shift_q[] = { { "full", "Full", NULL }, { "simplified", "Simplified", NULL } };

#define OPTS(a) .options = (a), .option_count = KLY_ARRAY_COUNT(a)

static const KlySettingDesc g_engine_settings[] = {
    /* ---- Display ---- */
    { .key = "display.window_mode", .label = "Window mode", .category = "Display", .type = KLY_SETTING_ENUM,
      OPTS(window_modes), .default_value = 1, .apply = KLY_APPLY_NEXT_FRAME,
      .description = "Windowed, borderless full screen or exclusive full screen." },
    { .key = "display.width", .label = "Resolution width", .category = "Display", .type = KLY_SETTING_INT,
      .min = 640, .max = 7680, .default_value = 1920, .apply = KLY_APPLY_NEXT_FRAME, .cap_max = "display.max_width",
      .units = "px", .description = "Horizontal output resolution." },
    { .key = "display.height", .label = "Resolution height", .category = "Display", .type = KLY_SETTING_INT,
      .min = 360, .max = 4320, .default_value = 1080, .apply = KLY_APPLY_NEXT_FRAME,
      .cap_max = "display.max_height", .units = "px", .description = "Vertical output resolution." },
    { .key = "display.render_scale", .label = "Render scale", .category = "Display", .type = KLY_SETTING_FLOAT,
      .min = 0.5, .max = 2.0, .step = 0.05, .default_value = 1.0, PRESETS(0.75, 0.85, 1.0, 1.0),
      .apply = KLY_APPLY_NEXT_FRAME, .description = "3D resolution relative to the output; the UI stays sharp." },
    { .key = "display.vsync", .label = "VSync", .category = "Display", .type = KLY_SETTING_BOOL, .default_value = 1,
      .apply = KLY_APPLY_IMMEDIATE, .description = "Synchronise frames with the display to avoid tearing." },
    { .key = "display.frame_cap", .label = "Frame rate cap", .category = "Display", .type = KLY_SETTING_INT,
      .min = 0, .max = 360, .default_value = 0, .apply = KLY_APPLY_IMMEDIATE, .units = "fps",
      .description = "Maximum frames per second (0 = unlimited)." },
    { .key = "display.hdr", .label = "HDR", .category = "Display", .type = KLY_SETTING_BOOL, .default_value = 0,
      .apply = KLY_APPLY_RESTART, .cap = "display.hdr", .description = "High dynamic range output." },
    { .key = "display.brightness", .label = "Brightness", .category = "Display", .type = KLY_SETTING_FLOAT,
      .min = 0.5, .max = 2.0, .step = 0.01, .default_value = 1.0, .apply = KLY_APPLY_IMMEDIATE,
      .description = "Overall image brightness." },
    { .key = "display.fov", .label = "Field of view", .category = "Display", .type = KLY_SETTING_FLOAT, .min = 60,
      .max = 120, .step = 1, .default_value = 90, .apply = KLY_APPLY_IMMEDIATE, .units = "deg",
      .description = "Horizontal field of view." },

    /* ---- Anti-aliasing ---- */
    { .key = "render.aa.mode", .label = "Anti-aliasing", .category = "Anti-aliasing", .type = KLY_SETTING_ENUM,
      OPTS(aa_modes), .default_value = 2, PRESETS(1, 2, 2, 2), .apply = KLY_APPLY_NEXT_FRAME,
      .description = "Smooths jagged edges. TAA is the sharpest in motion." },
    { .key = "render.aa.sharpening", .label = "Sharpening", .category = "Anti-aliasing", .type = KLY_SETTING_FLOAT,
      .min = 0, .max = 1, .step = 0.05, .default_value = 0.3, .apply = KLY_APPLY_IMMEDIATE,
      .description = "Restores detail softened by temporal anti-aliasing or upscaling." },
    { .key = "render.aa.upscaler", .label = "Upscaler", .category = "Anti-aliasing", .type = KLY_SETTING_ENUM,
      OPTS(upscalers), .default_value = 0, .apply = KLY_APPLY_NEXT_FRAME, .cap = "gpu.upscaler",
      .description = "Renders at a lower resolution and reconstructs the image." },

    /* ---- Detail ---- */
    { .key = "render.texture.quality", .label = "Texture quality", .category = "Detail", .type = KLY_SETTING_ENUM,
      OPTS(quality4), .default_value = 2, PRESETS(0, 1, 2, 3), .apply = KLY_APPLY_RESTART,
      .description = "Texture resolution. Higher settings need more video memory." },
    { .key = "render.anisotropy", .label = "Anisotropic filtering", .category = "Detail", .type = KLY_SETTING_INT,
      .min = 1, .max = 16, .default_value = 8, PRESETS(2, 4, 8, 16), .apply = KLY_APPLY_NEXT_FRAME,
      .cap_max = "gpu.max_anisotropy", .units = "x", .description = "Sharpness of textures seen at an angle." },
    { .key = "render.mesh_lod_bias", .label = "Mesh detail bias", .category = "Detail", .type = KLY_SETTING_FLOAT,
      .min = -2, .max = 2, .step = 0.25, .default_value = 0, PRESETS(1, 0.5, 0, -0.5), .apply = KLY_APPLY_IMMEDIATE,
      .description = "Negative values keep detailed meshes further away." },
    { .key = "render.hlod.distance", .label = "Distant zone detail", .category = "Detail", .type = KLY_SETTING_FLOAT,
      .min = 0.25, .max = 4, .step = 0.05, .default_value = 1, PRESETS(0.5, 0.75, 1, 1.5), .apply = KLY_APPLY_IMMEDIATE,
      .description = "Distance multiplier before distant zones switch to coarser baked LODs." },
    { .key = "render.view_distance", .label = "View distance", .category = "Detail", .type = KLY_SETTING_FLOAT,
      .min = 250, .max = 8000, .step = 50, .default_value = 2000, PRESETS(1000, 1500, 2000, 4000),
      .apply = KLY_APPLY_IMMEDIATE, .units = "m", .description = "How far the world is drawn." },
    { .key = "render.foliage.density", .label = "Foliage density", .category = "Detail", .type = KLY_SETTING_FLOAT,
      .min = 0, .max = 1, .step = 0.05, .default_value = 0.75, PRESETS(0.25, 0.5, 0.75, 1),
      .apply = KLY_APPLY_IMMEDIATE, .description = "Amount of grass and small plants drawn." },

    /* ---- Lighting ---- */
    { .key = "render.shadows.quality", .label = "Shadow quality", .category = "Lighting", .type = KLY_SETTING_ENUM,
      OPTS(shadow_q), .default_value = 3, PRESETS(1, 2, 3, 4), .apply = KLY_APPLY_NEXT_FRAME,
      .description = "Shadow map resolution and filtering." },
    { .key = "render.probes.budget", .label = "Light probe updates", .category = "Lighting", .type = KLY_SETTING_INT,
      .min = 0, .max = 64, .default_value = 8, PRESETS(2, 4, 8, 16), .apply = KLY_APPLY_IMMEDIATE,
      .description = "Light probes recaptured per frame when the light changes (time of day)." },
    { .key = "render.shadows.cascades", .label = "Shadow cascades", .category = "Lighting", .type = KLY_SETTING_INT,
      .min = 1, .max = 4, .default_value = 3, PRESETS(1, 2, 3, 4), .apply = KLY_APPLY_NEXT_FRAME,
      .description = "Number of sun shadow cascades." },
    { .key = "render.shadows.distance", .label = "Shadow distance", .category = "Lighting", .type = KLY_SETTING_FLOAT,
      .min = 20, .max = 500, .step = 10, .default_value = 150, PRESETS(50, 100, 150, 300), .apply = KLY_APPLY_IMMEDIATE,
      .units = "m", .description = "How far sun shadows are drawn." },
    { .key = "render.ao", .label = "Ambient occlusion", .category = "Lighting", .type = KLY_SETTING_ENUM,
      OPTS(ao_modes), .default_value = 2, PRESETS(0, 1, 2, 2), .apply = KLY_APPLY_NEXT_FRAME,
      .description = "Contact shadows in corners and creases." },
    { .key = "render.volumetric_fog", .label = "Volumetric fog", .category = "Lighting", .type = KLY_SETTING_ENUM,
      OPTS(fog_q), .default_value = 2, PRESETS(0, 1, 2, 2), .apply = KLY_APPLY_NEXT_FRAME,
      .description = "Light shafts and fog lit by the scene." },

    /* ---- Post-process ---- */
    { .key = "render.post.bloom", .label = "Bloom", .category = "Post-process", .type = KLY_SETTING_BOOL,
      .default_value = 1, PRESETS(0, 1, 1, 1), .apply = KLY_APPLY_NEXT_FRAME,
      .description = "Glow around bright lights." },
    { .key = "render.post.motion_blur", .label = "Motion blur", .category = "Post-process", .type = KLY_SETTING_BOOL,
      .default_value = 0, .apply = KLY_APPLY_NEXT_FRAME, .description = "Blur from camera and object motion." },
    { .key = "render.post.auto_exposure", .label = "Auto exposure", .category = "Post-process",
      .type = KLY_SETTING_BOOL, .default_value = 1, PRESETS(0, 1, 1, 1), .apply = KLY_APPLY_NEXT_FRAME,
      .description = "Adapts the exposure to the brightness of the scene, like an eye." },
    { .key = "render.post.depth_of_field", .label = "Depth of field", .category = "Post-process",
      .type = KLY_SETTING_BOOL, .default_value = 1, PRESETS(0, 1, 1, 1), .apply = KLY_APPLY_NEXT_FRAME,
      .description = "Out-of-focus blur in cutscenes and aiming." },
    { .key = "render.post.chromatic_aberration", .label = "Chromatic aberration", .category = "Post-process",
      .type = KLY_SETTING_BOOL, .default_value = 0, .apply = KLY_APPLY_NEXT_FRAME,
      .description = "Colour fringing at the edges of the image." },
    { .key = "render.post.film_grain", .label = "Film grain", .category = "Post-process", .type = KLY_SETTING_BOOL,
      .default_value = 0, .apply = KLY_APPLY_NEXT_FRAME, .description = "Subtle animated noise." },
    { .key = "render.post.grading", .label = "Colour grading", .category = "Post-process", .type = KLY_SETTING_ENUM,
      OPTS(grading_q), .default_value = 2, PRESETS(1, 2, 2, 2), .apply = KLY_APPLY_NEXT_FRAME,
      .description = "The world's colour grade. Basic skips its lookup table." },

    /* ---- Portals ---- */
    { .key = "render.portal.quality", .label = "Portal quality", .category = "Portals", .type = KLY_SETTING_ENUM,
      OPTS(portal_q), .default_value = 0, PRESETS(1, 1, 0, 0), .apply = KLY_APPLY_NEXT_FRAME,
      .description = "Full renders portal views with the complete post-process stack. Reduced renders them at "
                     "half resolution without ambient occlusion, volumetrics, motion blur or depth of field, "
                     "reusing the main view's shadows." },
    { .key = "render.portal.recursion_depth", .label = "Portal recursion", .category = "Portals",
      .type = KLY_SETTING_INT, .min = 0, .max = 4, .default_value = 2, PRESETS(1, 1, 2, 3),
      .apply = KLY_APPLY_IMMEDIATE, .description = "How many portals deep a view through portals is rendered." },
    { .key = "render.portal.views_per_frame", .label = "Portal views per frame", .category = "Portals",
      .type = KLY_SETTING_INT, .min = 1, .max = 16, .default_value = 6, PRESETS(2, 4, 6, 10),
      .apply = KLY_APPLY_IMMEDIATE, .description = "Portal views rendered each frame; the rest reuse older frames." },
    { .key = "render.portal.resolution_scale", .label = "Portal resolution", .category = "Portals",
      .type = KLY_SETTING_FLOAT, .min = 0.25, .max = 1, .step = 0.05, .default_value = 1, PRESETS(0.5, 0.75, 1, 1),
      .apply = KLY_APPLY_NEXT_FRAME, .description = "Resolution of portal views relative to the main view." },

    /* ---- World shifts ---- */
    { .key = "render.shift.quality", .label = "World shift effects", .category = "World shifts",
      .type = KLY_SETTING_ENUM, OPTS(shift_q), .default_value = 0, PRESETS(1, 1, 0, 0), .apply = KLY_APPLY_NEXT_FRAME,
      .description = "Full or simplified composite when shifting between worlds." },

    /* ---- Audio ---- */
    { .key = "audio.master_volume", .label = "Master volume", .category = "Audio", .type = KLY_SETTING_FLOAT,
      .min = 0, .max = 100, .step = 1, .default_value = 100, .apply = KLY_APPLY_IMMEDIATE, .units = "%",
      .description = "The loudness of every sound the game plays. Not part of the game's state: saves, "
                     "replays and the simulation never see it." },
};

void kly_settings_register_engine_defaults(KlySettings *s) {
    for (size_t i = 0; i < KLY_ARRAY_COUNT(g_engine_settings); ++i) kly_settings_register(s, &g_engine_settings[i]);
}
