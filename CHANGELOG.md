# Changelog

Klytotech's releases. The version is one number for the engine, the
editor, `klyto-player` and `klyto-build` (`build.zig.zon`, printed by
`--version` and shown in the editor's Help > About). Versions follow
[semantic versioning](https://semver.org): a game built with one 1.x
release keeps working with later 1.x releases of the player.

## 1.0.1

A bug-fix release.

- Fixed: a game that opened a window could crash on its first frame,
  mostly on Windows. Attaching the window replaced the renderer while the
  light probes and GPU skinning still used the old one. The renderer is
  now made in the window's format from the start and never replaced.
- The release build's packaging and signing steps were fixed (the
  bundled Zig toolchain, the installer's signing); nothing in the
  downloads changes because of them.

## 1.0.0

The first release with an installer: download the editor, open the
example, make a project and build your game, without a compiler, the
source or a terminal.

**Installing**

- Windows: a per-user installer (no administrator rights; Start menu
  entry, `.kproj` files open in the editor, an uninstaller) and a portable
  `.zip`. Linux: an AppImage. SHA-256 checksums and a self-signed
  code-signing certificate let you check what you downloaded
  ([install guide](docs/install.md)).
- The install bundles everything the editor uses: Zig 0.17.1 (compiles
  scripts, modules and games for Windows and Linux from either), Slang's
  `slangc` (shader graphs), the engine headers, prebuilt players for both
  targets, the Blender export script, the example project and starter
  content. Nothing is looked up on `PATH`; everything is found next to
  the executable.
- The example opens as your own copy in the projects folder; the
  installed files are never changed. Preferences, recent projects and a
  game's `settings.user` live in the user's config folder.

**Editor**

- Welcome screen: **Open the Example**, and New Project with **starter
  content** (the example's architecture kit and tilesets, the KayKit
  Furniture Bits and Medieval Hexagon packs, CC0); File > **Add Starter
  Content** adds a pack to an open project and credits it in the
  project's `CREDITS.md`.
- Help > **About**: version, licence, every third-party notice and the
  credits.
- `klyto-editor --self-test DIR` checks an install end to end.

**Engine and tools**

- Worlds of streamed zones with HLODs, portals and world shifts, terrain
  and foliage, tilemaps solved with wave function collapse, zone
  generators, delta saves and offscreen agents, deterministic simulation
  with Jolt physics and verified replays.
- Animation graphs, timelines and cutscenes, virtual cameras, the
  character creator; the stylized look (sky, grading, painterly nature
  and characters).
- The editor runs the game's runtime: crash-isolated Play, reflection
  inspector, Zone Map, Build, Terrain, Tileset, shader graphs, component
  scripts in C with hot reload and a code editor, Build Game for Windows
  and Linux.

**Platforms**

- Windows 10 and later, x86_64; Linux x86_64 with glibc 2.28 or later
  for games (the editor's bundled `slangc` needs glibc 2.34 and
  libstdc++ from GCC 11: Ubuntu 22.04, Debian 12, Fedora 35 or later).
  A Vulkan 1.3 driver. macOS is not supported.
