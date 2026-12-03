//! Hot-reloadable game modules: loader, build runner, file watcher.
pub const name = "module";
pub const files = [_][]const u8{
    "engine/module/module_platform.c",
    "engine/module/module_host.c",
    "engine/module/module_build.c",
    "engine/module/module_watch.c",
    "engine/module/module_blend.c",
    "engine/module/module_project.c",
};
pub const tests = [_][]const u8{"module"};
