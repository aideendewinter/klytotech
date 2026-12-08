---
title: Code
summary: The built-in code editor for scripts - tabs, find and replace, completion, signature and hover help, go to declaration, build status, the New Script dialog and using your own editor instead.
---

The **Code** panel is a code editor for your project's scripts and
headers, built into the editor like Godot's script editor. It knows the
script API: it completes `kly_*` names and your component's fields,
shows a function's parameters as you type, explains a name when you hover
over it, and marks the lines your last build complained about. Saving a
script rebuilds and reloads it, even while the game runs.

:::shot tools-code
The Code panel on scripts/JacDoor.c of the example: the toolbar, the build status reading "Built: hot reloaded", the tab, line numbers and the coloured C source
caption: The Code panel.
:::

## Open it

- Double-click a script or a `.c` / `.h` file in the **Assets** panel.
- Press **Edit Script** on a script's header in the **Inspector**.
- Click a row in the **Problems** panel: the file opens at that line.
- **File > New Script...** opens the new file in it.
- **Tools > Script API Docs** opens the offline script reference in it.
- **View > Code**.

It opens in the middle of the editor, as a tab beside the Viewport. If
you have set an external editor (below), files open there instead, and
the panel only shows what you open with **API Docs**.

## The toolbar

| Control | What it does |
| --- | --- |
| **Save** | Saves the current tab. Greyed out when it has no unsaved changes. |
| **Find** | Shows or hides the find bar. |
| **Go to Line** | Shows or hides the go-to bar. |
| **Wrap** | Word wrap on or off (also **Alt+Z** in the text): see below. Remembered with your editor preferences. |
| **New** | Opens the **New Script** dialog: "A new script or header in scripts/". |
| **API Docs** | Opens the script reference (this manual's [Scripting reference](gameplay/scripting)) in a read-only tab, offline. |
| Globe button | Opens klytotech.dev, the manual online, in your browser. |
| Gear button | **Code editor settings**: the built-in editor or an external one (below). |
| Build status | How the last build of your scripts went. Click it to open **Problems**. |

The build status reads one of:

| Status | Meaning |
| --- | --- |
| *No scripts built yet* | The project has no scripts, or they haven't built yet. |
| *Building...* | A build is running. |
| *Build failed: N errors* | The last build failed; the last version that built is still running. |
| *Built, N warnings* | Built and loaded, with warnings. |
| *Built: hot reloaded* | Built and loaded, no warnings. |

The counts are your scripts' and game modules' own errors and warnings.
Problems from a **Build Game** show in the Problems panel and the Build
Game panel, not here.

## Tabs

Each open file is a tab; drag tabs to reorder them. An unsaved tab shows
a dot. Hover a tab to see the file's full path. Close a tab with its
**x** or **Ctrl+W**; an unsaved tab asks whether to save first.

Two tabs are read-only and say so in their title: **Script API docs**
and **kly/script.h**, the header **F12** opens.

When no tab is open the panel says *No files open.* and how to open one.

## The text area

- **Line numbers** in the gutter. A red dot marks a line with an error,
  a yellow triangle one with a warning; hover the gutter for the message.
- **Underlines**: errors in red, warnings in yellow, from where the
  compiler points to the end of the word.
- The current line is highlighted, and so is the bracket matching the
  one at the cursor.
- **Status line** at the bottom: *Ln*, *Col*, the line endings (*LF* or
  *CRLF*), the file's path and *(unsaved)*.
- Tabs show as four columns. Long lines run off to the right and the
  panel scrolls sideways, unless **Wrap** is on: then a line longer than
  the panel is as wide continues on the next row, with its line number
  on its first row only. A row breaks after a space where it can, else
  after punctuation such as `(` or `,`, and only mid-word when a word is
  wider than the panel; never inside a line's indentation. The rows
  follow the panel's width as you resize it. **Up**, **Down**, **Page Up**
  and **Page Down** move by row, keeping the cursor's place along the row.
- C is coloured: keywords, types, the script API, preprocessor lines,
  strings, comments and numbers. The docs tab is coloured as Markdown.

Clicking in the text gives it the keyboard: from then on it takes every
key, so the editor's own shortcuts (**W**, **Ctrl+N** ...) don't work
until you click elsewhere. A few go through anyway: **Ctrl+S** (this
tab) and **Ctrl+Shift+S** (Save All), **Ctrl+Shift+P** (the [command
palette](editor/menus#command-palette)) and the Play keys **F5**,
**Shift+F5**, **F6** and **F7**.

## Find and replace

**Ctrl+F** opens the find bar (with the selected text, if it is on one
line); **Ctrl+H** opens it with the replace row.

| Control | What it does |
| --- | --- |
| **Find** field | The text to find. **Enter** finds the next match, **Shift+Enter** the previous. **Escape** closes the bar. |
| **Aa** | Match case. |
| **Word** | Whole word: matches not touching letters, digits or `_`. |
| **.\*** | Regular expression: the find text is a pattern (below). An invalid one shows *not a valid pattern* instead of the count. |
| **Prev**, **Next** | The previous and next match. Search wraps at the end of the file. |
| *N matches* | How many there are. Every match is highlighted while the bar is open. |
| **Replace...** / **Hide Replace** | Shows or hides the replace row (not on read-only tabs). |
| **x** | Closes the bar. |
| **Replace with** field | The new text. **Enter** replaces. |
| **Replace** | Replaces the selected match and selects the next. |
| **Replace All** | Replaces every match, as one undo step. |

With **.\*** on, a pattern matches within one line:

| Pattern | Matches |
| --- | --- |
| `.` | Any character. |
| `[abc]`, `[a-z_]`, `[^0-9]` | One of the characters, a range, or any but them. |
| `\d`, `\w`, `\s` (and `\D`, `\W`, `\S`) | A digit, a letter, digit or `_`, a space or tab (and their opposites). |
| `\b` | A word boundary. |
| `^`, `$` | The start and end of the line. |
| `*`, `+`, `?`, `{m}`, `{m,}`, `{m,n}` | Repeats of what is before: as many as possible; add `?` (`*?`) for as few. |
| `(...)`, `(?:...)`, <code>a&#124;b</code> | A group (numbered from 1), a group without a number, either side. |
| `\.`, `\(` ... | The character itself. |

**Aa** and **Word** still apply. In **Replace with**, `$1` to `$9` stand
for the groups' text and `$0` (or `$&`) for the whole match; `$$` is a
`$`. For example, find `kly_(\w+)_get\(` and replace with `get_$1(`.
Matches are never empty, and none spans two lines. There is no search
across files.

## Go to line

**Ctrl+G** opens the go-to bar. Type a line number and press **Enter**
or **Go**; it shows *of N* lines. **Escape** closes it.

## Completion and help

- **Completion** opens by itself after you type two letters of a name, or
  right after `->` or `.`, and **Ctrl+Space** opens it any time. It
  offers the script API (`kly_*` functions, `KLY_*` macros, the
  callbacks) and, after `self->`, your component's fields and `enabled`.
  **Up** and **Down** choose, **Enter** or **Tab** accept, **Escape**
  closes; clicking an entry accepts it. Accepting a function adds the
  opening `(`.
- **Signature help**: inside a call's parentheses, the function's
  parameters show above the line, the current one underlined.
- **Hover** over an API name for its signature and documentation, or over
  an underlined word for the compiler's message.
- **Go to declaration**: **F12**, or **Ctrl+click**, on an API name opens
  `kly/script.h` (read-only) at its declaration.

The help comes from the script API of the engine the editor was built
with, so it always matches.

## Keys

All of these work while the text area has the keyboard. On macOS,
**Cmd** works wherever **Ctrl** is listed.

| Keys | What they do |
| --- | --- |
| Arrows | Move. **Ctrl+Left / Right**: by word. **Shift** with any move selects. |
| **Home** | First non-blank character; again for the start of the line. |
| **End** | End of the line. **Ctrl+Home / Ctrl+End**: start and end of the file. |
| **Page Up / Page Down** | A screen up or down. |
| **Ctrl+Up / Ctrl+Down** | Scroll a line without moving the cursor. |
| **Enter** | New line at the same indent, one more after `{`, `(` or `[`. Between brackets, the closing one goes to its own line. |
| **Tab / Shift+Tab** | Indent to the next four-column stop / unindent. With several lines selected, every line. |
| `}` | On an empty line, also unindents one level. |
| **Backspace / Delete** | Delete a character, or the selection. In leading spaces, Backspace deletes back to the previous four-column stop. |
| **Ctrl+Backspace / Ctrl+Delete** | Delete a word. |
| **Shift+Delete** | With nothing selected, cut the line. |
| **Ctrl+C / Ctrl+X / Ctrl+V** | Copy, cut, paste. With nothing selected, Copy and Cut take the whole line. (**Ctrl+Insert** and **Shift+Insert** also copy and paste.) |
| **Ctrl+Z** | Undo. Typing is undone a word at a time. |
| **Ctrl+Y / Ctrl+Shift+Z** | Redo. |
| **Ctrl+A** | Select all. |
| **Ctrl+/** | Comment or uncomment the selected lines with `//`. |
| **Ctrl+S / Ctrl+Shift+S** | Save this tab / Save All. |
| **Ctrl+F / Ctrl+H / Ctrl+G** | Find / Find and replace / Go to line. |
| **F3 / Shift+F3** | Next / previous match. |
| **Ctrl+Space** | Completion. |
| **F12** | Go to declaration. |
| **Ctrl+W** | Close the tab. |
| **Escape** | Close the find bar, or clear the selection. |

Mouse: click to place the cursor, **Shift+click** to extend the
selection, double-click for a word, triple-click for a line, click in the
gutter for a whole line, drag to select (dragging past the edge
scrolls).

## Saving and building

**Ctrl+S** saves the tab (*Saved scripts/Door.c*). Saving a file in
`scripts/` or `src/` rebuilds your scripts and modules at once, and the
game reloads them if it is playing (see [Hot reload](gameplay/hot-reload)).
If the file changed on disk since you opened it, the editor asks first
(see [Saving, prompts and file dialogs](editor-tools/prompts)). A tab
with no unsaved changes reloads by itself when its file changes on disk.

## The New Script dialog

**File > New Script...** or **New** in the panel.

| Control | What it does |
| --- | --- |
| **Script (.c)** | A component script, `scripts/<name>.c`, "a component to add to entities", with every common callback ready to fill in. |
| **Header (.h)** | A header, `scripts/<name>.h`, for code and types your scripts share. |
| Name | A C identifier: letters, digits and `_`, not starting with a digit (and for a script, not with `Kly`). Defaults to `NewScript`, or `Shared` for a header. |
| **Create** (or **Enter**) | Writes the file, opens it and builds. |
| **Cancel** (or **Escape**) | Closes the dialog. |

A script made here isn't attached to anything. **Add Component > New
Script...** in the Inspector makes one and adds it to the selected entity
in one step. If the name is taken, the dialog says so in red: *There is
already a component named ...* or *scripts/....c already exists*.

## Using your own editor

The gear button opens **Code editor settings**:

| Control | What it does |
| --- | --- |
| **The built-in code editor** | Scripts open in the Code panel (the default). |
| **An external editor:** | Scripts open with the command in the field. |
| Command field | The command to run. `{file}` becomes the file's full path, `{line}` the line and `{column}` the column (1 when there is none: a double-click, **Edit Script**). Put quotes around `{file}` for paths with spaces. |

For example `code -g "{file}:{line}"`, `subl "{file}:{line}"` or
`gvim +{line} "{file}"`; `code -g "{file}:{line}:{column}"` goes to the
column too. From then on, double-clicking a script, **Edit Script** and
clicking a problem (which has a column) run that command; the Console logs it. If
the command fails, the editor says *Could not run the external editor;
opening it here* and uses the Code panel. Saving from your editor still
rebuilds: the editor watches the files.

The choice is stored with your editor preferences (see [Editor
preferences and theme](editor-tools/preferences)), not in the project.

## Limitations

- No multiple cursors, search across files, code folding, auto-closing
  brackets, or renaming.
- **New** makes files in `scripts/` only. Adding a game module makes its
  first file in `src/` (see [Problems and game
  modules](editor-tools/modules#game-modules-in-project-settings)); more
  files there are made outside the editor.

See [Known issues](reference/known-issues).

## See also

- [Your first script](gameplay/first-module) and [Hot reload](gameplay/hot-reload).
- [Problems and game modules](editor-tools/modules).
- [Scripting reference](gameplay/scripting).
