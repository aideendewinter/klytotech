---
title: Drive the editor from a step file
summary: klyto-drive runs the editor without a window and performs a plain-text list of UI steps against it (clicks on named controls, typing, keys, drags, menus), for recipes that prove a task can be done in the editor, and for automated checks.
---

`klyto-drive` starts the real editor offscreen and performs a list of
steps written in a text file, the way a person would with the mouse and
the keyboard: it clicks named controls, types into fields, presses keys,
drags, turns the mouse wheel and opens menus. A step file therefore reads
as a recipe, and a step that can't be written means the editor has no way
to do it from its UI.

It is installed next to the editor (`bin/klyto-drive`, `zig-out/bin/` in a
source checkout). It never opens a window: it clears `DISPLAY` and
`WAYLAND_DISPLAY`, sets `KLY_HEADLESS=1` (for the processes the editor
starts too: play mode, game builds, a built game you run) and renders on
the GPU offscreen. Mesa's lavapipe works; without any Vulkan device the
editor still runs, and `shot` steps are skipped.

## Command line {#cli}

```text
klyto-drive STEPS [--project DIR] [--out DIR] [--size WxH] [--set NAME=VALUE]...
            [--config DIR] [--projects DIR] [--settle N] [--no-gpu] [--no-game-modules]
            [--dry-run] [--verbose]
klyto-drive --anchors [PREFIX] [--project DIR] [--size WxH]
klyto-drive --version | --help
```

| Argument | Default | What it does |
| --- | --- | --- |
| `STEPS` | required | The step file. |
| `--project DIR` | none | Used instead of the folder of every `start` step. When no step starts the editor, it starts on `DIR` before the first step. |
| `--out DIR` | `drive-out` | Where `shot` steps and the failure shot write their PNG files. |
| `--size WxH` | `1600x900` | The editor's size in pixels. |
| `--set NAME=VALUE` | | A variable for `${NAME}` in the step file. May be repeated. |
| `--config DIR` | `OUT/config`, emptied first | The editor's preferences folder (recent projects, theme). The default starts every run from the editor's defaults. |
| `--projects DIR` | `OUT/projects` | The location the welcome screen suggests for a new project. |
| `--settle N` | 3 | Frames the editor runs after each action. |
| `--no-gpu` | off | Build frames without rendering. `shot` steps are skipped. |
| `--no-game-modules` | off | Don't build or host the project's scripts and game modules. |
| `--dry-run` | off | Read the step file (and its includes), report errors, and stop. With `--verbose`, list the steps. |
| `--verbose` | off | Print each step as it runs. |
| `--anchors [PREFIX]` | | Start the editor (on `--project`, else the welcome screen), print the anchors on screen (those starting with `PREFIX`), and exit. |

In a source checkout, `zig build drive -- ARGS` builds it and runs it,
and `tools/drive.sh ARGS` does the same from any folder with the display
variables removed. Relative paths in the arguments are relative to the
folder you run it in. Run that way, **Build Game** in the driven editor
uses the checkout's players and licences in `zig-out` (build them with
`zig build players`) unless `KLY_PLAYERS_DIR` and `KLY_LICENSES_DIR`
name others.

Exit codes: `0` every step passed, `1` a step failed, `2` a usage error or
an error in the step file.

## Step files {#format}

One step per line: a verb, then its arguments, separated by spaces.

- `"double quotes"` keep spaces in an argument; inside them `\"`, `\\`,
  `\n` and `\t` are a quote, a backslash, a new line and a tab.
- `#` at the start of a word begins a comment to the end of the line
  (`Browse...##open` is one word). Blank lines are ignored.
- `${NAME}` is replaced by a variable: `STEPS_DIR` (the folder of the file
  it is written in), `OUT` and `PROJECTS` (the output and projects
  folders), and any `--set NAME=VALUE`. `$$` is a dollar sign. An unknown
  name is an error.
- Relative paths in `start` and `include` are relative to the file they
  are written in.

```text
# A new project, an entity renamed in the Inspector, saved.
start-welcome
click "Project name"
type "Axiom"
click "First Person"
click "Create Project"
wait-until crumb.zone

menu "Edit/Create Entity"
click inspector.name
key CTRL+A
type "Beacon"
key ENTER

key CTRL+S
expect-saved
quit
```

## Anchors {#anchors}

