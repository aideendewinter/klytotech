---
title: UI Layout and UI Preview
summary: Every control of the UI Layout panel - layouts, widgets, bindings, behaviour and style properties, style sheets, string tables and fonts - and the UI Preview.
---

The **UI Layout** panel edits your game's menus and HUD: **layouts**
(`ui/*.kui`, trees of widgets), **style sheets** (`ui/*.kstyle`, rules
like CSS), **string tables** (`ui/strings/<language>.kstrings`, the
translated text) and the **fonts** in `ui/fonts/`. The **UI Preview**
panel draws the layout as the game will. Together they play the part of
Unity's UI Builder. The guide is [A HUD with kgui](look/hud).

:::shot tools-ui-layout
The UI Layout panel on the example's ui/hud.kui with a text widget selected, its Binding and Style sections, beside the UI Preview showing the HUD at 1280 x 720 with the widget outlined
caption: UI Layout and UI Preview.
:::

## Open it

- Double-click a `.kui`, `.kstyle` or `.kstrings` file in the **Assets**
  panel: it opens in UI Layout, and the UI Preview opens beside the
  viewport (unless the game is playing).
- **View > UI Layout**, **View > UI Preview**.

UI Layout opens on the right.

## Files

The top row of the panel:

| Control | What it does |
| --- | --- |
| **New layout** | Asks for a **Name** (default `hud`) and makes `ui/<name>.kui` with one `box` whose id is the name. *The runtime shows ui/hud.kui* over the 3D view. |
| **New style** | Asks for a **Name** and makes an empty `ui/<name>.kstyle`. Every style sheet in `ui/` loads before the HUD. |
| **New strings** | Asks for a **Language** code (`en`, `fr`, `pt-BR`: letters, digits, `-` and `_`, up to 16) and makes `ui/strings/<code>.kstrings`. |
| **Add font** | Copies `.ttf` or `.otf` files into `ui/fonts/`. They make up the game UI's font, `font="default"` in styles. |
| File list | Opens a layout, style sheet or string table. Lists the files directly in `ui/` and in `ui/strings/`. |

