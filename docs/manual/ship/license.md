---
title: The license, explained
summary: What the GPL and the game linking exception let you do with a game made in Klytotech, worked through with concrete cases.
time: 15 minutes
needs: Nothing
---

Klytotech is licensed under the GNU General Public License, version 3 or
(at your option) any later version (`GPL-3.0-or-later`, the `LICENSE` file).
The **Klytotech Game Linking Exception** (the `LINKING-EXCEPTION` file) adds
a permission on top of it. This page explains, in plain words and through
examples, what the two together mean for a game you ship.

:::warn
**This page is not legal advice.** It is a reading of the two files in the
engine's repository. The texts of `LICENSE` and `LINKING-EXCEPTION` are the
authority, and where this page and the texts differ, the texts win. If a lot
depends on the answer (a publisher deal, a console port, a lawsuit), ask a
lawyer who knows free software licenses.
:::

## The short version

The README's table, restated:

| | |
| --- | --- |
| **Your game** | Ship it under any license you choose, closed source and commercial included. You don't have to publish its code or content. |
| **Royalties and fees** | None. |
| **Your content** | Art, audio, levels, zone and world files, UI layouts and scripts are yours, whatever tools made them. |
| **The engine** | Stays under the GPL. When you distribute a game, you make the engine's source available, including any changes you made to it. |

The rest of this page explains why, and where the edges are.

## The words that matter

The exception defines four terms. Everything else follows from them.

**The Engine** is "the source code in this repository and any object code
built from it, including versions you have modified." `klyto-player`,
`libklytotech.a` and a launcher executable that links the engine all contain
the Engine.

**The Public Interface** is "the declarations in the Engine's public headers
(the files under include/), and the entry points the Engine uses to load
game modules (kly_module_load and kly_module_unload)." In practice that is
`include/kly/*.h`, the headers your game module includes, and the two
functions every module exports.

**A Game** is "a work, such as a game, a game module, a zone generator or
other gameplay code, that uses the Engine only through its Public Interface
and that contains no part of the Engine, modified or not, other than what
compiling against or linking with the Public Interface puts into it." The
inline functions and macros from the headers (`KLY_COMPONENT`, `KLY_MOD_GET`,
`kly_v3` and so on) end up in your compiled code, and that is allowed. The
same definition says content is not part of the Engine: "art, audio, levels,
zone and world files, UI layouts and scripts ... whatever tools made it."

**A Combined Work** is "a Game linked with the Engine, statically or
dynamically, or loaded by it". The folder you ship, with the player and your
module, is one.

## The permission and its two conditions

Section 2 of the exception lets you convey a Combined Work "under terms of
your choice", provided that:

1. **(a)** your Game's code and content may be under any license, and you
   don't have to provide their source; and
2. **(b)** the Engine part stays under the GPLv3. When you convey the Engine
   as object code (an executable), you must make its Corresponding Source
   available as GPLv3 section 6 requires, "including any modifications you
   made to the Engine."

Two exclusions follow. The permission does not cover "works that copy or
adapt Engine source code outside the Public Interface", which fall under the
GPL alone. And "Tools built on the Engine, such as editors or editor
extensions, are not Games unless they are distributed solely as part of a
Game."

## What "make the source available" means

When you hand someone `klyto-player` (or your own launcher, which contains
the engine), GPLv3 section 6 applies to the engine part. In short, you must
do two things:

- **Give the license.** Include `LICENSE` (the GPL's text) and
  `LINKING-EXCEPTION` with the game. A `licenses/` folder in the package
  works (see [Package your game](ship/package)).
- **Give access to the engine's Corresponding Source**, meaning the source of
  the exact engine you built, with your changes and the scripts to build it
  (`build.zig`, `build.zig.zon`, `build_deps.zig` and the rest of the
  repository). Section 6 offers several ways. The common ones for a
  downloadable game are to put the source archive next to the download, or
  to offer it from a server, with clear directions next to the game, for as
  long as you offer the game. A `SOURCE.txt` in the package that names the
  place and the commit is a good habit.

Your game module's source, your assets and your project files are not part
of this. Condition (a) covers them.

:::note
**Pin the commit.** "The exact engine you built" means a specific commit of
the engine, plus your changes if you made any. Write down the commit you
built the player from (`git rev-parse HEAD`) when you package. Pointing at
the upstream repository's front page isn't enough once the engine moves on.
:::

## Cases

### A closed-source commercial game

You make a game with the example project's layout: worlds, zones, a tileset,
a `src/my_game/` module and your own art. You build `klyto-player` from an
unmodified engine checkout and sell the game on a store.

- **Your module** includes only `kly/*.h` and exports `kly_module_load` and
  `kly_module_unload`, so it is a Game. You can keep its source closed and
  sell it under your own EULA.
- **Your content**, meaning the `.kworld`, `.kzone`, `.ktiles`, `.kui`,
  `.kchar` and `.kgraph` files, textures, models and audio, is yours. The
  editor made some of it, but that doesn't make it part of the Engine.
- **The player** is the Engine in object code. Include `LICENSE` and
  `LINKING-EXCEPTION`, and give access to the source of the commit you
  built.
- **Charging money** is fine. The GPL doesn't forbid selling, and the
  exception lets the whole package be under your terms, apart from the
  engine part, which stays under the GPL.

If you ship route A from [Package your game](ship/package), you also ship
Zig and the engine headers. The headers are part of the Engine, and their
source is the source. Zig has its own license (MIT): see
[Credits and attribution](ship/credits).

### A game on a modified engine

You change the engine: you fix a bug in `engine/render/`, add a function to
`include/kly/runtime.h`, or add your own launcher to the `apps` list in
`build.zig` as route B of [Package your game](ship/package) does.

- **Your changes are the Engine.** They stay under the GPL. When you ship
  the game, the Corresponding Source you offer must include them. This
  covers a one-line change to `build.zig` too.
- **Your game is still a Game** as long as it uses the engine only through
  the headers under `include/`. The exception defines the Engine as
  including "versions you have modified", and the Public Interface as the
  declarations in the Engine's public headers. Read literally, a
  declaration you add to `include/kly/` is part of your version's Public
  Interface. The texts are the authority here; if your game depends on such
  an addition, check the wording yourself.
- **Section 3** says you may extend the exception to your modified version,
  but you don't have to. If you delete the exception from your version,
  your version is plain GPL, and so is any game combined with it. Keep the
  exception if you want your own game to stay closed.
- **The launcher's `main.c`** from route B includes `kly/*.h` and calls
  `kly_runtime_create`, `kly_platform_create` and so on. It uses only the
  Public Interface, so it can be yours. Writing it yourself is what keeps it
  out of the GPL; see the next case.

### Code copied from the engine

You need something the engine does internally, so you copy a function from
`engine/runtime/runtime_cli.c` into your module, or adapt a shader from
`shaders/`.

- That code is Engine source "outside the Public Interface". The exception
  says such works "are covered by the GPLv3 alone". Your module would then
  not be a Game, and its source would have to be released under the GPL
  when you ship.
- Write it yourself against the headers instead, or ask for the function
  to be added to the public API.

### An editor extension sold separately

You write an editor extension, a shared library like
`apps/editor/extensions/` loaded through `kly/editor_ext.h`, and sell it on
its own to other Klytotech users.

- The exception says tools "such as editors or editor extensions, are not
  Games unless they are distributed solely as part of a Game." Sold on its
  own, your extension is not covered by the exception. The plain GPL is what
  applies to it together with the editor.
- In practice, that means licensing the extension under GPL terms and giving
  its source to the people you sell it to. Selling GPL software is allowed;
  keeping its source closed is not.
- If the extension only exists inside one game's project and you ship it
  only as part of that game, the exception's wording ("distributed solely
  as part of a Game") covers it like the rest of the game.

### A zone generator

You write a zone generator in your project's `src/`, gameplay code that
`kly/zonegen.h` calls to fill zones (see
[Write a zone generator](worlds/generators)).

- Zone generators are named in the exception's definition of a Game: "a
  game, a game module, a zone generator or other gameplay code". If it uses
  only the public headers, it is yours to license however you like, closed
  included.
- The zones it generates are content and are yours too.
- The editor runs generators to preview them. That doesn't change what the
  generator is, because you ship it as part of your game.

### An upscaler built on a vendor SDK

The engine's own upscalers are the spatial and temporal ones in
`engine/render/`. `include/kly/render.h` notes that vendor SDKs "can't ship
in this GPL engine", and that a game can supply one as a plugin
(`kly_renderer_set_upscaler_plugin`, selected with `render.aa.upscaler =
plugin`) "built on a vendor SDK it ships itself under that SDK's terms."
Your plugin uses the public header, so it is Game code. The vendor SDK comes
under its own license, which you also have to follow.

### Using the example project as a starting point

`examples/jac/CREDITS.md` says the example's architecture kit (walls,
floors, doors, the crate, lamps, paintings and their textures under
`assets/kit/`) "is made by its generator, `gen_jac.c`, and shares
Klytotech's license". If you ship those files as they are, treat them as
GPL-licensed. The furniture packs it can fetch are CC0, and the example's
credits ask you to keep crediting them (see
[Credits and attribution](ship/credits)). Replace the kit with your own art
if you want everything in the game under your terms.

## Questions the text doesn't settle

These are open as far as the two files go. Check with the project before you
rely on an answer.

- **Code from this manual.** The manual's C examples live in the repository
  (`docs/manual/snippets/`), and the exception defines the Engine as "the
  source code in this repository". The text doesn't say whether copying an
  example into your module counts as copying Engine source. The examples
  only call the Public Interface. The safe course is to write your own code
  from what they show.
- **Generated engine data.** The character base files (`humanoid.kcbase`,
  generated by `klyto-charbase`) and the shader-graph SPIR-V in your
  project's `shaders/compiled/` are made by engine code from engine and
  project inputs. The exception treats content as yours "whatever tools made
  it". The base, though, comes from the engine's own generator rather than
  from your project.

## Next

- [Package your game](ship/package): where `LICENSE`, `LINKING-EXCEPTION`
  and `SOURCE.txt` go.
- [Credits and attribution](ship/credits): the third-party libraries and
  content inside the engine, and their notices.
- [Editor extensions](gameplay/extensions): what an extension is.
- [Write a zone generator](worlds/generators).
