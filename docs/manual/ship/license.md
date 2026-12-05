---
title: The license, explained
summary: What Klytotech's licence lets you do with your game, what you have to ship with it, and the few things it doesn't cover, in plain words.
time: 10 minutes
needs: Nothing
---

Klytotech is free and open source. The engine is under the GNU General
Public License, version 3 or later (the GPL), with an extra permission
written for games: the **Klytotech Game Linking Exception**. Together they
mean that **your game is yours**: sell it, keep its code closed, license
it however you like. The engine itself stays open.

:::warn
**This page is not legal advice.** It explains the two licence files,
`LICENSE` and `LINKING-EXCEPTION`, which come with the editor and are in
every game you build. Where this page and those texts differ, the texts
win. If a lot depends on the answer (a publisher deal, a console port),
ask a lawyer who knows free software licences.
:::

## The short version

| | |
| --- | --- |
| **Your game** | Any licence you choose: commercial, closed source, free, open. You don't have to publish its code or its content. |
| **Royalties and fees** | None. No revenue share, no splash screen required. |
| **Your content** | Art, audio, levels, worlds and zones, UI layouts, characters, materials and scripts are yours, whatever tools made them, the editor included. |
| **The engine** | Stays under the GPL. When you give people your game, they must be able to get the engine's source code, including any changes you made to the engine. |
| **What to ship** | The licence texts and notices. **Build Game** puts them in the game's `licenses/` folder for you. |

## What counts as your game

The exception calls your work "a Game": your game, its scripts and game
modules, zone generators and other gameplay code, as long as they use the
engine only through its public API (the headers your scripts include,
`kly/script.h` and the other `kly/*.h` files). Code the headers put into
your scripts when they compile (macros such as `KLY_SCRIPT` and small
inline functions) is fine.

Everything your game uses as content is also not part of the engine:
art, audio, levels, world and zone files, UI layouts and scripts.

So a normal project, made in the editor with component scripts and your
own assets, is entirely yours.

## What you have to do

When you hand the game to anyone (sell it, put it on a store or a website,
give a copy to a friend), two things are needed for the engine part.

**Ship the licence texts.** The game must come with the GPL, the linking
exception and the notices of the libraries inside the engine. **Build
Game** copies all of them into the game's `licenses/` folder, so if you
ship that folder as it is, this is done. See
[Credits and attribution](ship/credits) for what's in it.

**Let players get the engine's source.** The engine in your game is GPL
software, so the people who get your game must be able to get the source
of that engine version. Only the engine's source: never your game's.

- If you use Klytotech as released, its source is public. Say which
  version you used (**Help > About Klytotech** shows it) and where its
  source is, for example on your game's download page or in your
  `CREDITS.md`, next to the game: "Made with Klytotech 0.1.0. Klytotech is
  free software under the GPL; its source is at https://klytotech.dev".
  Keep pointing at that exact version, not just the project's front page,
  for as long as you offer the game.
- If you changed the engine itself (its C source, its build), publish
  your changed version's source the same way, under the GPL. Your game
  stays yours.

## Things the exception doesn't cover

**Copying engine code into your game.** Copying or adapting the engine's
own source (anything outside the public headers) into your scripts makes
that code GPL, and your scripts with it. Write your own code against the
API instead, or ask for what you need to be added to the API.

**Editor tools sold on their own.** An editor extension is a tool, not a
game. If you sell or give it away separately from a game, it falls under
the plain GPL: its users get its source. One that you only ship inside
your game counts as part of the game.

**Removing the exception.** If you modify the engine, you may keep the
exception in your version or remove it. Without it, games combined with
your version fall under the plain GPL. Keep it if you want your games to
stay closed.

## Common cases

**A commercial, closed-source game made in the editor.** Fine. Build it
with **Build Game**, ship the `licenses/` folder that comes with it, and
say which Klytotech version you used and where its source is.

**A game that started from the example project.** Your changes and
additions are yours. The example's architecture kit (its walls, floors,
doors, lamps and paintings) is part of Klytotech and shares its licence
and exception: ship it in your game the way you ship the engine (the kit
itself stays under the GPL, and its source is Klytotech's). The furniture
packs are CC0. Keep the example's `CREDITS.md` entries for what you
kept.

**Starter content.** The packs **File > Add Starter Content...** copies
into your project are free to use in your games under any licence; adding
one writes its credit into your project's `CREDITS.md`, which ships with
the game.

**A game on an engine you modified.** Your game is still yours. Your
engine changes are GPL: publish their source alongside the game, as
above.

**An upscaler built on a vendor's SDK.** Vendor SDKs can't be part of the
GPL engine, but a game can bring one as a plugin under the SDK's own
terms. The plugin is part of your game; follow the SDK's licence too.

## Next

- [Package your game](ship/package): building the game folder.
- [Credits and attribution](ship/credits): what's in `licenses/`, and
  crediting what you add.
