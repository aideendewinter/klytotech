---
title: Keyboard shortcuts
summary: Every key the editor responds to, for the whole editor and for each panel.
---

The editor's shortcuts follow Unity and Blender where it can. Shortcuts
are not configurable. The menu shortcuts work anywhere in the editor
while a project is open (the welcome screen has none), except while you
type in a text field or in the **Code** panel, which keeps the keys for
itself (but lets **Ctrl+Shift+P**, **Ctrl+Shift+S** and **F5** to **F7**
through), and while a dialog is open. Panel shortcuts work while that panel has
focus (click it first).

:::shot editor-shortcuts
The Tools menu open over the viewport, listing Move W, Rotate E, Scale R, Insert Keyframes I and Play / Pause Animation Alt+A
caption: Menu items show their shortcut on the right.
:::

## Everywhere

| Keys | Command | Menu |
| --- | --- | --- |
| Ctrl+Shift+N | New Project... | File |
| Ctrl+O | Open Project... | File |
| Ctrl+S | Save | File |
| Ctrl+Shift+S | Save All | File |
| Ctrl+Q | Quit | File |
| Ctrl+Z | Undo | Edit |
| Ctrl+Y | Redo | Edit |
| Ctrl+Shift+P | Command Palette... | Edit |
| Del | Delete | Edit |
| Ctrl+N | Create Entity | Edit |
| F | Focus Selection | Edit |
| W | Move gizmo | Tools |
| E | Rotate gizmo | Tools |
| R | Scale gizmo | Tools |
| I | Insert Keyframes | Tools |
| Alt+A | Play / Pause Animation | Tools |
| F5 | Play | Play |
| Shift+F5 | Stop | Play |
| F6 | Pause / Resume | Play |
| F7 | Step | Play |

What each command does is on [Menus](editor/menus).

## Viewport

| Keys and mouse | What it does |
| --- | --- |
| Right mouse button, held | Look around. |
| W, A, S, D (right button held) | Fly forward, left, back and right. |
| E, Q (right button held) | Fly up and down. |
| Left Shift (right button held) | Fly four times as fast. |
| Middle mouse button, drag | Pan. |
| Mouse wheel | Move forward and back. |
| Left click | Select. |
| F | Frame the selection. |

The viewport's own controls are on [Viewport](editor/viewport).

## Code panel

| Keys | What it does |
| --- | --- |
| Ctrl+S | Save the script in front. |
| Ctrl+Shift+S | Save All. |
| Ctrl+Z | Undo in the script. |
| Ctrl+Y, Ctrl+Shift+Z | Redo in the script. |
| Ctrl+A | Select all. |
| Ctrl+C, Ctrl+Insert | Copy. |
| Ctrl+X | Cut. |
| Ctrl+V, Shift+Insert | Paste. |
| Ctrl+F | Find (the selection, when it is one line, is the text to find). |
| Ctrl+H | Find and replace. |
| F3, Shift+F3 | Next and previous match. |
| Ctrl+G | Go to line. |
| Alt+Z | Word wrap on or off. |
| Ctrl+/ | Comment or uncomment the selected lines. |
| Ctrl+Space | Show completions. |
| Up, Down, Enter, Tab, Esc | In the completion list: move, accept, accept, close. |
| Tab, Shift+Tab | Indent and unindent. |
| F12 | Open the script API header at the function under the cursor. |
| Ctrl+W | Close the script in front. |
| Esc | Close the find bar or the go-to-line box, else clear the selection. |

The Code panel's undo is separate from the editor's: Ctrl+Z in a script
undoes typing in that script only.

## Graph panel

For shader graphs and animation graphs.

| Keys and mouse | What it does |
| --- | --- |
| Space, or right-click on empty canvas | Search and add a node. |
| Right-click on a node | The node menu: **Open subgraph**, **Rename subgraph...**, **Collapse to subgraph...**. |
| Del | Delete the selected nodes. |
| Ctrl+G | Collapse the selected nodes to a subgraph. |
| Ctrl+C, Ctrl+V | Copy and paste nodes. |
| Ctrl+Z, Ctrl+Y | Undo and redo in the graph (the graph keeps its own history while the panel has focus). |
| Esc | Cancel the name prompt. |

## Animation panels

| Panel | Keys and mouse | What it does |
| --- | --- | --- |
| **Dope Sheet** | X, Del | Delete the selected keys. |
| **Dope Sheet** | A | Select every key of the shown channels. |
| **Dope Sheet** | Ctrl+C, Ctrl+V | Copy and paste keys at the cursor. |
| **Dope Sheet** | Ctrl+Shift+V | Paste keys mirrored left to right. |
| **Dope Sheet** | Shift+drag, Ctrl+drag, Alt+drag | Add to the selection, lasso select, scale the selected keys. |
| **Dope Sheet** | Ctrl+wheel | Scroll the channel list. |
| **Graph Editor** | X, Del | Delete the selected keys. |
| **Graph Editor** | Home | **View All**. |
| **Graph Editor** | Ctrl+wheel | Zoom the value axis. |
| **Graph Editor** | Middle drag | Pan the value axis. |
| **Timeline** | X | Delete the selected clip or signal, or the selected track when no clip or signal is selected. |
| **Splines** (in the viewport) | Shift+click | Insert a point on the curve. |
| **Splines** (in the viewport) | Ctrl+click | Add a point after the selected one, or at the end. |

## Dialogs and pickers

| Keys | What it does |
| --- | --- |
| Esc | Cancel the dialog, a pick started from an Inspector field (an entity, a zone or a position), or the portal link tool. |

## Next

- [Menus](editor/menus): every menu item.
- [Viewport](editor/viewport): navigation, gizmos and snapping.
