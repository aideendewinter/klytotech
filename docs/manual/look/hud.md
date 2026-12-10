---
title: A HUD with kgui
summary: Lay out a heads-up display in the UI Layout panel, bind it to component fields, style it, and watch it change in the running game.
time: 30 minutes
needs: The example project open in the editor (see Install and run the example)
---

Game UI in Klytotech is **kgui**: boxes, texts, sliders and images laid
out like web flexbox and styled with style sheets, a little like Unity's
UI Toolkit. Texts and sliders **bind** to component fields, so your
scripts never touch the UI: a script changes a field, and the HUD shows
the new value.

In this guide you look at the example's HUD, then add a stamina bar driven
by a new script, a "you died" line that appears only while the player is
dead, and a style sheet, watching each change in the running game.

:::shot look-hud-example
The game in the Entrance Hall with the example's HUD in the top-left corner: Health 100, Deaths 0 and the credits line
caption: The example's HUD, bound to the player's JacVitals.
:::

## How a HUD works

- The HUD is the layout `ui/hud.kui`. The game shows it over the 3D view
  from the moment it starts.
- Every style sheet in `ui/` (`.kstyle` files) applies to it.
- Fonts: every `.ttf` and `.otf` file in the project's `ui/fonts/`
  folder, else the engine's own font (Inter).
- A binding is a path `entity.Component.field`: `player.JacVitals.health`
  is the `health` field of the `JacVitals` component of the entity named
  `player`. The player the game spawns is always named `player`.

Two panels edit it: **UI Layout** edits a layout or a style sheet, and
**UI Preview** draws the layout with the project's style sheets and
fonts. While the game runs, it reloads the HUD and its style sheets
whenever one of them is saved.