None of these overwrite a file that exists. If a file doesn't parse, the
panel shows *line N: message (fix the file; the editor won't change it)*
and nothing else.

## Layouts

### The widget tree

| Control | What it does |
| --- | --- |
| **Add** | Adds a widget: **box**, **text**, **image**, **button**, **slider**, **list**, **scroll**, **edit** or **custom** (a widget your game draws: set its **Custom Type** under Behaviour). Inside the selected widget when it is a container (box, button, list, scroll), else after it; with nothing selected, at the end. |
| **Move up**, **Move down** | Move the selected widget among its siblings. |
| **Move out** (left arrow) | Moves the selected widget out of its parent, to just after it. |
| Bin button | Deletes the selected widget and its children. **Del** does the same while UI Layout or UI Preview has focus. |
| The tree | Every widget as *kind #id "text"*, with a link mark when it is bound. Click to select; drag its bottom edge to make the list taller. Drag a row onto a container (box, button, list, scroll) to move the widget inside it, at the end; onto any other widget to move it just after that one. A widget can't go inside itself or its own children (*A widget can't go inside itself or its own children*). |

### Widget

For the selected widget:

| Field | What it does |
| --- | --- |
| **Text** | The text (text, button and edit widgets). |
| **ID** | The widget's id: what scripts (`kly_ui_set_text(s, "score", ...)`), bindings and style rules (`#score`) use. |
| **Class** | Classes for style rules (`.row`). |

### Binding

A binding shows a field of a component, updated every tick, with no code.

| Field | What it does |
| --- | --- |
| **Bind** | The field: `entity.Component.field`, such as `player.JacVitals.health`. |
| **Format** | The text, with `{0}` for the value: `Health {0}`. |
| **Bind Prop** | What the value sets: **text** (default), **value**, **visible**, **enabled** or **checked**. |
| **Pick field** | Lists every component and its fields; choosing one fills **Bind** (on the entity in **Entity**, `player` by default) and a **Format**. |

### Behaviour

Shown for the widget kinds they apply to. Every field's raw name shows
when you hover it.

| Field | Widgets | What it does |
| --- | --- | --- |
| **Loc Key** | text, button, edit | A string table key: the text follows the player's language. |
| **On Click** | all | The name a script hears with `kly_ui_clicked`. |
| **Image** | image | The picture, from your assets. |
| **Texture ID**, **U0**, **V0**, **U1**, **V1** | image | A texture by number, and the part of it to show. |
| **Natural Width**, **Natural Height** | image | The image's own size. |
| **Min**, **Max**, **Value**, **Step** | slider | Its range, value and step. |
| **Max Length** | edit | How many characters it takes. |
| **Hidden**, **Disabled** | all | Not shown; shown but not usable. |
| **Focusable** | all | Can take keyboard and gamepad focus. |
| **Toggle**, **Checked** | all | A button that stays down, and whether it is. |
| **No Hit** | all | Clicks pass through it. |
| **Takes The Wheel** | all | Takes the mouse wheel. |
| **Right To Left** | all | Lays out right to left. |
| **Focus Up**, **Focus Down**, **Focus Left**, **Focus Right** | all | The widget (`#id`) focus moves to with the d-pad or arrows. |

### Style

The widget's own style properties, one row each, with a bin button to
remove it. **Add property** lists every property not yet set:

- Layout: `direction`, `wrap`, `justify`, `align-items`, `align-self`,
  `grow`, `shrink`, `basis`, `gap`, `width`, `height`, `min-width`,
  `min-height`, `max-width`, `max-height`.
- Spacing: `padding`, `margin`, and each side (`padding-left` ...).
- Placement: `position`, `left`, `top`, `right`, `bottom`, `inset`,
  `anchor-x`, `anchor-y`, `safe-area`, `overflow`.
- Look: `background`, `border-color`, `border-width`, `radius`, `color`,
  `accent`, `tint`, `opacity`.
- Text: `font`, `font-size`, `line-height`, `text-align`, `text-wrap`.
- Animation: `transition`, `transition-duration`, `transition-easing`.

Colours get a colour picker, numbers a drag field, on/off properties a
check box, properties with a fixed set of values (`direction`, `wrap`,
`justify`, `align-items`, `align-self`, `position`, `overflow`,
`text-align`, `transition-easing`) a list of those values, and everything
else a text field. **Add property** starts a property with a fixed set of
values at its first value. The meanings are in [File formats](reference/formats#kui).

## Style sheets

| Control | What it does |
| --- | --- |
| Selector field and **Add rule** | Adds a rule for a selector such as `#hud`, `text` or `.row:hover` (or selects it if it exists). |
| The rules | Every rule, as `style <selector>`. Click to select. |
| **Remove the rule** | Removes the selected rule. |
| Properties | The rule's properties, with **Add property**, as for a widget's style. |

## String tables

The panel says which language the table is for.

| Control | What it does |
| --- | --- |
| Key field and **Add key** | Adds a key such as `menu.play`; its text starts as the key. |
| **Key** | The key, used by **Loc Key** and `kly_ui_set_loc`. |
| **Reference** | The same key's text in the reference table (`en`, or the first), when another table is open. |
| **Text** | The text in this language. Keys only the reference has show *missing: falls back*; type to add them. Emptying a text removes the key. |
| Bin button | Removes the key. |

## Saving and undo

Every change is one undo step and is written to the file straight away:
no Save needed. A drag or a typed value is one step when you let go.
The editor writes the file in its own layout, so comments in it are
lost; nodes it doesn't know are kept.

## UI Preview

| Control | What it does |
| --- | --- |
| **Resolution** | **Panel size**, **1280 x 720** (default), **1920 x 1080** or **1024 x 768**. Scaled to fit, keeping its shape. |
| Status | The layout shown (the open one, else `ui/hud.kui`), or an error. |
| The preview | The layout with every style sheet and font, in the reference language, with its images drawn from their files. Click a widget to select it in UI Layout; it is outlined. |

Bound text shows the field's name in place of its value (`<health>`).

## Limitations

- UI files can't be renamed or deleted, and fonts removed, from the panel.
- The preview uses all fonts as one family, draws images over the boxes
  that follow them (not between them), and has no safe-area, scale or
  language choice, no hover states and no zoom.

See [Known issues](reference/known-issues).

## See also

- [A HUD with kgui](look/hud), [The HUD](walkthrough/hud).
- [Scripting reference](gameplay/scripting#game-ui).
