---
title: Console
summary: The Console panel - what it shows, from the editor and from a running game, its colours, filters, search, copying and history.
---

The **Console** shows messages from the editor and from your game, like
Unity's Console: what your scripts log with `kly_print`, `kly_warn` and
`kly_error`, what the editor did (a script built, a file saved, an asset
imported), and every notification that pops up in the corner.

:::shot tools-console
The Console after the example opened: the editor's info lines and the scripts' build
caption: The Console.
:::

## Open it

**View > Console**. It is docked along the bottom of the editor.

## Controls

| Control | What it does |
| --- | --- |
| **Clear** | Empties the Console. |
| **Copy** | Copies the selected lines to the clipboard, as `[level] message`, one per line. Greyed out with none selected. **Ctrl+C** does the same while the Console has focus. |
| **Copy All** | Copies every line shown: the filters and the search apply. |
| **Errors**, **Warnings**, **Info**, **Debug** | Show or hide the lines of that level, each with how many there are. **Debug** covers *debug* and *trace*. All are on at first. |
| Search box | Shows only the lines that contain the text, ignoring case. Empty shows them all. |
| Lines box | How many lines the Console keeps, from 100 to 1000000 (default 5000). The oldest go first. Applied when you leave the box, and remembered (in `editor.kdl`, see [Preferences](editor-tools/preferences)). |
| The log | One line per message, newest at the bottom, as `[level] message`. A long message wraps onto as many lines as it needs; nothing is cut. It scrolls to the newest line while you are at the bottom; scroll up to read and it stays put. Click a line to select it, **Shift**+click another to select the lines between; right-click for **Copy** and **Copy All**. |

Lines are coloured by level: errors in the theme's error colour (red),
warnings in its warning colour (yellow), and *info*, *debug* and *trace*
in the text colour. With every line filtered out it says *No lines match
the filters.*

## What you'll see

| Lines starting | Come from |
| --- | --- |
| `[play]` | The running game: everything it logs, including your scripts. A script's own lines carry its name: `[play] [Door] opened`. |
| `[modules]` | Building your scripts and game modules: *... saved: rebuilding*, *loaded: N component(s)*, and compiler errors. |
| `[scripts]` | New scripts made with **New Script**. |
| `[<extension>]` | An editor extension. |
| Anything else | The editor and engine, and every notification the editor showed. |

## Limitations

- There are no timestamps.
- You can't type commands into the Console. Every editor command is in
  the command palette (**Ctrl+Shift+P**, see [Menus and
  shortcuts](editor/menus#command-palette)).

See [Known issues](reference/known-issues).

## See also

- [Debug a script](gameplay/debugging).
- [Problems and game modules](editor-tools/modules) and [Play mode](editor/play).
