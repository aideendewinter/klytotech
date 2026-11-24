//! Game UI framework (kgui): retained node tree in the ECS, styles, flex
//! layout, input and focus, bindings, localization, draw lists.
pub const name = "ui";
pub const files = [_][]const u8{
    "engine/ui/kgui.c",
    "engine/ui/kgui_style.c",
    "engine/ui/kgui_text.c",
    "engine/ui/kgui_layout.c",
    "engine/ui/kgui_bind.c",
    "engine/ui/kgui_input.c",
    "engine/ui/kgui_draw.c",
    "engine/ui/kgui_build.c",
    "engine/ui/kgui_options.c",
};
pub const tests = [_][]const u8{ "kgui", "kgui_io" };
