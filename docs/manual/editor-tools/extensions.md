---
title: Extensions
summary: The Extensions panel - which editor extensions are loaded, turning them off and on, reloading them, their errors and the asset types they add - and how extensions are loaded and reloaded.
---

Editor extensions are plugins written in C that add panels, commands,
inspectors, asset types, viewport tools and graph types to the editor,
like Unity editor scripts. The **Extensions** panel lists the ones that
are loaded. Writing one is covered in [Editor
extensions](gameplay/extensions).

:::shot gameplay-extensions-panel
The Extensions panel with the example extension loaded, its generation and path, and the asset type it adds
caption: The Extensions panel.
:::

## Open it

**View > Extensions**. It is docked along the bottom.

## What it shows

| Line | Meaning |
| --- | --- |
| Check box | On: the extension is loaded. Off: it is unloaded at once, isn't watched for changes, and stays off when the editor starts again (kept by name with your editor preferences, `editor.kdl`) until you tick it. |
| *name (generation N)* and its path | A loaded extension. The generation counts reloads, starting at 1. An extension built into the editor says *built into the editor* instead of a path. |
| *name (off)* | An extension you turned off. |
| **Reload** | Unloads the extension and loads its library again now, as a new generation. Its panels, commands and the rest go and come back; its undo steps are dropped. It also reloads by itself when its library changes. Greyed out while it is off. |
| *name: error* (red) | An extension that failed to load: *cannot read ...*, *not an editor extension (or ABI N, editor N)*, or the system's message. |
| *No extensions loaded.* | There are none. |
| **Asset types** | Asset types extensions added: a colour, the name and the file extension. |
| *Safe mode: every extension is disabled.* | The editor was started with `--safe-mode`. |

Turning one off says *Extension NAME turned off*; turning it on or
**Reload** says *Extension NAME loaded* or *reloaded (generation N)*, or
shows its error in red when it fails to load.

## Loading and reloading

- At start, the editor loads every library in the `extensions` folder
  next to its own folder (`<install>/extensions`), except those you
  turned off. It says *Extension NAME loaded*.
- It loads a copy, so you can rebuild the original while the editor
  runs. When the original changes, the editor unloads the extension and
  loads the new one (*Extension NAME reloaded (generation 2)*); panels
  and commands it added come back.
- Extension commands go in the **Tools** menu unless they name another.
- What an extension logs shows in the Console as `[name] message`.
- `klyto-editor --safe-mode` starts with every extension off, for when one
  stops the editor from working.

## Limitations

- You can't load a library from another folder from the panel, or choose
  another extensions folder.

See [Known issues](reference/known-issues) and [What extensions can't do
yet](gameplay/extensions#gaps).

## See also

- [Editor extensions](gameplay/extensions).
