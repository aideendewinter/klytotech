---
title: 10. The HUD
summary: Lay out a small heads-up display in the top-left corner whose text is bound to Jac's health and deaths, so it updates as you play with no code.
time: 15 minutes
---

In this chapter you add the HUD: two lines of text in the top-left corner,
"Health 100" and "Deaths 0", that change when Jac dies in the pond, plus a
small credits line. The text is **bound** to the player's fields, so no
code updates it, much like data binding in Unity's UI Toolkit.

:::shot walkthrough-hud
The player in the Entrance Hall with the HUD in the top-left corner: Health 100, Deaths 1, and the small credits line beneath
caption: The HUD after one death in the pond.
:::

The values come from `JacVitals`, a component the scripts in chapter 11
put on the player: `health` starts at 100 and `deaths` counts deaths. A
binding names a field as `<entity name>.<component>.<field>`, and the game
always names the player entity `player`, so Jac's health is
`player.JacVitals.health`.

## Lay it out

1. Open **View > UI Layout** and click **New layout**. It makes
   `ui/hud.kui`, the HUD the game shows over the 3D view, with one box
   named `hud`.
2. Select the box and set **position** `absolute`, **left** `16`, **top**
   `16`, **padding** `8`, **gap** `4` and **direction** `column`: a column
   pinned to the top-left corner.
3. With the box selected, click **Add** and pick **text**. Set its **id**
   to `health`. Under **Binding**, type `player.JacVitals.health` and the
   format `Health {0:.0}` (the value with no decimals).
4. Add another **text** with the **id** `deaths`, bound to
   `player.JacVitals.deaths` with the format `Deaths {0}`.
5. Add a third **text** with the **id** `credits`, **font-size** `11` and
   **color** `#e8e0d0b0` (a faint cream), and the text `Furniture and
   props: KayKit by Kay Lousberg (CC0), see CREDITS.md`.
6. Press `Ctrl+S`.

Until chapter 11 the player has no `JacVitals`, so the **Pick field**
button won't list it yet; typing the path is fine.

## Check your work

Open **View > UI Preview**: the three lines sit in the top-left corner,
with the bound values shown as `<health>` and `<deaths>`. They show real
numbers once the scripts are in.

## Next

- [11. The gameplay scripts](walkthrough/gameplay)
- [Make a HUD](look/hud)
