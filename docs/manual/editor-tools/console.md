---
title: Console
summary: The Console panel - what it shows, from the editor and from a running game, its colours, its limits, and Clear.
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
| *N lines* | How many lines it holds. |
| The log | One line per message, newest at the bottom, as `[level] message`. It scrolls to the newest line while you are at the bottom; scroll up to read and it stays put. |

Lines are coloured by level: errors in the theme's error colour (red),
warnings in its warning colour (yellow), and *info*, *debug* and *trace*
in the text colour.

## What you'll see

| Lines starting | Come from |
| --- | --- |
| `[play]` | The running game: everything it logs, including your scripts. A script's own lines carry its name: `[play] [Door] opened`. |
| `[modules]` | Building your scripts and game modules: *... saved: rebuilding*, *loaded: N component(s)*, and compiler errors. |
| `[scripts]` | New scripts made with **New Script**. |
| `[<extension>]` | An editor extension. |
| Anything else | The editor and engine, and every notification the editor showed. |

## Limitations

- It keeps the last 512 lines, and each line is cut at about 240
  characters, so long compiler output and crash reports are cut short.
  The **Problems** panel and the **Play** panel have the full text.
- There is no filter by level, no search, no copying and no timestamps.
- There is no command line: you can't type commands into it. Editor
  commands are in the menus ([Menus and shortcuts](editor-tools/menus)).

See [Known issues](reference/known-issues).

## See also

- [Debug a script](gameplay/debugging).
- [Problems and game modules](editor-tools/modules) and [Play](editor-tools/play).