The UI never changes the game's state, so it can't break a replay or a
saved game. **Escape** (or a gamepad's Start) opens the options screen
the engine makes for every game; see [Settings and
performance](ship/performance).

## The example's HUD

:::steps
### Open the layout
Choose **View > UI Layout**. Click **Open a UI file...** and choose
`ui/hud.kui`. The tree shows the widgets:

- `box #hud`, the panel in the top-left corner;
- `text #health` and `text #deaths`, each with a link icon: they are
  bound to `JacVitals`;
- `text #credits` with the credits line.

### Preview it
Choose **View > UI Preview**. The HUD is drawn at the **Resolution** you
pick: **Panel size** (the panel's own size, the default), 1280 x 720,
1920 x 1080 or 1024 x 768. The editor has no running game, so bound texts show the field's name:
`Health <health>`. Click a widget in the preview to select it in UI
Layout.

### Read a widget
Select `text #health` in the tree. Under **Binding**, `bind` is
`player.JacVitals.health` and `format` is `Health {0:.0}`: the text to
show, where `{0}` is the value and `{0:.0}` prints it with no decimals.
Select `box #hud`: under **Style**, `position` `absolute` with `left` and
`top` 16 pins it 16 pixels from the corner, and `direction` `column`
stacks its children with a `gap` of 4.

### Play
Press **Play > Play** (F5). After the intro, the corner of the game shows
`Health 100`, `Deaths 0` and the credits line. Go through the portal to
the Meadow and walk Jac into the pond: the world shifts to the Spirit
world, and the HUD reads `Deaths 1`. The script changed `deaths`, and the
binding showed the new value.
:::

## Add a stamina bar

:::steps
### Write the Stamina script
Choose **File > New Script...**, type `Stamina` and press Enter.
Replace the script's text in the **Code** panel with:

:::snippet snippets/look-hud-stamina.c#script
:::

Press **Ctrl+S**. The editor builds the script. Stamina belongs on the
player, which the line `.player = true` takes care of, so it doesn't go
on anything in the scene.

### Add a row for the bar
Back in **UI Layout** on `ui/hud.kui`, select `box #hud` in the tree and
click **Add > box**. The new box goes inside `#hud`, at the end; click
the **Move up** button once so it sits above `text #credits`. Set
its `class` to `meter`. Under **Style**, use **Add property** to add
`direction` (set it to `row`), `gap` (8) and `align-items` (`center`).

### Add a label and the bar
With the new box selected, click **Add > text** and set its **Text** to
`Stamina` and its `class` to `label`. Then click **Add > slider**: it
goes after the label, in the same row.

### Bind the bar
With the slider selected, click **Pick field**. Leave **Entity** at
`player`, then choose **Stamina > value**. The editor fills in `bind` and
a `format`; clear the `format` field (a bar has no text) and set
`bind-prop` to `value`. Add the **Style** property `width` (160).

### Add the warnings
Select `text #deaths` and click **Add > text**: the new text goes right
after it. Set its **Text** to
`Tired`, its `class` to `warning`, then **Pick field** > **Stamina >
tired**, clear `format` and set `bind-prop` to `visible`. Add one more
text the same way, `You died`, class `warning`, bound to **JacVitals > dead** with
`bind-prop` `visible`. A text bound with `visible` shows only while the
value is true (or not 0); hidden widgets take no space.

### Style it
Click **New style**, keep the name `hud` and click **Create**: the editor
creates `ui/hud.kstyle` and opens it. Type a selector in the box and click
**Add rule**, then add the rule's properties with **Add property**:

| Selector | Properties |
| --- | --- |
| `#hud` | `background` a dark, half-transparent blue; `radius` 6 |
| `.label` | `color` a pale grey-blue |
| `.meter slider` | `accent` green (the filled part); `border-color` faint white (the track) |
| `.warning` | `color` red; `font-size` 20 |

### Play
Press F5 and walk around. The green bar empties while you walk and
refills while you stand; near empty, `Tired` appears in red.
:::

:::compare look-hud-before look-hud-after
The game in the Entrance Hall, before and after: the example's HUD, then the styled HUD with the stamina bar
caption: The HUD before and after the stamina bar and the style sheet.
:::

### Change it while the game runs

Keep the game running and change something in UI Layout, such as the
`.warning` rule's `font-size`. The panel saves the file when you let go
of the control, and the game reloads the HUD within half a second. A
script change (Ctrl+S in the Code panel) reloads too, keeping the
player's stamina.

## Style sheets

A rule's selector picks widgets like CSS:

- a widget type (`box`, `text`, `image`, `button`, `slider`, `list`,
  `scroll`, `edit`, or `*`), a `.class`, an `#id`, and a state
  (`:hover`, `:focus`, `:pressed`, `:disabled`, `:checked`,
  `:selected`), combined as in `button.primary:hover`;
- several, separated by spaces, match a widget inside another
  (`.meter slider`).

The more specific rule wins (ids, then classes and states, then types).
A property set on the widget itself in UI Layout beats every style sheet.

| Group | Properties |
| --- | --- |
| Layout | `direction` (`column`, `row`, ...), `wrap`, `justify`, `align-items`, `align-self`, `grow`, `shrink`, `basis`, `gap` |
| Size | `width`, `height`, `min-width`, `min-height`, `max-width`, `max-height` (pixels, or a percentage of the parent such as `50%`) |
| Spacing | `padding`, `margin` (one to four values, `4 8`), and their `-left`, `-top`, `-right`, `-bottom` forms |
| Position | `position` (`relative`, `absolute`), `left`, `top`, `right`, `bottom`, `inset`, `anchor-x`, `anchor-y`, `safe-area` |
| Look | `background`, `border-color`, `border-width`, `radius`, `color`, `accent`, `tint`, `opacity`, `overflow` |
| Text | `font`, `font-size`, `line-height`, `text-align`, `text-wrap` |
| Animation | `transition` (which properties ease to a new value, e.g. `background color`), `transition-duration` (seconds), `transition-easing` |

Colours are `#rrggbb` or `#rrggbbaa`. Text colour, font and text settings
pass down to the widgets inside. A slider draws its track in
`border-color`, the filled part in `accent` and the knob in `color`.

## Bindings and formats

- A path is `entity.Component.field`, with more steps for parts of a
  field: `player.KlyTransform.pos.y`. If several entities share the name,
  the game always uses the same one.
- **Pick field** lists every component the project knows, with its
  fields; **Entity** sets the entity name it writes.
- `bind-prop` is what the binding drives: `text` (the default), `value`
  (a slider's position), `visible`, `enabled` or `checked`.
- In `format`, `{0}` is the value, `{0:.2}` prints two decimals, and `{{`
  and `}}` are literal braces.

A binding whose entity or component doesn't exist yet (before the player
appears, say) waits: the text stays empty until it does.

## What a widget does

Under **Behaviour**, UI Layout lists the widget's runtime settings for its
type, each with its own control:

- every widget: **On click** (an action name your script reads),
  **Hidden**, **Disabled**, **Focusable**, **Toggle**, **Checked** and the
  **Focus up / down / left / right** targets (`#id`) for keyboard and
  gamepad;
- a slider: **Min**, **Max**, **Value** and **Step**;
- an image: **Image**, picked from the project's image assets, and the
  part of it to show (**U0** to **V1**);
- a text, button or edit field: **Loc key**, the text's key in the string
  tables (below); an edit field also has **Max length**.

## Translations

The text of a widget with a **Loc key** comes from a string table: one
file per language in `ui/strings/`.

:::steps
### Make a table
In UI Layout, click **New strings**, type the language code (`en`, `fr`,
`pt-BR`) and its name, and click **Create**.

### Add keys
Type a key such as `menu.play` and click **Add**, then type its text in
the **Text** column. A second language's table shows the first one's text
beside each key, with the keys it still lacks.
:::

UI Preview shows the open table's text. In the game, **Options >
Interface > Language** picks the language; a key missing from it shows
the English text (or the first table's), and a key in no table shows
itself. The file format is in [Reference >
Formats](reference/formats#kstrings).

## Scripts and the UI

A script can show and hide layouts, read and write widgets and react to
clicks, with the calls in `kly/script.h`:

```c
/* in a script's on_update */
if (kly_ui_clicked(s, "game.pause")) kly_ui_show(s, "pause");   /* ui/pause.kui */
if (kly_ui_clicked(s, "game.resume")) kly_ui_hide(s, "pause");
kly_ui_set_text(s, "score", "42");
float volume = kly_ui_value(s, "volume", 1.0f);                 /* a slider */
```

A click or a change reaches the scripts on the next tick, and replays
record it, so a replay plays the same. `kly_open_character_creator` opens
the player character creator for an entity; when the player presses
**Done**, the entity has the new look and `kly_character_created` is true
for one tick. `kly_set_look` gives a character entity the look of a
`.kchar` asset, and `kly_copy_look` another character's look.

## Fonts

Click **Add font** in UI Layout and pick `.ttf` or `.otf` files: the
editor copies them into the project's `ui/fonts/` folder (**Import
Assets** and files dropped on the editor go there too). The game loads them
all, in file-name order, as one font: each character is drawn with the
first file that has it, so a Latin font first and a CJK or Arabic font
after it covers mixed text. Without font files the game uses Inter, which
ships with the engine.

Text is shaped properly (kerning, ligatures, joined scripts) and
right-to-left text works. It stays sharp at any `font-size`.

:::note
**One font per game, for now.** The `font` property names a font, but
the game only has the one made from `ui/fonts/`, so there are no
per-widget typefaces yet.
:::

The `.kui` and `.kstyle` file formats are in [Reference >
Formats](reference/formats#kui).

## Troubleshooting

**A bound text stays empty.** The path doesn't resolve: check the entity
name (`player` for the player), the component's exact name, and that its
script built (the **Problems** panel lists errors). A path with fewer
than three parts logs `kgui: binding path '...' must be entity.Component.field`.

**The HUD doesn't appear.** The file must be exactly `ui/hud.kui`. If it
can't be read, the **Console** shows `kgui: ui/hud.kui:LINE: message` and
UI Preview shows the error.

**A style rule has no effect.** Check the selector, and that the widget
doesn't set the same property itself: a widget's own property beats every
style sheet. Errors in a sheet are logged as `kgui: NAME:LINE: message`.

**A font file is ignored.** The **Console** shows
`runtime: UI font NAME did not load`: the file isn't a font the engine can
read.

## Next

- [10. The HUD](walkthrough/hud): the example's HUD in the walkthrough
- [Components and systems](gameplay/components): the components a HUD
  binds to
- [Settings and performance](ship/performance): the options screen every
  game gets
- [Credits and attribution](ship/credits): what the credits line is for
- See the reference: [UI Layout and UI Preview](editor-tools/ui-layout)
