---
title: Editor extensions
summary: Add your own tools to the editor - a panel, an undoable command with a hotkey, and a node graph type with validation - and learn what extensions can't do yet.
time: 45 minutes
needs: Your first script (gameplay/first-module); comfortable with C and a terminal
---

Scripts make your game; **extensions** make your tools. An extension is a
C library the editor loads at startup that adds panels, menu commands,
custom Inspector drawing, asset types, viewport tools and node-graph types:
a quest editor, a dialogue graph, a level checklist. They are the editor's
equivalent of Unity's editor scripts or a Godot editor plugin, and they
reload when you rebuild them while the editor runs.

This is the advanced end of Klytotech: extensions are built outside the
editor, with the C compiler that comes with it, and they talk to the editor
through `KlyEditorApi` (`kly/editor_ext.h`, see [C API](reference/api)).

In this guide you first look at the example extension that ships with the
engine, then write your own, `notes`:

- a **Level Notes** panel with a text field and a button;
- a command, **Tools > Note the Selected Entity** (Ctrl+F8), whose effect
  you can undo with Ctrl+Z;
- a **dialogue** graph type with Start, Line, Choice and End nodes and a
  rule that flags lines without text.

:::warn
**License.** An editor extension is a tool built on the engine. Klytotech's
linking exception covers games, and says tools such as editors or editor
extensions "are not Games unless they are distributed solely as part of a
Game". An extension you distribute on its own is therefore covered by the
GPLv3, like the editor. Extensions you use in-house, or ship only inside
your game, aren't affected. See [The license, explained](ship/license).
:::

## The example extension

:::steps
### Start the editor
Klytotech comes with an example extension. Open the example project
(**Open the Example** on the welcome screen). At startup the editor loads
every library in the `extensions` folder of its install, and a toast says
`Extension kly_ext_example loaded` (`libkly_ext_example` on Linux).

### Open the Extensions panel
Open **View > Extensions**. It lists each extension with its generation
and path, then the asset types extensions registered.

:::shot gameplay-extensions-panel
The Extensions panel listing libkly_ext_example at generation 1 with its path, and under Asset types a Quest entry for .kquest files
caption: The example extension, loaded from the install's extensions folder.
:::

### Try what it adds
- The **Quest Browser** panel (View menu) with a counter and a
  **Bump counter (undoable)** button: press it, then Ctrl+Z.
- **Tools > New Quest Graph** opens a new quest graph in the **Graph**
  panel.
- A custom inspector for `KlyTransform` and a widget for
  `KlyPlayerStart.move_speed`, a `.kquest` asset type, and a **Quest
  marker** viewport tool.

:::shot gameplay-quest-browser
The Quest Browser panel: heading Quests, the text "Example extension, generation 1", a New quest graph button, a counter reading 1 and a Bump counter (undoable) button
:::

