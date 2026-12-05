---
title: Credits and attribution
summary: The third-party code and content inside a shipped Klytotech game, their licenses, and the notices to put in your package.
time: 20 minutes
needs: The engine checkout you build the game from, after one `zig build`
---

A game made with Klytotech contains more than your code and the engine's.
The player links about a dozen third-party libraries statically, and you may
ship fonts, art packs and, if you package with route A, the Zig compiler. Most of
these are under permissive licenses that ask for one thing: keep their
copyright notice and license text with copies of the software. This page
lists every one, says what each license asks for, and ends with steps to
build a `licenses/` folder for your package.

:::warn
**Not legal advice.** The license texts in each dependency's own folder are
the authority. This page was checked against the versions pinned in
`build.zig.zon` today. When `build.zig.zon` changes, check again.
:::

## Where the list comes from

- `build.zig.zon` pins every dependency `zig build` downloads, with its URL
  and hash. After a build, each one is unpacked under `zig-pkg/<hash>/` in
  your checkout, with its license file at the top.
- `build_deps.zig` and `third_party/deps.zig` say which of those go into which
  binary. The engine library (`libklytotech`, linked into `klyto-player`)
  uses the `vulkan`, `meshoptimizer`, `shaders` and `text` sets, plus Jolt,
  SDL3 and the media libraries. The editor library adds Dear ImGui, cimgui
  and the editor fonts, which never go into a game.
- `CREDITS.md` at the top of the engine credits the example's art packs and
  the editor's fonts. `examples/jac/CREDITS.md` is the example project's own
  credits file, which projects started from it keep.

## Libraries inside the player

Everything in this table is compiled into `klyto-player` (and into a
launcher of your own that links the engine). Versions are the tags or
commits in `build.zig.zon`.

