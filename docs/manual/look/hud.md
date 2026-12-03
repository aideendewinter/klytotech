---
title: A HUD with kgui
summary: Lay out a heads-up display in ui/hud.kui, bind it to component fields, style it with .kstyle sheets and give it your own fonts.
time: 30 minutes
needs: The example project (examples/jac); a game module you can build (see Your first game module)
---

Game UI in Klytotech is **kgui**, a retained-mode UI framework made for
players (the editor's own panels use Dear ImGui, which never ships in a
game). A HUD is a `.kui` file: a tree of boxes, texts, sliders and
images in KDL, laid out with a flexbox subset and styled by `.kstyle`
sheets. Its texts and sliders **bind** to reflected component fields, so
game code never touches the UI: it updates a component, and the HUD shows
the new value.

In this guide you read the example's HUD, then add a stamina bar driven
by a new component, a "you died" line that appears only while the player
is dead, a style sheet, and a font of your own.

## How the runtime loads UI

The player builds the game UI when it has a window (not with
`--headless`, and not with `--no-ui`):

| What | Where it comes from |
| --- | --- |
| The HUD | `ui/hud.kui` in the project, loaded once when the game starts |
| Style sheets | every `ui/*.kstyle`, loaded over the runtime's default look |
| Fonts | `--font FILE` on the command line (up to four), else every `ui/fonts/*.ttf` and `*.otf`, else kgui's built-in fixed-width font |
| Data | bindings read the game's ECS by entity name, component and field |