Steps find controls by their **anchor**: the name each widget of the
editor records with its place on screen every frame. Most anchors are the
control's text (`Create Project`, `Project name`, `First Person`); a
label that starts with an icon is also found by its text alone; a label
written `Text##id` is found by `Text##id` and by `Text`. Others are
dotted names:

| Anchor | What it is |
| --- | --- |
| `File`, `Edit`, `View`, `Zone`, `Play`, `Tools`, `Help` | The menu bar's menus. |
| `file.save`, `edit.create_entity`, ... | A menu item, by its command's name (while its menu is open). |
| `view.panel.NAME` | A panel's item in the View menu. |
| `panel.NAME` | A panel's window (`panel.Inspector`). |
| `crumb.project`, `crumb.world`, `crumb.zone`, `status.zone` | The toolbar's breadcrumb and the status bar. |
| `welcome.browse_open`, `welcome.browse_location` | The welcome screen's **Browse...** buttons. |
| `inspector.name` | The selected entity's name field. |
| `inspector.field.COMPONENT.FIELD` | A field of a component in the Inspector (`inspector.field.KlyTransform.scale`); vector fields add `.X` (the axis label, a drag handle) and `.X.value` (the number). Struct members and list elements put their path before the field (`bindings/[0]/`). |
| `inspector.add_component`, `inspector.add_component.search` | **Add Component** and its search field. |
| `prompt.path`, `prompt.path.text`, `prompt.path.ok`, `prompt.path.cancel` | The editor's own path prompt (below). |
| `prompt.unsaved`, `prompt.save`, `prompt.discard`, `prompt.cancel` | The unsaved-changes prompt. |
| `outliner.*`, `console.*`, `tl.*`, `dope.*`, ... | Panels' own controls (`klyto-drive --anchors` lists them). |

To find a name, run `klyto-drive --anchors` (optionally with
`--project DIR` and a prefix), or put `list-anchors [PREFIX]` in a step
file where you need it. It prints each anchor with its rectangle, marks
the ones scrolled out of view, and shows the value of fields:

```text
inspector.name                                    1265   317   327   23  = "Beacon"
inspector.field.KlyTransform.scale.X.value        1318   409    69   23  = "2.500"
```

A step whose anchor isn't on screen waits up to 30 frames for it, then
fails with the closest names on screen.

## Text, keys and paths {#text}

`type` sends text to the field that has the keyboard, as typing does; it
fails when no field has it. Click a text field first. A number field is a
drag control: double-click it (`dclick`) to type a number, then press
`ENTER`. A click puts the cursor in a field without selecting its text:
`key CTRL+A` selects it so the typed text replaces it.

`key` presses keys one after another. A key is a name with optional
modifiers joined by `+`: `CTRL`, `SHIFT`, `ALT`, `SUPER` (also `CMD`).
Names: `A`-`Z`, `0`-`9`, `ENTER`, `ESC`, `TAB`, `SPACE`, `BACKSPACE`,
`DELETE` (`DEL`), `INSERT`, `HOME`, `END`, `PAGEUP`, `PAGEDOWN`, `UP`,
`DOWN`, `LEFT`, `RIGHT`, `F1`-`F12`, and the key names of input bindings
(`Period`, `Minus`, `KP_Enter`, ...). Case doesn't matter.

There are no system file dialogs: wherever the editor would show one
(**Browse...**, **Open Project...**, **Import Assets...**, the Build Game
output folder), it shows its own **Choose a path** prompt with the
keyboard in its text field. Type the path and press OK:

```text
click welcome.browse_location
wait-until prompt.path.text
key CTRL+A
type "${PROJECTS}"
click prompt.path.ok
```

## Steps {#steps}

Steps that act on the editor's UI:

