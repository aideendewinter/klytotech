//! The editor: Dear ImGui (docking, via cimgui) on the RHI, the Klytotech
//! theme and kui_ widget layer, zone-aware panels, the tilemap Build panel,
//! a reflection-driven inspector with undo, crash-isolated play mode and
//! the extensions interface. Built as its own library (klytotech_editor)
//! so game binaries never link it (see build.zig).
pub const name = "editor";
pub const files = [_][]const u8{
    "engine/editor/ed_core.c",
    "engine/editor/ed_commands.c",
    "engine/editor/ed_platform.c",
    "engine/editor/ed_gpu.c",
    "engine/editor/ed_scene_gpu.c",
    "engine/editor/ed_theme.c",
    "engine/editor/ed_kui.c",
    "engine/editor/ed_undo.c",
    "engine/editor/ed_project.c",
    "engine/editor/ed_welcome.c",
    "engine/editor/ed_dist.c",
    "engine/editor/ed_zones.c",
    "engine/editor/ed_files.c",
    "engine/editor/ed_prompt.c",
    "engine/editor/ed_console.c",
    "engine/editor/ed_snap.c",
    "engine/editor/ed_viewport.c",
    "engine/editor/ed_outliner.c",
    "engine/editor/ed_inspector.c",
    "engine/editor/ed_zonemap.c",
    "engine/editor/ed_zonecells.c",
    "engine/editor/ed_gen.c",
    "engine/editor/ed_build.c",
    "engine/editor/ed_gamebuild.c",
    "engine/editor/ed_tileset.c",
    "engine/editor/ed_terrain.c",
    "engine/editor/ed_terrain_edit.c",
    "engine/editor/ed_foliage.c",
    "engine/editor/ed_ipc.c",
    "engine/editor/ed_modules.c",
    "engine/editor/ed_play.c",
    "engine/editor/ed_play_child.c",
    "engine/editor/ed_ext.c",
    "engine/editor/ed_graph.c",
    "engine/editor/ed_assets.c",
    "engine/editor/ed_anim_core.c",
    "engine/editor/ed_anim_widgets.c",
    "engine/editor/ed_anim_panel.c",
    "engine/editor/ed_anim_dope.c",
    "engine/editor/ed_anim_graph.c",
    "engine/editor/ed_anim_pose.c",
    "engine/editor/ed_anim_timeline.c",
    "engine/editor/ed_anim_rig.c",
    "engine/editor/ed_anim_graphed.c",
    "engine/editor/ed_anim_camera.c",
    "engine/editor/ed_anim_spline.c",
    "engine/editor/ed_char.c",
    "engine/editor/ed_shader.c",
    "engine/editor/ed_material.c",
    "engine/editor/ed_ui.c",
    "engine/editor/ed_settings.c",
    "engine/editor/ed_player_settings.c",
    "engine/editor/ed_environment.c",
    "engine/editor/ed_celestial.c",
    "engine/editor/ed_water.c",
    "engine/editor/ed_input.c",
    "engine/editor/ed_portals.c",
    "engine/editor/ed_fields.c",
    "engine/editor/ed_fx.c",
    "engine/editor/ed_code_doc.c",
    "engine/editor/ed_code_help.c",
    "engine/editor/ed_code.c",
};
/// Third-party libraries and generated sources (build_deps.zig).
pub const uses = [_][]const u8{ "imgui", "editor_shaders", "editor_fonts" };
pub const tests = [_][]const u8{ "editor", "editor_tiles", "editor_files", "editor_undo", "editor_char", "editor_play", "editor_ext", "editor_assets", "editor_anim", "editor_cutscene", "editor_shader", "editor_matui", "editor_modules", "editor_settings", "editor_links", "editor_gen", "editor_code", "editor_build", "terrain_editor", "render_editor", "tutorial" };

/// Editor extensions built as shared libraries next to the editor.
pub const Extension = struct { name: []const u8, files: []const []const u8 };
pub const extensions = [_]Extension{
    .{ .name = "kly_ext_example", .files = &.{"apps/editor/extensions/example_ext.c"} },
};
