---
title: Portals and Links
summary: The Add Portal dialog, the portal link tool, the portal fields in the Inspector, the Links panel and how portals show in the viewport.
---

A portal is a doorway you see and walk through into another place: another
zone, or another world. Two portals are *linked*: each shows the view
through the other, and walking into one brings you out of the other. A
link can also be one-way, like a window. The task guide is [Link worlds
with a portal](worlds/portals).

:::shot editor-portals
The Entrance Hall's portal selected in the viewport with its green outline and label, the Inspector on the right showing the Portal component and its Linked to, One-way and Look through controls, and the Links panel below listing the portal link and the zone links
caption: A linked portal in the viewport, the Inspector and the **Links** panel.
:::

## Add a portal

**Edit > Add Portal...** opens the **Add Portal** dialog. A portal is made
from a model with a *portal face*, a glTF primitive marked `KLY_PORTAL`
(see [Import from Blender](look/blender)).

| Field | What it does |
| --- | --- |
| **Model** | The model, from the cooked models that have a portal face. The dialog remembers your last choice. |
| **Face** | Which portal face to use, when the model has more than one. |
| **Add Portal** | Places the portal in the active zone, where the centre of the viewport points, and selects it. |
| **Cancel** | Closes the dialog. |

If no model qualifies the dialog says *No cooked model has a portal face
yet.* The new entity is named `portal` and has a **Transform**, a
**Portal**, a **Static Mesh**, a static **Rigid Body** and a **Collider**
of the mesh, so the frame is solid and the opening stays open. Adding a
portal is one undo step.

## Link two portals

There are three ways:

- **Edit > Link Portal To...** (two-way) or **Edit > Link Portal One-Way
  To...**: select a portal first, then click the other portal in the
  viewport or the Outliner. It may be in any loaded zone or world; switch
  zone or world while the tool waits. The viewport says *Linking ...:
  click the portal to link it to (any zone or world; Esc cancels)*.
  Clicking an entity that isn't a portal keeps the tool waiting; **Esc**
  cancels.
- In the Inspector, on the selected portal: pick the partner in **Linked
  to**, or press **Pick partner** and click it.
- In the **Links** panel: pick **Portal A** and **Portal B**, and press
  **Link portals**.

Each portal takes part in one link: unlink it before linking it again.
Both portals must be in saved zones of the project. Linking, unlinking and
switching between one-way and two-way are each one undo step.

## In the Inspector

A portal's **Portal** component shows these rows below its fields:

| Control | What it does |
| --- | --- |
| **Linked to** | The partner portal, from every portal of the project. **(none)** unlinks. |
| **One-way** | The link only goes from this portal to the partner (shown when linked). On the far end it reads **One-way (from the partner)**. |
| **Pick partner** | Arms a pick: click the portal to link to, in the viewport or the Outliner. While waiting it reads **Picking... (Esc)**; press it again or Esc to cancel. Always makes a two-way link. |
| **Unlink** | Removes the link. |
| **Look through** | Puts the viewport camera on the far side of the link, looking out of the partner, and makes the partner's zone active (switching world if needed). |

Portals in other zones are locked: **Look through** still works.

## The Links panel

Open it with **View > Links**, or **Links...** on the Zone Map. It is closed in a new project and opens as
a floating window.

**Portal links** lists every portal link of the project, in any zone and
world. **Portal A**, **Portal B** and **One-way (A shows B)** make a new
link with **Link portals**. Each link's row has a remove button, a
**One-way** / **Two-way** button showing its mode (click to switch), and
an eye button that looks through from portal A.

**Zone links** lists every link added on the Zone Map, in every world,
each with a remove button and a **Full** / **LOD** button (see [Zone Map
and Zone Settings](editor/zones#add-a-link)).

## In the viewport

Each portal of the loaded zones is outlined: green when linked, yellow
when not, in the accent colour when selected. An arrow from its middle
shows the side you walk in from. The far end of a one-way link has a
cross through it. A label names the partner: `->` for the near end of a
one-way link, `<-` for the far end, `<->` for two-way, or *not linked*.
A portal whose model isn't cooked yet isn't drawn.

## Play mode

**Play** saves the links first and the game starts with them. Links made
while the game runs reach it the next time you press Play.

## Next

- [Link worlds with a portal](worlds/portals): the task guide.
- [Author a world shift](worlds/shifts): moving between paired worlds.
