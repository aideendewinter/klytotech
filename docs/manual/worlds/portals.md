---
title: Link worlds with a portal
summary: Place two portals, link them in the editor, and walk through from one zone or world to another.
time: 20 minutes
needs: The example project open in the editor
---

A **portal** is a doorway you can see and walk through into somewhere
else: the next room, a place far away in the same world, or another world
entirely. Two linked portals show each other's view, and anything allowed
to travel passes through with its speed and heading carried over. Think
of the portals in *Portal* or *Prey*, built into the level.

The example already has one: the stone frame in the Entrance Hall opens
onto the Meadow in the Outdoors world. In this guide you look at how it
is set up, then add a second pair that leads from the Library into the
Spirit world, and walk through it.

:::shot meadow
The Meadow seen from behind its portal frame: through the frame, the Entrance Hall's sitting room
caption: The Meadow's portal, showing the Entrance Hall in the Main world.
:::

## What a portal is made of

- **A model with a portal face.** In your modelling tool, give the flat
  surface of the opening (the "glass" of the doorway) a material named
  `KLY_PORTAL`. The rest of the model is the frame. The example's
  `kit/portal.gltf` is a stone arch with such a face. The face must be
  flat; a face that isn't is dropped on import, with a warning.
- **A portal object** in a zone: the model, plus a **Portal** component
  that says which face is the portal.
- **A link** between two portal objects, in any zones of any worlds.
- **Travellers**: only objects with a **Portal Traveller** component go
  through. The example's player gets one from its controller script.

## Look at the example's portal

:::steps
### Select it
In the Entrance Hall, click the stone frame by the reading nook (or
`portal_to_meadow` in the **Outliner**). In the viewport the portal's face
is outlined, green because it is linked, with an arrow showing its
**front**: the side you walk in from.

### Read the Inspector
Under the portal's **Portal** component, **Linked to** names its
partner (*portal_to_hall (Outdoors / Meadow (x+0000.y+0000.z+0000))*),
with **One-way** off. Buttons
below: **Pick partner**, **Unlink** and **Look through**.

### Look through it
Press **Look through**. The editor jumps to the Meadow and puts the camera
where the portal's view comes from: what you would see through the frame
standing in front of it. Looking through changes nothing; use the
breadcrumb to go back to the Entrance Hall.
:::

:::shot worlds-portals-link
The editor in the Entrance Hall with the portal frame selected under its label, linked to portal_to_hall in the Outdoors Meadow; the Zone Map on the right with the portal edge to the Meadow, and the Links panel below listing the two-way link with its Look through button
caption: A linked portal: its label in the viewport, its edge on the Zone Map and its row in the Links panel.
:::

The viewport draws the view through a linked portal the way the game
does. For a portal into another world (like this one) the editor loads the
zone on the other side for the view, read-only: you see its rooms and
props, lit like the scene you are in, without that world's terrain. To
edit it, press **Look through**.

## Add a portal pair

You'll put a portal in the Library that opens onto the Spirit world's
Library.

:::steps
### Go to the Library
In the breadcrumb choose the **Main** world's **Library** zone. Fly the
camera to the open floor in front of the north bookcases and look at the
floor where the portal should stand.

### Add the first portal
Choose **Edit > Add Portal...**. The dialog lists every model with a
portal face. **Model** is `kit/portal.gltf`; press **Add Portal**. The
frame appears where the camera looks, in the Library, selected. Turn it
with the Rotate gizmo (**E**) so its front arrow points into the room.
Name it `portal_to_spirit` in the Inspector.

### Add its partner
In the breadcrumb choose the **Spirit** world and its **Spirit Library**
zone: a bare floor with four pillars. Look at the floor between the
pillars and choose **Edit > Add Portal...** again. Name the new one
`portal_to_library`.

### Link them
Open **View > Links**. Under **Portal links**, pick
`portal_to_spirit` as **Portal A** and `portal_to_library` as
**Portal B**, leave **One-way (A shows B)** off, and press **Link
portals**. The link is listed below with a **Two-way** button and a look
button. Both outlines turn green.

You can link from the Inspector too: select a portal, press **Pick
partner**, and click the other portal in the viewport or the Outliner
(switch zone or world first). **Edit > Link Portal To...** does the same
for the selected portal.

### Save and play
Press **Ctrl+Shift+S** to save everything, then **Play** (**F5**). Walk
from the Entrance Hall through the Gallery into the Library. The new
frame shows the Spirit world's pillars. Walk into its front: you come out
in the Spirit world, facing the same way. Turn round and walk back.
:::

Each step (adding a portal, linking, unlinking, one-way) is one undo step.
Links are also listed on the **Zone Map** under the active zone's links,
with a trash button.

### One-way portals

Press **Two-way** in the Links panel (or tick **One-way** in the
Inspector) to make the link one-way: portal A shows B like a window, but
nothing passes through, and B shows nothing. Good for a view into a place
the player can't reach yet.

## What happens at the portal

- **Crossing.** When a traveller's centre crosses the face from the front,
  it comes out of the partner's front with the same speed and heading,
  turned to match. The camera and anything attached to the traveller come
  along. Entering from the back, or passing beside the face, does nothing.
- **Halfway through.** An object straddling the portal collides on both
  sides, and is drawn cut at the face with the rest showing on the far
  side. A game saved with something halfway through loads that way.
- **Loading.** Linked portals keep each other's zones in mind: the far
  side is shown simplified while you're away, and fully loaded once you
  are near the portal or looking at it from close enough.
- **Same in every run.** Crossings happen at fixed moments in a fixed
  order, so a recorded session replays exactly
  ([Deterministic replays](gameplay/replays)).

### Making things travel

The player in the example travels because its script adds a
**Portal Traveller**. Any object can: select it and **Add Component >
Portal Traveller**, or do it from a script. This script makes the player a
traveller and prints a line every time it goes through a portal:

:::snippet snippets/worlds-portals.c#script
:::

Create it with **File > New Script...** named `Wanderer` (a script that
isn't attached to anything yet), paste the code, and save. Because of
`.player = true` it is added to the player by itself when the game
starts. See [Your first script](gameplay/first-module).

### Cost and quality

Each visible portal draws the scene a second time from the other side.
Players control the cost in the game's settings (portal quality,
portals seen through portals, how many per frame; see
[Settings and performance](ship/performance)). For a portal that must
always look its best, set its Portal's **Quality** to **Full** in the
Inspector.

## Troubleshooting

| You see | What to do |
| --- | --- |
| *No cooked model has a portal face yet.* in Add Portal | Import a model with a face whose material is named `KLY_PORTAL`, and wait for it to finish importing. |
| An orange outline instead of green | The portal isn't linked yet. |
| *A portal takes part in one link: unlink it first* | Each portal has one partner. Add another portal for another link. |
| *Both portals must be in a zone of the project (save a new zone first)* | Save, then link. |
| You walk through the frame and nothing happens | Walk in from the front (the arrow's side), and check the walker has a **Portal Traveller**. |
| The view through the portal is a flat colour | Too many portals on screen for the player's settings; raise them or the portal's **Quality**. |
| *portal face ... is not planar* when importing | Flatten the face in your modelling tool. |

See the reference: [Portals and Links](editor/portals) lists every control.

## Next

- [Author a world shift](worlds/shifts): move between two overlaid worlds without a doorway.
- [Make a world of zones](worlds/zones): links and what loads with what.
- [4. A portal between worlds](walkthrough/portal): the walkthrough's version of this guide.
- [Shader-graph materials](look/shader-graphs): the frame's glowing material.