The UI nodes live in an ECS of their own, so the UI never changes
simulation state, saves, replays or the state hash. Escape (or a
gamepad's Start) toggles the generated options screen over the HUD; see
[Settings and performance](ship/performance).

:::warn
**The HUD shows in `klyto-player` only.** The editor's Play mode runs the
game without the game UI, and nothing reloads `hud.kui` or the `.kstyle`
sheets while the game runs: restart the player to see a change. There is
no layout editor panel either: `.kui` and `.kstyle` files are written by
hand. See [Known issues](reference/known-issues).
:::

## The example's HUD

`examples/jac/ui/hud.kui`:

```kdl
box id="hud" position="absolute" left=16 top=16 padding=8 gap=4 direction="column" {
    text id="health" bind="player.JacVitals.health" format="Health {0:.0}"
    text id="deaths" bind="player.JacVitals.deaths" format="Deaths {0}"
    text "Furniture and props: KayKit by Kay Lousberg (CC0), see CREDITS.md" id="credits" font-size=11 color="#e8e0d0b0"
}
```

- `box` is a container; `position="absolute"` with `left` and `top`
  anchors it 16 pixels from the top-left corner. `direction="column"`
  stacks its children with a `gap` of 4 pixels.
- Each `text` with `bind` shows a field: `player.JacVitals.health` is
  the entity named `player` (the runtime names the player it spawns that
  way), its `JacVitals` component, its `health` field.
- `format` is the text to show, with the value as `{0}`; `{0:.0}` prints
  it with no decimals. Without `format` the value is shown alone.
- A string argument (`text "Furniture ..."`) is fixed text. Any property
  that isn't reserved (`font-size`, `color`, `left`, ...) is an inline
  style.

`JacVitals` is registered by the example's game module
(`src/jac_game/jac_game.c`), which adds it to the player on first sight
and updates `health` and `deaths`.

:::steps
### Run the example with its game module
```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player examples/jac --modules
```

On Windows:

```powershell
$env:KLY_INCLUDE_DIR = "include"; zig-out\bin\klyto-player.exe examples\jac --modules
```

After the intro, the top-left corner shows `Health 100`, `Deaths 0` and
the credits line in small, translucent text.

### See the binding follow the game
Go through the portal to the Meadow and walk Jac into the pond past it
(the example's death zone). The world shifts to the Spirit world and
the HUD reads `Deaths 1`: the module changed
`JacVitals.deaths`, and the binding saw the new value.
:::

:::shot look-hud-example
The game window in the Entrance Hall with the example's HUD in the top-left corner: Health 100, Deaths 0 and the credits line
caption: The example's HUD, bound to the player's JacVitals.
:::

## What just happened

Every frame, after the ticks, the runtime runs the UI: bindings, then
styles, then layout, then transitions. Bindings are polled in the order
they were created and touch a node only when the bound value changed, and
layout reruns only for the parts of the tree that changed. The UI is drawn
after post-processing as a handful of batched quads, with text from
multi-channel signed distance field (MSDF) glyph atlases, so text stays
sharp at any size.

A binding whose entity or component doesn't exist yet (say, before the
player spawns or without `--modules`) simply waits: the text stays empty
until the path resolves.

## Add a stamina bar

:::steps
### Add the component
In the game module, add a `Stamina` component that the player gets on
first sight, draining while the player moves and refilling while they
stand still:

:::snippet snippets/look-hud-stamina.c#component
:::

:::snippet snippets/look-hud-stamina.c#system
:::

Register it in `kly_module_load` with `KLY_MODULE_REGISTER(ctx, Stamina)`
and register the system in the Update phase (the whole file is
`docs/manual/snippets/look-hud-stamina.c`). The module never refers to
the UI.

### Bind a bar and a label to it
Edit `ui/hud.kui`:

```kdl
box id="hud" position="absolute" left=16 top=16 padding=8 gap=4 direction="column" {
    text id="health" bind="player.JacVitals.health" format="Health {0:.0}"
    text id="deaths" bind="player.JacVitals.deaths" format="Deaths {0}"
    box class="meter" direction="row" gap=8 align-items="center" {
        text "Stamina" class="label"
        slider id="stamina" min=0 max=100 disabled=#true bind="player.Stamina.value"
        text bind="player.Stamina.value" format="{0:.0}"
    }
    text "Tired" id="tired" class="warning" bind="player.Stamina.tired" bind-prop="visible"
    text "You died" id="dead" class="warning" bind="player.JacVitals.dead" bind-prop="visible"
    text "Furniture and props: KayKit by Kay Lousberg (CC0), see CREDITS.md" id="credits" font-size=11 color="#e8e0d0b0"
}
```

A `slider` bound without `bind-prop` binds its value; `disabled=#true`
keeps the player from dragging it, so it serves as a bar. `bind-prop`
picks what a binding drives: `text` (the default for texts), `value`
(sliders), `visible`, `enabled` or `checked`. With `visible`, a value of
0 (or false) hides the node, and hidden nodes take no space in the
layout.

### Style it
Create `ui/hud.kstyle`:

```kdl
style "#hud" { background "#10141cc0"; radius 6 }
style "text" { color "#e8e8e8"; font-size 16 }
style ".label" { color "#b8c4d0" }
style ".meter slider" { width 160; accent "#7ac77a"; border-color "#ffffff30" }
style ".warning" { color "#ff7060"; font-size 20 }
```

A selector is compound selectors separated by spaces (a descendant
match). A compound is an optional node type (`box`, `text`, `image`,
`button`, `slider`, `list`, `scroll`, `edit`, `custom`, or `*`) followed
by any of `.class`, `#id` and a state (`:hover`, `:focus`, `:pressed`,
`:disabled`, `:checked`, `:selected`). The more specific rule wins (ids,
then classes and states, then types); equal ones fall back to sheet order,
then rule order, and a node's inline properties win over every sheet.
Properties may be child nodes, as here, or node properties
(`style "#title" font-size=32`).

A slider draws its track in `border-color`, the filled part in `accent`
and the knob in `color`.

### Play
Restart the player with `--modules`. A green bar under the health line
empties while you walk and refills while you stand; at 20 the `Tired`
line appears in red.
:::

:::compare look-hud-before look-hud-after
The game window in the Entrance Hall, before and after: the example's HUD, then the styled HUD with the stamina bar
caption: The HUD before and after the stamina bar and the style sheet.
:::

## Fonts and text

Put `.ttf` or `.otf` files in `ui/fonts/`. The runtime loads all of them,
sorted by file name, into one font called `default` whose fallback chain
is those faces in order: each character is drawn with the first face that
has it. So a Latin face first and a CJK or Arabic face after it covers
mixed text. For a run of the game you can name the files instead:

```sh
zig-out/bin/klyto-player examples/jac --font ui/fonts/MyFace-Regular.ttf --font ui/fonts/MyFace-CJK.otf
```

Text is shaped with HarfBuzz (kerning, ligatures, contextual forms) and
laid out with the Unicode bidirectional algorithm, so right-to-left and
mixed-direction text works (`rtl=#true` on a node sets its base direction).
Glyphs are generated on first use into atlas pages that only grow.

:::note
**One font per game, for now.** The `font` style property names a font,
but the runtime registers only `default`, so any other name falls back to
it: there are no per-node typefaces from a `.kui` yet. Without font files
kgui's built-in fixed-width font is used: a 16 by 16 grid of glyphs,
enough for plain ASCII.
`font-size`, `line-height`, `text-align` and `text-wrap` work with any
font.
:::

## Reference

### Node types

| Node | Kind | Notes |
| --- | --- | --- |
| `box` | container | flex layout of its children |
| `text` | leaf | a string argument or `text=`; `loc=` for a localized key |
| `image` | leaf | `texture=`, `u0` `v0` `u1` `v1`, `natural-width`, `natural-height` |
| `button` | container | a string argument becomes a text child; `on-click=` names its action |
| `slider` | leaf | `min`, `max`, `value`, `step` |
| `list` | container | its children are selectable items |
| `scroll` | container | scrolls its content |
| `edit` | leaf | a single-line text field, `max-len` |
| `custom` | leaf | `type=`, drawn by a registered custom type |

Reserved properties: `id`, `class`, `loc`, `on-click`, `disabled`,
`hidden`, `focusable`, `toggle`, `checked`, `rtl`, `nav-up`, `nav-down`,
`nav-left`, `nav-right` (`"#id"` of the focus neighbour), `bind`,
`bind-prop`, `format`, and the per-node data above. Everything else is a
style property.

### Style properties

| Group | Properties |
| --- | --- |
| Flex | `direction` (`column`, `row`, `column-reverse`, `row-reverse`), `wrap` (`nowrap`, `wrap`), `justify` (`start`, `end`, `center`, `space-between`, `space-around`, `space-evenly`), `align-items`, `align-self` (`auto`, `start`, `end`, `center`, `stretch`), `grow`, `shrink`, `basis`, `gap` |
| Size | `width`, `height`, `min-width`, `min-height`, `max-width`, `max-height` (pixels, or percent of the parent such as `"50%"`) |
| Spacing | `padding`, `margin` (one to four values, e.g. `padding "4 8"`), and their `-left`, `-top`, `-right`, `-bottom` forms |
| Position | `position` (`relative`, `absolute`), `left`, `top`, `right`, `bottom`, `inset`, `anchor-x`, `anchor-y`, `safe-area` |
| Look | `background`, `border-color`, `border-width`, `radius`, `color`, `accent`, `tint`, `opacity`, `overflow` (`visible`, `clip`, `scroll-y`, `scroll-x`) |
| Text | `font`, `font-size`, `line-height`, `text-align` (`start`, `center`, `end`, `left`, `right`), `text-wrap` |
| Transitions | `transition` (the properties that tween, e.g. `"background color"`), `transition-duration` (seconds), `transition-easing` (`linear`, `ease-in`, `ease-out`, `ease-in-out`) |

Colours are `"#rrggbb"` or `"#rrggbbaa"`. `color`, `accent`, `font`,
`font-size`, `line-height`, `text-align` and `text-wrap` are inherited
from the parent. Roots fill the screen; `safe-area=#true` keeps a node's
content inside the screen's safe-area insets.

### Bindings and formats

A binding path is `<entity name>.<Component>.<field>`, with more
`.field` steps for nested structs and `.x`, `.y`, `.z`, `.w` for vector
lanes (`player.KlyTransform.pos.y`). When several entities share the
name, the one with the lowest entity index is used, the same in every
run.

In `format`, `{0}` is the value and `{0:.2}` prints it with two
decimals; `{{` and `}}` are literal braces. A format starting with `@`
names a localized string instead, with the value as its plural count.

:::note
**What game modules can't do yet.** Game modules reach the runtime
through `KlyGameApi`, which has no UI calls: a module can't build nodes
from C, receive `on-click` actions, add string tables or open a screen of
its own. Drive the HUD through components and bindings as above. The C
builder (`kly_gui_build_begin`, `kly_gui_b_open`, `kly_gui_b_text`,
`kly_gui_b_bind`, ...), `kly_gui_load_kui`, world-space panels
(`kly_gui_panel_new`) and `kly_runtime_ui_set_event_handler` are there
for C code that embeds the runtime itself (as the character creator's
screen does; see [The character creator](look/characters)). The runtime
also loads no string tables of the project's, so a `loc=` key shows the
key itself.
:::

## Troubleshooting

**A bound text stays empty.** The path doesn't resolve yet: check the
entity name (`player` for the spawned player), the component's exact
name, and that its module is loaded (`--modules`; without it the log shows
`skipping unknown component` for the module's components in zone files).
A path with fewer than three parts logs
`kgui: binding path '...' must be entity.Component.field`.

**The HUD doesn't appear at all.** The game UI needs a window: check that
you didn't pass `--headless` or `--no-ui`, and that the file is exactly
`ui/hud.kui`. Parse errors are logged as `kgui: ui/hud.kui:LINE: message`,
for example `unknown node type 'label'`, `text can't have children`,
`bind-prop/format without bind` or `unknown bind-prop 'colour'`; the HUD
is then not built.

**A style sheet has no effect.** Errors in a sheet are logged as
`kgui: NAME:LINE: message` (`expected 'style', got '...'`,
`style needs a selector`). Check the selector's specificity: an inline
property in the `.kui` beats every sheet.

**`klyto-player: can't read font FILE`.** The path given to `--font`
doesn't exist (relative paths are from the current directory). A file
that isn't a font logs `runtime: UI font NAME did not load`.

## Next

- [10. The HUD](walkthrough/hud): the example's HUD in the walkthrough.
- [Components and systems](gameplay/components): the components a HUD
  binds to.
- [The character creator](look/characters): a full kgui screen embedded
  in a game.
- [Settings and performance](ship/performance): the options screen the
  runtime generates.
- [Credits and attribution](ship/credits): what the credits line is for.
