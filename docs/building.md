# Building your game

A build turns your project into a folder you hand to players: the game's
executable, its cooked data, compiled shaders and game code, and the
licences. Players need nothing else: no compiler, no Slang, no source, and
nothing is cooked when the game starts.

## From the editor

**File > Build Game...** opens the Build Game panel:

- **Target**: Linux x86_64 or Windows x86_64. Either builds from either
  system; the bundled Zig cross-compiles your game code.
- **Configuration**: *Release* compiles your scripts and modules optimised;
  *Debug* compiles them with debug info and undefined-behaviour checks.
  Both use the same (optimised) engine.
- **Output folder**: where the game folder goes (default
  `<project>/builds`, which builds never copy into themselves).
  **Choose Output Folder...** opens the system's folder dialog.
- **Zip**: also writes `<Game>-<version>-<target>.zip` next to the folder.

**Build** saves your changes, then cooks, compiles and copies; the
progress bar and log show each stage. Compile errors and assets that fail
to cook appear in the **Problems** panel (click one to open the file).
When it is done, **Open Output Folder** shows the result and **Run**
starts it (for a build of the system you are on). The build runs in a
separate process, so the editor stays usable and a failing build can't
take it down. The panel's settings are kept per project in
`.klyto/gamebuild.kdl`.

## From the command line

```sh
klyto-build path/to/project                        # this system, release, into project/builds
klyto-build path/to/project --target windows --zip -o ~/releases
klyto-build path/to/project --debug --log build.log
```

`klyto-build` exits with 0 when the build succeeded; errors are printed as
`error: ...` lines.

## What's in the folder

```
Jacs-First-Session-0.1.0-x86_64-windows/
  Jacs-First-Session.exe    the player, named after your game
  data/                     the cooked project (build.kdl says what it is)
  modules/                  your scripts and modules, compiled (.dll / .so)
  licenses/                 Klytotech's GPL and linking exception,
                            third-party notices, your CREDITS / LICENSE files
```

The name comes from the project's title (letters, digits, `-`, `_` and
`.`), the version from `project.kproj`. Source files (`.c`, `.h`,
`.kgraph`, `.slang`) are never copied. Put your own credits and licence
in `CREDITS.md` / `LICENSE` at the project's root: they go to
`licenses/project/`.

Players start the executable; it finds `data/` next to itself. If
something is missing or damaged (a module deleted, a build for the other
system), the game shows a message saying so instead of starting.

A cooked build runs the same simulation as the project in the editor:
`--record` a session in one and `--replay FILE --verify` it in the other.

## Requirements

Building needs the editor's install as shipped ([install guide](install.md)):
its `toolchain/zig` (or `$ZIG`), the engine headers in `include/`, and the
prebuilt players in `players/<target>/` (`zig build players` makes them in
a source checkout; without them a development build uses the
`klyto-player` next to the editor, for this system only). Shader graphs are
compiled while cooking, with the `slangc` the editor uses (`$KLY_SLANGC`,
else the install's `toolchain/slang`, else `PATH`).

Players' machines need a Vulkan 1.3 driver (Windows 10 or later, or a
desktop Linux with glibc 2.28 or later). A game keeps its players'
settings in their config folder (`%APPDATA%\<Game>\settings.user`,
`~/.config/<Game>/settings.user`), never next to the game.