| Library | Version | What it does | License | What it asks of you |
| --- | --- | --- | --- | --- |
| [Jolt Physics](https://github.com/jrouwe/JoltPhysics) | v5.7.0 | Physics | MIT (Jorrit Rouwe) | Keep the copyright notice and license text |
| [SDL 3](https://github.com/libsdl-org/SDL) (packaged for Zig by [castholm/SDL](https://github.com/castholm/SDL)) | see `build.zig.zon` | Windows, input, audio devices | zlib (Sam Lantinga); a few files carry other permissive licenses, listed in the package's `REUSE.toml` and `LICENSES/` | zlib asks for no notice in binaries; keep the others' notices if in doubt |
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | vulkan-sdk-1.4.341.0 | Vulkan declarations | Apache-2.0 OR MIT (The Khronos Group) | Keep the notice (MIT) |
| [volk](https://github.com/zeux/volk) | vulkan-sdk-1.4.341.0 | Vulkan loader, compiled in | MIT (Arseny Kapoulkine) | Keep the notice |
| [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator) | v3.4.0 | GPU memory | MIT (Advanced Micro Devices) | Keep the notice |
| [meshoptimizer](https://github.com/zeux/meshoptimizer) | v1.3 | Mesh simplification and clusters | MIT (Arseny Kapoulkine) | Keep the notice |
| [cgltf](https://github.com/jkuhlmann/cgltf) | v1.15 | glTF import | MIT (Johannes Kuhlmann) | Keep the notice |
| [stb](https://github.com/nothings/stb) (`stb_image`, `stb_image_write`) | commit `6b5799b` | Image decoding and encoding | MIT or public domain (Sean Barrett), your choice | Nothing under the public domain option |
| [miniaudio](https://github.com/mackron/miniaudio) | 0.11.26 | Audio mixing and decoding | Public domain (Unlicense) or MIT No Attribution, your choice | Nothing |
| [FreeType](https://freetype.org) | 2.14.3 | Font outlines | FreeType License (FTL) or GPLv2, your choice | FTL: credit FreeType in your documentation (text below) |
| [HarfBuzz](https://github.com/harfbuzz/harfbuzz) | 13.2.1 | Text shaping | "Old MIT" | Keep the notice |
| [SheenBidi](https://github.com/Tehreer/SheenBidi) | v3.0.0 | Unicode bidirectional text | Apache-2.0 | Include the license text |
| msdfgen (ported) | in `engine/text/msdf.c` | Glyph distance fields | MIT (Viktor Chlumsky) | Keep the notice: msdfgen's copyright line and MIT text |

Notes on the table:

- **FreeType's credit.** The FTL asks you to acknowledge FreeType "somewhere
  in your documentation" and suggests this text, with `<year>` replaced by
  the year of the FreeType release you build (2.14.3 here):

  ```text
  Portions of this software are copyright © <year> The FreeType
  Project (https://freetype.org).  All rights reserved.
  ```

  Choosing the GPLv2 instead isn't an option that helps here: the engine is
  GPLv3, so the FTL is the one to follow.
- **msdfgen** isn't a download. `engine/text/msdf.c` is "a C port of the core
  of Viktor Chlumsky's msdfgen (MIT)", so its MIT notice applies to that
  part of the engine. Copy msdfgen's `LICENSE.txt` from
  [its repository](https://github.com/Chlumsky/msdfgen).
- **The built-in shaders** are compiled by Slang (`slangc`) at build time
  and embedded as SPIR-V. Slang itself isn't linked or shipped.
- **Zig's runtime parts.** Zig compiles parts of its toolchain's runtime
  into the executable. The engine links LLVM's `libc++` (C++ code in Jolt,
  meshoptimizer and HarfBuzz), and on Windows (`-Dtarget=x86_64-windows-gnu`)
  the MinGW-w64 runtime. `libc++` is under Apache-2.0 with LLVM Exceptions,
  whose exception lifts the notice conditions for code embedded in your
  binary by compiling. MinGW-w64's runtime is mostly ZPL 2.1 with
  public-domain parts. Its notice is `lib/libc/mingw/COPYING` in the Zig
  distribution, and including it costs nothing. On Linux the player links
  the system's `libc` dynamically.

## Not inside the player

These come with the engine but don't reach a game built from it:

| What | Where it goes | License |
| --- | --- | --- |
| Dear ImGui, cimgui | The editor only | MIT |
| Inter, JetBrains Mono | The editor's text, embedded in the editor | SIL OFL 1.1 |
| Font Awesome Free | The editor's icons | Icons CC BY 4.0, font SIL OFL 1.1 |
| Source Sans 3, Noto Sans Arabic, Noto Sans Hebrew | Test executables only | SIL OFL 1.1 |
| Slang | Build tool: compiles the built-in shaders, and shader graphs on your machine | Apache-2.0 with LLVM Exception |

If you ship the editor itself, for example as a modding tool, its fonts and
ImGui need crediting too. Also read the editor case in
[The license, explained](ship/license#an-editor-extension-sold-separately).

## Things you add

### Fonts for your UI

The game UI uses the fonts in your project's `ui/fonts/` folder (`.ttf` or
`.otf`, loaded in name order as one fallback chain), or the files passed with
`klyto-player --font`. Without them, kgui falls back to its built-in
fixed-width font. The example project ships no font. A font you add is
redistributed with your game, so follow its license. For the SIL Open Font
License, which most free fonts use, that means shipping the font's license
text (usually `OFL.txt`) next to it and keeping its copyright notice. The OFL
lets you bundle the font with software you sell, but not sell the font on
its own.

### Art and audio packs

`CREDITS.md` sets the engine's rule for the example's art: packs must be CC0
or CC-BY, never share-alike, non-commercial or no-derivatives
(`tools/check-deps.sh` checks it). Use the same rule for your game to keep
things simple:

- **CC0** asks for nothing. Credit the author anyway, as the engine does.
- **CC-BY** asks for credit: the author's name, the work's title, a link to
  the license, and a note if you changed it. Put it in your credits screen
  or your `licenses/` folder, where players can find it.

### Content from the example project

If your game started from `examples/jac`:

- **The KayKit packs** (Furniture Bits 1.0 and Medieval Hexagon Pack 1.0 by
  Kay Lousberg, CC0 1.0) are fetched into `assets/thirdparty/` by `zig build
  example-assets -Dfetch-art`. The example's `CREDITS.md` asks: "when you
  ship something made from this project, keep these credits." Copy its table
  into your credits.
- **The architecture kit** under `assets/kit/` (walls, floors, doors, the
  crate, lamps, paintings and their textures) "shares Klytotech's license",
  the GPL. See [The license, explained](ship/license#using-the-example-project-as-a-starting-point).

### Zig, for route A packages

If your package carries the Zig compiler so the player can build your game
module ([Package your game](ship/package)), you redistribute Zig: MIT
(`LICENSE` at the top of the distribution, "Copyright (c) Zig
contributors"). The distribution's `lib/` folder holds libc headers and
sources under their own licenses (`lib/libc/glibc/LICENSES`,
`lib/libc/mingw/COPYING`, `lib/libcxx/LICENSE.TXT` and others). They travel
inside the folder you copy, so ship Zig unchanged with those files in place.

## Build the licenses folder

:::steps
### Start the folder
In your package (see [Package your game](ship/package)):

```sh
mkdir -p MyGame-linux/licenses
cp LICENSE LINKING-EXCEPTION MyGame-linux/licenses/
```

`LICENSE` and `LINKING-EXCEPTION` aren't credits, but they belong here: the
GPL requires the license text with the engine.

### Collect the libraries' license files
Each dependency in `build.zig.zon` is unpacked under `zig-pkg/` by its hash.
This script, run from the engine checkout, copies the license file of each
one the player links into `licenses/<name>/`:

```sh
pkg_license() {  # NAME: the dependency's name in build.zig.zon
    hash=$(grep -A3 "\.$1 = \.{" build.zig.zon | sed -n 's/.*\.hash = "\(.*\)".*/\1/p')
    mkdir -p "MyGame-linux/licenses/$1"
    for f in zig-pkg/"$hash"/LICENSE* zig-pkg/"$hash"/COPYING* zig-pkg/"$hash"/docs/FTL.TXT; do
        [ -f "$f" ] && cp "$f" "MyGame-linux/licenses/$1/"
    done
}
for n in jolt sdl vulkan_headers volk vma meshoptimizer cgltf stb miniaudio freetype harfbuzz sheenbidi; do
    pkg_license "$n"
done
ls MyGame-linux/licenses
```

You should see one folder per library. Check that none is empty: a
dependency whose license file has another name needs copying by hand.

### Add msdfgen and the toolchain runtime
Download msdfgen's `LICENSE.txt` into `licenses/msdfgen/`. For the Windows
package, copy `lib/libc/mingw/COPYING` from your Zig into
`licenses/mingw-w64/`.

### Add your fonts and art
Copy each font's `OFL.txt` (or other license) and write the CC-BY
attributions of your art. If you kept the example's props, copy the table
from `examples/jac/CREDITS.md`.

### Write a short index
A `licenses/README.txt` that says what the folder is, plus the FreeType
credit line from above, is enough. Many games also show the same
list on a credits screen. A `.kui` layout in your project can hold it.
:::

## Next

- [The license, explained](ship/license): what the GPL and the exception
  ask of the engine part.
- [Package your game](ship/package): where the `licenses/` folder goes.
- [A HUD with kgui](look/hud): UI layouts, for a credits screen.
