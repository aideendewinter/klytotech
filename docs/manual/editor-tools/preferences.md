---
title: Editor preferences and theme
summary: The Preferences panel and its theme editor, what the editor remembers about you - the theme, your code editor, recent projects, the Console's history, extensions turned off - where it keeps it, theme files and their fonts, and the command-line options for themes and safe mode.
---

The editor's own preferences belong to you, not to the project: they are
kept in your user folder and apply to every project you open. The
**Preferences** panel holds the theme editor and shows the others; most
are set where they are used.

:::shot tools-preferences
The editor in the light theme on the example, with the Code panel's Code editor settings popup open, offering The built-in code editor and An external editor
caption: The light theme and the code editor settings.
:::

## What the editor remembers

| Preference | Where you set it |
| --- | --- |
| Light or dark theme | **Tools > Toggle Light / Dark**, or **Dark** / **Light** in **Preferences**. |
| The theme file | **Save as .kstyle** or **Use the built-in theme** in **Preferences**. |
| Word wrap in the Code panel | **Wrap** on its toolbar, or **Alt+Z** (see [Code](editor-tools/code#the-text-area)). |
| How loud the game is in Play | **Project Settings > Default player settings > Audio > Master volume**: Play uses the game's player settings (the editor itself plays no sound). |
| How many lines the Console keeps | The lines box in the **Console** (see [Console](editor-tools/console#controls)). |
| Extensions turned off | The check boxes in the **Extensions** panel (see [Extensions](editor-tools/extensions)). |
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

## The Preferences panel

**Tools > Preferences...** (or **View > Preferences**) opens it, docked
on the right.

| Control | What it does |
| --- | --- |
| **Dark**, **Light** | Which variant of the theme the editor uses, as **Tools > Toggle Light / Dark**. |
| The theme's name and file | *NAME, from FILE*, or *from the built-in theme*. |
| A colour row per key | One for every colour of the variant in use (`bg`, `panel`, `text`, `accent` ... the list below): click the swatch for a colour picker, or type the values. The editor changes at once, so you see it as you pick. |
| File field | Where **Save as .kstyle** writes: the theme file in use, or `my_theme.kstyle` in your configuration folder at first. |
| **Save as .kstyle** | Writes both variants (dark and light, with your colours) to the file, then *Saved FILE: the editor starts with it from now on*: the file is kept in `editor.kdl` and read at every start. *Could not write FILE* when it can't. |
| **Revert** | Back to the colours of the theme file in use (the built-in theme without one): *Reverted to FILE*. |
| **Use the built-in theme** | Goes back to the built-in theme and forgets the saved file: *The built-in theme, from now on*. |
| **Code editor**, **Blender** | The code editor and the Blender in use, and where to change them. |

Colour changes you don't save last until the editor closes. Font sizes,
fonts, rounding and spacing are set in the theme file (below); the
editor reads them when it starts, or when **Revert** reloads the file.

## Themes

The editor comes with **Klytotech Dark** (the default) and **Klytotech
Light**. **Tools > Toggle Light / Dark** switches between them and
remembers the choice.

The editor's look is a style file (`.kstyle`) built into the editor. To
use your own, save one from **Preferences**, or start the editor with
`--theme FILE` (for that session only). The file holds one
or more `theme` nodes, each with a name and `variant="dark"` or
`"light"`, and inside:

- `colors`, every one of: `bg`, `panel`, `panel-alt`, `border`, `text`,
  `text-dim`, `accent`, `accent-hover`, `warning`, `error`, `success`,
  `axis-x`, `axis-y`, `axis-z`, `tier-full`, `tier-lod`, `tier-none`,
  `edge-override`, `limit`, `blocked`, `viewport-bg`, as `"#RRGGBB"` or
  `"#RRGGBBAA"`;
- `rounding window= frame= tab=` (default 6, 4, 4);
- `spacing item= window-padding= frame-padding=` (default 6, 8, 5);
- `fonts size= mono-size= icon-size=` (default 15, 14, 14), and
  optionally `ui="FILE"` and `mono="FILE"`: TrueType or OpenType font
  files for the interface and for code, relative to the theme file (or
  absolute). Left out, or given as `"Inter"` and `"JetBrains Mono"`,
  they are the built-in faces. A font file that can't be read is
  reported in the Console and the built-in face is used. The icons are
  always Font Awesome.

The file is checked strictly: a missing colour or an unknown name makes
the editor say so in the Console and use its own theme.

```kdl
kstyle version=1

theme "My Dark" variant="dark" {
    colors {
        bg "#16181d"
        accent "#5aa9ff"
        // ... every colour
    }
    fonts size=16.0 mono-size=14.0 icon-size=14.0 ui="fonts/Atkinson.ttf" mono="fonts/Iosevka.ttf"
}
```

## Command line

| Option | What it does |
| --- | --- |
| `--project DIR` (or just `DIR`) | Opens that project. |
| `--light`, `--dark` | Starts in the light or dark theme for this session; your saved choice doesn't change. |
| `--theme FILE` | Uses that `.kstyle` for this session, instead of the saved one. |
| `--safe-mode` | Starts with every editor extension turned off. |

The full list is in [Command line](reference/cli#klyto-editor).

## Limitations

- Fonts, font sizes, rounding and spacing are changed in the theme file,
  not in the panel, and take effect at the next start.

See [Known issues](reference/known-issues).

## See also

- [Menus](editor/menus), [A tour of the editor](start/editor-tour).
