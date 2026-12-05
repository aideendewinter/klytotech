---
title: 4. A portal between worlds
summary: Stand a portal frame in the Entrance Hall and another in the Meadow, and link them so each shows the other and Jac can walk from one world into the other.
time: 20 minutes
---

In this chapter you join the two worlds. A **portal** is the face of a
frame that shows the view from its partner portal, live, and carries
anything that walks through it to the partner's side, in another world if
need be. There's no loading screen: the other side is already there.

:::shot meadow
The portal frame in the Meadow, the Entrance Hall's floor, walls and window seen through it
caption: The Meadow's portal looking back into the hall, rendered live from the other world.
:::

The starter content's `kit/portal.gltf` is a stone arch with a flat face
inside it that is marked as a portal face. You walk round the stones and
through the opening.

## Place the frames

1. Make the Entrance Hall active. Choose **Edit > Add Portal...**, pick
   `kit/portal.gltf` and click **Add Portal**.
2. Name the new entity `portal_to_meadow` and set **pos** to `10`, `0.2`,
   `20`: by the hall's west wall.
3. Make the Meadow active (in the **Zone Map**, switch the world to
   **Outdoors** and double-click the Meadow).
4. Add another portal the same way, name it `portal_to_hall`, and set
   **pos** to `32`, `0`, `40`. If your ground isn't at 0 m there, set the
   height to the ground's.

The portal comes with its collider and a static body, so you don't need
to add them.

## Link them

1. Open **View > Links**.
2. Set **Portal A** to `portal_to_meadow` and **Portal B** to
   `portal_to_hall`. Leave **One-way (A shows B)** unticked: each portal
   shows the other.
3. Click **Link portals**.
4. Press `Ctrl+S`.

Select either portal and click **Look through** in the Inspector to see
the other side from the editor.

## Check your work

Make the Entrance Hall active and click **Play**. Turn to the west wall:
through the frame you see the meadow's grass and hills in the afternoon
sun. Walk through it, and you're standing in the Meadow. Turn round: the
hall is behind you through the frame. Walk back in. Press `Esc`.

## What just happened

A link is saved with the project, not in either zone, so it works between
any two zones, in any worlds. When Jac comes near a linked portal, the
engine loads the partner's zone in the background so the crossing is
seamless.

## Next

- [5. Death and the Spirit world](walkthrough/spirit)
- [Link worlds with a portal](worlds/portals)
