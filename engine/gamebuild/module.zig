//! Building a game: a project cooked, compiled and laid out into a folder
//! players run (kly/gamebuild.h), for Linux or Windows from either host;
//! the klyto-build command line; the player's checks of a cooked build.
pub const name = "gamebuild";
pub const files = [_][]const u8{
    "engine/gamebuild/gamebuild.c",
    "engine/gamebuild/gamebuild_cli.c",
    "engine/gamebuild/gamebuild_zip.c",
};
pub const tests = [_][]const u8{"gamebuild"};