| Step | What it does |
| --- | --- |
| `click ANCHOR` | Moves the mouse to the middle of the control and clicks the left button. |
| `dclick ANCHOR` | Double-clicks it. |
| `rclick ANCHOR` | Clicks the right button (context menus). |
| `hover ANCHOR` | Moves the mouse over it and waits half a second (tooltips, submenus). |
| `type "TEXT"` | Types the text into the field that has the keyboard. |
| `paste FILE` | Puts the file's text on the clipboard and presses Ctrl+V, as a person pasting it would: for whole scripts in the Code panel, where typing would add the panel's own indentation to every line. FILE is relative to the step file. Click the field (or the code) first. |
| `key KEY [KEY...]` | Presses each key or combination: `key CTRL+S`, `key DOWN DOWN ENTER`. |
| `drag FROM TO` | Drags with the left button from the middle of one control to the middle of another (assets onto the viewport, nodes, gizmo handles). |
| `drag-xy X0 Y0 X1 Y1` | Drags between two points of the window, in pixels from its top left. |
| `scroll-to ANCHOR` | Turns the mouse wheel over the control's panel until the control is in view. |
| `scroll ANCHOR NOTCHES` | Turns the wheel over a control: positive away from you (up, or zooming in the viewport). |
| `menu "Menu/Item"` | Opens a menu of the menu bar and clicks an item, through submenus (`"File/Open Recent/Axiom"`). Items are matched by their text without the icon, case and a trailing `...`, or by command name. |
| `hold KEY TICKS` / `hold KEY SECONDSs` | Holds a key down while the game in Play runs that many ticks, or for that long in real time, then lets go: walking (`hold W 60`). A game runs at its own pace, slower on a slow machine, so count ticks to repeat a playtest closely (input reaches the game a tick or two late). |
| `look DX DY` | Moves the mouse by DX, DY pixels over the running game, in ten small motions: turning and looking up and down (`look 100 0` turns right). |

Steps that start, wait and check:

| Step | What it does |
| --- | --- |
| `start PROJECT_DIR` | Starts the editor on a project. |
| `start-welcome` | Starts the editor on the welcome screen. |
| `wait N` / `wait Ns` | Runs N frames, or N seconds (`wait 2.5s`). |
| `wait-until ANCHOR [LIMIT]` | Runs frames until the anchor is on screen. `LIMIT` is frames (default 600) or seconds (`30s`). |
| `wait-gone ANCHOR [LIMIT]` | Runs frames until the anchor is gone (a prompt closed). |
| `wait-ticks TICKS` | Runs frames until the game in Play has run that many more ticks (waiting for a game still starting): a pause in a playtest that lasts as long in game time on every machine. |
| `wait-build [SECONDSs]` | Runs frames until script and module builds, zone generators and a game build have finished, then waits for asset cooking (default `600s`). It reads the state the Problems and Build Game panels show. |
| `shot NAME` | Writes the editor's current frame to `OUT/NAME.png`. |
| `expect-anchor ANCHOR` | Fails unless the anchor is on screen (waiting up to 30 frames). |
| `expect-no-anchor ANCHOR` | Fails if it is. |
| `expect-text ANCHOR "TEXT"` | Fails unless the control shows the text: a field's value (text, a number as drawn, a list's choice, `true`/`false`), or for a text anchor its name. |
| `expect-message "TEXT"` | Fails unless the prompt or notification shown contains the text. |
| `expect-no-problems` | Fails if the Problems panel lists any problem. |
| `expect-saved` | Fails if the project has unsaved changes (the title's `*`), listing them. |
| `list-anchors [PREFIX]` | Prints the anchors on screen (to standard output). |
| `include FILE [NAME=VALUE...]` | Performs the steps of another file here. Each `NAME=VALUE` is a variable, `${NAME}`, inside that file only: one file can place a door, a wall and a plinth with different values. Quote the whole argument when its value has spaces (`"AT=1 2"`). |
| `quit` | Closes the editor's window, as its close button does. With unsaved changes the editor asks first: answer with `click prompt.save` or `click prompt.discard`. Saving is a step of its own (`key CTRL+S`, `menu "File/Save"`). |

## Failures {#failures}

The first step that fails stops the run with exit code 1. The message
names the file and line, the step as written and why; when an anchor
isn't found it lists the closest names on screen. The editor's frame at
that moment is written to `OUT/failure.png`.

```text
axiom.steps:14: step failed: click "Create Projekt"
  no anchor 'Create Projekt' in the editor's UI
  closest of the 61 anchors in this frame:
    Create Project
    ...
  the editor at that moment: drive-out/failure.png
```

Errors in the step file itself (an unknown step, a wrong number of
arguments, an unclosed quote, an unknown key or variable) are reported
the same way before the editor starts, with exit code 2. `--dry-run`
checks a file without running it.

Runs are deterministic: the editor runs a fixed 1/60 s per frame and
starts from fresh preferences. Waits given in seconds and `wait-build`
follow real time, because builds do.

## Next

- [Command line](reference/cli): the editor's and the other tools' flags.
- [Menus](editor/menus) and [Keyboard shortcuts](editor/shortcuts): what the steps reach.