### Build a quest graph
In the Graph panel, right-click or press Space to search for a node and
add it; drag from an output pin to an input pin to link them. Add an
Objective, a Reward and an End and link them in that order. The toolbar
counts errors (here two: the example's rule "a quest needs a Start node",
and the Objective's `prev` input, which is required and unlinked). Add a
Start and link its `next` to the Objective: the toolbar says `valid`.

:::compare gameplay-quest-graph-error gameplay-quest-graph
The Graph panel on a quest graph: without a Start node the toolbar reports errors; with a Start node linked in front it reads valid
caption: Validation rules run as you edit.
:::

Other controls: middle-drag pans, the wheel zooms, double-clicking a link
adds a reroute point, Delete removes the selection, Ctrl+C / Ctrl+V copy
and paste, and Ctrl+Z / Ctrl+Y undo and redo inside the graph while the
panel has focus. Selecting a node shows its properties in the
**Inspector**.
:::

## Write your own

:::steps
### Create the source file
Create `notes_ext.c` in a folder of your own, with any text editor. Start
with the includes and the ABI stamp:

:::snippet snippets/gameplay-notes-ext.c#head
:::

`KLY_EDITOR_EXT_DECLARE()` exports `kly_editor_ext_api_version`. The editor
refuses a library whose version differs from its own.

### State
:::snippet snippets/gameplay-notes-ext.c#state
:::

The editor loads a **copy** of the library on each load, so statics start
fresh every time: the notes are lost on reload and when the editor quits.
For per-load state you allocate, use `ctx->ext_user`.

### An undoable change
:::snippet snippets/gameplay-notes-ext.c#undo
:::

`push_undo` records a change that is **already made**; Ctrl+Z calls `undo`,
Ctrl+Y `redo`, and the entry's `free` releases `data` when the entry is
dropped. The editor removes an extension's undo entries when it unloads
the extension.

### The panel and a command
:::snippet snippets/gameplay-notes-ext.c#panel
:::

Panels draw with the `kui` widget table (`ctx->api->kui`), the same
widgets the editor's own panels use. `selected_entity` returns the
entity selected in the Outliner or the viewport, 0 if none.

### The graph type
:::snippet snippets/gameplay-notes-ext.c#graph
:::

- Node properties are reflected structs, registered with `register_type`.
  Their fields are shown and edited in the Inspector when the node is
  selected. A field named `in_<x>` or `out_<x>` becomes an input or output
  pin instead.
- Pins: `{ name, pin type, direction, multi, required, props field }`.
  `multi` allows several links; `required` makes an unlinked pin an error.
- Pin types have a colour (RGBA). `graph_add_conversion` would allow a
  link between two pin types through a conversion node.
- Rules run as the graph is edited and report through `graph_report`, with
  `KLY_GRAPH_WARNING` or `KLY_GRAPH_ERROR`; the panel draws a badge on the
  node and counts errors in its toolbar.

### load and unload
:::snippet snippets/gameplay-notes-ext.c#load
:::

`register_command(ctx, name, label, menu, key, mods, fn, user)`: `name` is
how scripts and `run_command` call it, `label` the menu text, `menu` one
of the editor's menus (File, Edit, View, Zone, Play, Tools, Help), and
`key` / `mods` an optional hotkey. `api->log` writes to the Console with
the extension's name in brackets.

### Build it into the extensions folder
Compile it with the Zig compiler that comes with the editor, against the
editor's headers, into its `extensions` folder. With the Windows installer
the install is `%LOCALAPPDATA%\Programs\Klytotech`; from the `.zip`, the
folder you unzipped. In PowerShell:

```powershell
$k = "$env:LOCALAPPDATA\Programs\Klytotech"
& "$k\toolchain\zig\zig.exe" cc -shared -std=c17 -Wall -Wextra -I "$k\include" notes_ext.c -o "$k\extensions\kly_ext_notes.dll"
```

On Linux, with the install extracted from the AppImage
(`--appimage-extract`; the AppImage itself is read-only, so it can't take
new extensions):

```sh
k=squashfs-root/usr
$k/toolchain/zig/zig cc -shared -fPIC -std=c17 -Wall -Wextra -I $k/include notes_ext.c -o $k/extensions/libkly_ext_notes.so
```

Then start the editor with `squashfs-root/AppRun`. In a source checkout,
`zig build` builds the extensions listed in
`engine/editor/module.zig`; add yours there.

### Restart the editor
New libraries are found only at startup. Start the editor again; a toast
says `Extension kly_ext_notes loaded` and the Console shows:

```text
[kly_ext_notes] notes extension loaded
```

Open **View > Level Notes**, type a note, press **Add note**, then Ctrl+Z:
the note goes away; Ctrl+Y brings it back.

### Edit and rebuild while the editor runs
Change the heading text in `notes_panel` and run the same compile command.
Within a moment the toast says
`Extension kly_ext_notes reloaded (generation 2)`, and the panel shows
the new heading and `generation 2`.
:::

### What just happened

The editor loads a copy of your library, so the compiler can overwrite the
original while it runs, and checks the original every few frames. When it
changes, the editor unloads the extension, removes everything it
registered (panels, commands, graph types, its undo entries) and loads the
new build, which registers them again. Anything the extension keeps in
`static` variables starts over, as with scripts.

## What extensions can't do yet {#gaps}

These are limits of the current editor:

- **Extension graphs can't be saved.** The Graph panel has no save for
  graphs of extension types, and the API gives an extension no access to
  the open graph's content, so it can't save it either.
- **A graph type's `compile` callback is never called** by the editor.
- **An asset type's `import` callback is never called.** The editor uses
  only its thumbnail colour and its `open` callback, on double-click in the
  Assets panel.
- **New extensions are loaded only at startup.** Rebuilding an existing
  one reloads it; a new file in the folder needs a restart.
- **No access to the editor's ECS or the project.** `selected_entity` is
  the only window onto the scene: an extension can't read or change
  components.

See [Known issues](reference/known-issues).

## Troubleshooting

**`[warn] ed_ext.c:423: editor: extension .../libkly_ext_notes.so: not an
editor extension (or ABI 0, editor 1)`.** The library doesn't export
`kly_editor_ext_api_version` or `kly_editor_ext_load`: check
`KLY_EDITOR_EXT_DECLARE()` and `KLY_EXPORT` on `kly_editor_ext_load`. A
version other than 0 means the headers differ from the editor's.

**`editor: extension ...: cannot read ...`** or **`cannot write ...`.** The
library couldn't be read, or copied into `ext-cache`: check permissions on
the config folder.

**`editor: extension libkly_ext_notes failed to reload: ...`.** The new
build couldn't load. The old version was already unloaded, so the
extension's panels and commands are gone until a build loads: fix the
error and rebuild.

**The Extensions panel says `Safe mode: every extension is disabled.`**
The editor was started with `--safe-mode`, which loads no extensions; the
Console shows `Safe mode: extensions disabled`. Use it to start the editor
when an extension crashes it.

**`No extensions loaded.`** Nothing in `<prefix>/extensions`, or the files
there aren't `.so` / `.dll` files.

**A crash right after a reload.** Something kept a pointer into the old
copy: a function pointer or a string literal handed to the editor outside
a registration. Registrations are dropped and redone on every load; keep
it that way.

## Next

- [Your first script](gameplay/first-module): gameplay code, built
  and reloaded the same way.
- [A tour of the editor](start/editor-tour): the panels extensions add to.
- [The license, explained](ship/license): games, tools and the linking
  exception.
- [C API](reference/api): `kly/editor_ext.h`, `kly/graph.h`,
  `kly/editor_kui.h`.
- See the reference: [Extensions](editor-tools/extensions).
