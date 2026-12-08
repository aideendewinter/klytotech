---
title: Editor preferences and theme
summary: What the editor remembers about you - the light or dark theme, your code editor, recent projects - where it keeps it, and the command-line options for themes and safe mode.
---

The editor's own preferences belong to you, not to the project: they are
kept in your user folder and apply to every project you open. There is
no preferences window; each one is set where it is used.

:::shot tools-preferences
The editor in the light theme on the example, with the Code panel's Code editor settings popup open: The built-in code editor and An external editor with code -g "{file}:{line}"
caption: The light theme and the code editor settings.
:::

## What the editor remembers

| Preference | Where you set it |
| --- | --- |
| Light or dark theme | **Tools > Toggle Light / Dark**. |
| Built-in or external code editor, and its command | The gear in the **Code** panel (see [Code](editor-tools/code#using-your-own-editor)). |
| Recent projects | Opening a project. They are listed on the welcome screen and in **File > Open Recent**. |
| Where Blender is | **Tools > Blender Location...** (see [Import from Blender](look/blender)). |

They are stored in `editor.kdl` in your configuration folder:

| System | Folder |
| --- | --- |
| Windows | `%APPDATA%\Klytotech` |
| Linux | `$XDG_CONFIG_HOME/klytotech`, usually `~/.config/klytotech` |

The panel layout is kept per project, in the project's
`.klyto/editor_layout.kdl`: each project opens with its panels where you
left them. **Tools > Reset Layout** puts them back where they started.

## Themes

The editor comes with **Klytotech Dark** (the default) and **Klytotech
Light**. **Tools > Toggle Light / Dark** switches between them and
remembers the choice.

The editor's look is a style file (`.kstyle`) built into the editor. To
use your own, start the editor with `--theme FILE`. The file holds one
or more `theme` nodes, each with a name and `variant="dark"` or
`"light"`, and inside:

- `colors`, every one of: `bg`, `panel`, `panel-alt`, `border`, `text`,
  `text-dim`, `accent`, `accent-hover`, `warning`, `error`, `success`,
  `axis-x`, `axis-y`, `axis-z`, `tier-full`, `tier-lod`, `tier-none`,
  `edge-override`, `limit`, `blocked`, `viewport-bg`, as `"#RRGGBB"` or
  `"#RRGGBBAA"`;
- `rounding window= frame= tab=` (default 6, 4, 4);
- `spacing item= window-padding= frame-padding=` (default 6, 8, 5);
- `fonts size= mono-size= icon-size=` (default 15, 14, 14).

The file is checked strictly: a missing colour or an unknown name makes
the editor say so in the Console and use its own theme. The fonts are
always the built-in Inter, JetBrains Mono and Font Awesome.

## Command line

| Option | What it does |
| --- | --- |
| `--project DIR` (or just `DIR`) | Opens that project. |
| `--light` | Starts in the light theme. |
| `--theme FILE` | Uses your own `.kstyle`. |
| `--safe-mode` | Starts with every editor extension turned off. |

The full list is in [Command line](reference/cli#klyto-editor).

## Limitations

- There is no preferences window, no theme editor, and no way to change
  the editor's fonts or interface size from the editor.
- A theme file is read at start only.
- The saved light or dark choice can override `--light`.

See [Known issues](reference/known-issues).

## See also

- [Menus and shortcuts](editor-tools/menus), [A tour of the editor](start/editor-tour).
