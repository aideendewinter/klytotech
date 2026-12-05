# Building your game

A build turns your project into a folder you give to players: your game's
executable, its levels and art ready to load, its compiled scripts, and
the licences. Players need nothing else: no install, no compiler, and no
waiting for anything to be prepared when the game starts.

## From the editor

Choose **File > Build Game...**. The **Build Game** panel has:

- **Target**: **Windows x86_64** or **Linux x86_64**. You can build for
  either system from either system.
- **Configuration**: **Release** for players (your scripts optimised), or
  **Debug** while you're hunting a bug (your scripts with debug info and
  extra checks). The engine is optimised in both.
- **Output folder**: where the game folder goes (by default `builds/` in
  your project). **Choose Output Folder...** picks another.
- **Zip**: also make a `.zip` of the folder, ready to upload.

Press **Build**. The editor saves your work, then prepares the art,
compiles your scripts and copies everything; the progress bar and log show
each stage, and **Cancel** stops it. Script errors and assets that fail
appear in the **Problems** panel: click one to open the file. The build
runs separately from the editor, so you can keep working, and a failing
build can't take the editor down.

When it's done, **Open Output Folder** shows the result and **Run** starts
the game (for a build for the system you're on). The panel remembers its
settings for each project.

## What's in the folder

```
Jacs-First-Session-0.1.0-x86_64-windows/
  Jacs-First-Session.exe    your game (named after it)
  data/                     your levels and art, ready to load
  modules/                  your scripts, compiled
  licenses/                 Klytotech's licence and linking exception,
                            third-party notices, your CREDITS / LICENSE /
                            NOTICE files
```

The name comes from your game's **Title** and the version from its
**Version**, both in **File > Project Settings...**. Source files (your
`.c` scripts, shader graphs) are never copied. Put your own credits and
licence in `CREDITS.md` and `LICENSE` at the root of your project, and
any notices you must pass on in `NOTICE` files: every top-level file whose
name starts with `CREDITS`, `LICENSE` or `NOTICE` goes into
`licenses/project/`. `licenses/third-party/` holds the notices of what the
engine includes: each library's licence, FreeType's licence (FTL), msdfgen's
and the mingw-w64 runtime's (linked into Windows builds). Starter content you added is credited in
`CREDITS.md` already, and the build adds the credit line FreeType's licence
asks for to the game's copy of it.

Players start the executable. If something is missing or damaged (a file
deleted, a build for the other system), the game shows a message saying
so instead of starting.

Players' machines need a graphics card with a Vulkan 1.3 driver, and
Windows 10 or later, or a desktop Linux (glibc 2.28 or later). Your game
keeps each player's settings in their own folder
(`%APPDATA%\<Game>\settings.user`, `~/.config/<Game>/settings.user`),
never next to the game, saved whenever they change. To give your game its
own defaults (a preset, a field of view), set them in **Project Settings >
Default player settings**: the editor writes them to `settings.default` at
the root of your project, in the same format. It ships with the build; your
own `settings.user` never does.

A built game plays exactly like your project in the editor: a session
recorded in one replays the same in the other.

## From the command line

For automated builds, `klyto-build` (in the editor's `bin/` folder) does
the same:

```sh
klyto-build path/to/project                        # this system, release, into project/builds
klyto-build path/to/project --target windows --zip -o ~/releases
klyto-build path/to/project --debug --log build.log
```

It exits with 0 when the build succeeded and prints errors as
`error: ...` lines.

## Requirements

Building uses what the editor's install brings ([install.md](install.md)):
its `toolchain/zig` (or `$ZIG`), the engine headers in `include/`, the
players in `players/<target>/`, and the shader compiler (`$KLY_SLANGC`,
else the install's `toolchain/slang`, else `PATH`). In a source checkout,
`zig build players` makes the players; without them a build uses the
`klyto-player` next to the editor, for this system only. The build's log
is in your project's `.klyto/build/`.
