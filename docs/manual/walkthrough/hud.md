---
title: 10. The HUD
summary: Write ui/hud.kui, a small heads-up display in the top-left corner bound to the player's JacVitals, so Jac's health and deaths update as you play.
time: 20 minutes
needs: Chapters 1 to 5 (the game module and the death zone)
---

In this chapter you add the HUD: two lines of text in the top-left corner,
"Health 100" and "Deaths 0", that change when Jac dies in the pond, plus a
credits line for the art packs. The HUD is a **kgui** layout in a KDL
file; its text is **bound** to component fields, so no code updates it.

:::shot walkthrough-hud
The player in the Entrance Hall with the HUD in the top-left corner: Health 100, Deaths 1, and the small credits line beneath
caption: The HUD after one death in the pond.
:::

## Where the values come from

The game module adds a `JacVitals` component to the player the first time
it sees it:

:::snippet snippets/walkthrough-jac-game.c#vitals-component
:::

`health` and `max_health` start at 100, `deaths` counts deaths, `dead` is
set while the death shift plays. A HUD binding names a field by a path,
`<entity name>.<Component>.<field>`, and the runtime always names the
player entity `player`, so Jac's health is `player.JacVitals.health`.

## Write the layout

:::steps
### Create the file
The runtime loads `ui/hud.kui` from the project folder when it starts with
a window. The editor has no layout editor; create the file by hand:

```kdl
box id="hud" position="absolute" left=16 top=16 padding=8 gap=4 direction="column" {
    text id="health" bind="player.JacVitals.health" format="Health {0:.0}"
    text id="deaths" bind="player.JacVitals.deaths" format="Deaths {0}"
    text "Furniture and props: KayKit by Kay Lousberg (CC0), see CREDITS.md" id="credits" font-size=11 color="#e8e0d0b0"
}
```

### Read it
- The node name is the kind of element: a `box` lays out its children, a
  `text` shows text.
- `id`, `bind` and `format` are reserved properties; everything else
  (`position`, `left`, `top`, `padding`, `gap`, `direction`, `font-size`,
  `color`) is an inline style.
- The box sits 16 px from the top-left corner and stacks its children in a
  column, 4 px apart.
- `bind` sets the text from a field every frame. `format` says how: `{0}`
  is the value, and `{0:.0}` the value with no decimals, so health reads
  "Health 100", not "Health 100.000000".
- A string argument (the credits line) is plain text. `color` takes
  `#rrggbbaa`: a warm white at about 70 per cent opacity.

### Commit
`git add -A && git commit -m "Chapter 10: the HUD"`
:::

### What just happened

When the runtime starts with a window it loads its default styles, then
every `.kstyle` sheet in `ui/` (none yet), then `ui/hud.kui`, and draws
the HUD over the 3D view every frame. kgui keeps its elements as entities
in a UI context of their own, separate from the game's ECS, so the HUD
never touches the simulation: replays and saves don't see it.

Each `bind` is resolved by name every frame:

1. `player` finds the entity named `player`. The runtime spawns the
   player under that name, with the fixed GUID `8100957003753586689`, at
   the entity named `player_start`.
2. `JacVitals` finds the component type of that name. It exists only once
   the game module has registered it, which is why the HUD needs
   `--modules`.
3. `health` finds the field, through the type's reflection: the same field
   description that the Inspector and saves use. Nested struct fields and
   the `x`, `y`, `z` and `w` of vectors can be named too, for example
   `player.KlyTransform.pos.y`.

The value is then formatted with `format`. A `format` can also be `@key`,
to take the text from a localised string table, with the value as the
plural count.

The credits line is there because the example's furniture comes from
KayKit packs under CC0, and the example says where. If you didn't install
the art packs (chapter 2), change or drop it.

## Optional: show when Jac is dead

The example stops there. A binding can also drive other properties than
the text with `bind-prop`: `visible` shows the element while the bound
value is non-zero. To show a line only while Jac is dead, add it to the
box:

```kdl
    text "You died" id="dead" bind="player.JacVitals.dead" bind-prop="visible" font-size=22 color="#d0e0ff"
```

The other `bind-prop` values are `text` (the default), `value` (a
slider), `enabled` and `checked`.

## Fonts

With no fonts of its own the HUD uses kgui's built-in fixed-width font,
which is what the example shows. To use your own, put `.ttf` or `.otf`
files in `ui/fonts/` (the runtime loads all of them as one fallback chain)
or pass them with `--font FILE` (up to four). Styles shared by several
elements go in `.kstyle` sheets in `ui/`, which load before the HUD; see
[A HUD with kgui](look/hud).

## Check your work

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player ~/projects/jac --modules
```

You should now see "Health 100" and "Deaths 0" in the top-left corner
over the intro, with the credits line under them. Walk through the portal
and into the pond: during the shift the health reads "Health 0", and once
Jac is up in the Spirit Hall it is back to "Health 100", with "Deaths 1".

The HUD isn't drawn with `--no-ui` or `--headless`.

## Troubleshooting

- **No HUD at all**: the file isn't at `ui/hud.kui`, you ran with
  `--no-ui` or `--headless`, or the layout didn't parse (the console logs
  the error with its line).
- **The credits show but the health and death counts don't**: the
  bindings find no value. The module isn't running (`--modules`), so the
  player has no `JacVitals`, or a name in the path is misspelt: paths are
  case-sensitive.
- **`klyto-player: can't read font FILE`**: a `--font` path is wrong.

## Next

- [11. The gameplay module](walkthrough/gameplay)
- [A HUD with kgui](look/hud)
