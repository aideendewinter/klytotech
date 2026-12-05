---
title: Credits and attribution
summary: The notices every game built with Klytotech ships automatically, and how to credit the fonts, art and sounds you add.
time: 10 minutes
needs: A project you build with File > Build Game
---

A game contains more than your work: the engine uses a dozen open-source
libraries, and you probably use fonts, art and sounds made by others.
Most of their licences ask for one thing: keep their notice with copies of
the game. **Build Game** ships the engine's side for you. This page says
what's already in the game's `licenses/` folder and how to add credits for
what you bring.

## What every build ships

Every game folder made by **File > Build Game...** has a `licenses/`
folder:

```text
licenses/
  LICENSE                the GPL, the engine's licence
  LINKING-EXCEPTION      the permission that makes your game yours
  third-party/
    README.txt           what the folder is, and the list below
    sdl.txt, jolt.txt, ...   one licence per library inside the engine
    freetype-FTL.txt     the FreeType Project License, under which the engine uses FreeType
    msdfgen.txt          msdfgen's notice
    mingw-w64.txt        the mingw-w64 runtime's notices
    font_inter.txt       Inter, the default UI font (SIL Open Font License)
  project/
    CREDITS.md           your files, from your project folder
```

The libraries inside every game, with their licences in `third-party/`:

| Library | What it does | Licence |
| --- | --- | --- |
| SDL | windows, input, audio devices | zlib |
| Jolt Physics | physics | MIT |
| volk, Vulkan-Headers | talking to the graphics driver | MIT; Apache-2.0 or MIT |
| Vulkan Memory Allocator | graphics memory | MIT |
| meshoptimizer | mesh detail levels | MIT |
| cgltf | glTF models | MIT |
| stb | images | MIT or public domain |
| miniaudio | sound | MIT-0 or public domain |
| FreeType | font outlines | FreeType License (FTL) |
| HarfBuzz | text shaping | MIT |
| SheenBidi | right-to-left text | Apache-2.0 |
| msdfgen (ported to C) | sharp text at any size | MIT |
| mingw-w64 runtime | the C runtime of Windows builds | ZPL-2.1 and others |
| Inter | the default UI font | SIL Open Font License 1.1 |

You don't have to copy or write anything for these. Ship the `licenses/`
folder as the build made it.

The FreeType License also asks for a credit line in your game's
documentation. **Build Game** adds it to the game's copy of your credits
(`licenses/project/CREDITS.md`, made if your project has none), and the
credits screen shows it. Your project's own `CREDITS.md` isn't changed.

## Your credits

The build copies every file at the top of your project folder whose name
starts with `CREDITS`, `LICENSE` or `NOTICE` into `licenses/project/`:

- `CREDITS.md`: who made the game and what it uses. **File > Add Starter
  Content...** adds a line here for each pack it copies into your project.
- `LICENSE` (or `LICENSE.md`, `LICENSE.txt`): your game's own licence or
  end-user terms, if you have them.
- `LICENSE-<something>.txt`, `NOTICE-<something>.txt`: the licence texts
  of things you ship, such as a font's `OFL.txt` saved as
  `LICENSE-MyFont.txt`.

## Fonts

The game UI uses the fonts in your project's `ui/fonts/` folder, and Inter
when there are none. A font you add travels with your game, so follow its
licence. Most free fonts use the SIL Open Font License: ship its text
(save the font's `OFL.txt` as `LICENSE-<font>.txt` at the top of your
project) and keep its copyright notice. The OFL lets you bundle the font
with a game you sell, but not sell the font on its own.

## Art and sound

Keep to licences that let you ship freely: **CC0** asks for nothing (credit
the author anyway), **CC-BY** asks for credit: the author, the title, a
link to the licence, and a note if you changed it. Avoid share-alike,
non-commercial and no-derivatives licences for a game you sell. Put the
credits in `CREDITS.md`, where players can find them in the game's
`licenses/project/` folder.

If your game started from the example project, keep the credits from its
`CREDITS.md` for the furniture you kept (Kay Lousberg's KayKit packs,
CC0).

## A credits screen

Every game has one: the options screen (**Escape** or a gamepad's
**Start**) has a **Credits** button. The screen shows your `CREDITS`
files, then your `LICENSE` and `NOTICE` files, one paragraph per block of
text, then the credit lines the engine's libraries ask for, and ends with
"Made with Klytotech". **Escape** goes back to the
options.

To make your own, lay out `ui/credits.kui` in **UI Layout** ([A HUD with
kgui](look/hud)): the game shows it instead. Give a button the **On
click** `credits.close` to close it. Style the built-in screen with the
selectors `scroll.credits` and the classes `.credits-title`,
`.credits-heading`, `.credits-body`, `.credits-engine` and
`.credits-close`.

## Next

- [The license, explained](ship/license): what the engine's licence asks
  of you.
- [Package your game](ship/package): building the game folder.
