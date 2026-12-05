---
title: 4. A portal between worlds
summary: Stand a portal frame in the Entrance Hall and another in the Meadow, link them in links.klinks, and bring in the game module so Jac can walk from one world into the other.
time: 40 minutes
needs: Chapters 1 to 3
---

In this chapter you join the two worlds. A portal is a surface on a mesh,
the face of a frame, that shows the view from its partner portal and
carries anything that walks through it to the partner's side, in another
world if need be. Two portals become partners through a link in the
project's `links.klinks`. This is step 9 of the user story.

By the end you will stand in the Entrance Hall, see the Meadow's grass and
hills through a stone frame by the west wall, and walk through it into the
afternoon outside.

:::shot meadow
The portal frame in the Meadow, the Entrance Hall's floor, walls and window seen through it
caption: The Meadow's portal looking back into the hall: the view through a portal is rendered live from the other world.
:::

## The portal frame

The kit you copied in chapter 2 has the frame: `assets/kit/portal.gltf`, a
stone arch with a second primitive inside it. That primitive is the
portal's face, a flat rectangle 2 m wide and 3.1 m tall facing +Z,
marked as a portal face in the glTF (its node is named `KLY_PORTAL`). The
runtime never draws the face: it draws the partner's view there.

A portal entity needs four components:

| Component | What it does |
| --- | --- |
| `KlyPortal mesh=<model> face=0` | Makes the entity a portal; the face is the model's first portal face. |
| `KlyStaticMesh` | Draws the frame. |
| `KlyRigidBody motion=0` | A static body... |
| `KlyCollider type=5 asset=<model>` | ...with the frame's mesh as its collider (`type` 5 is a triangle mesh), so you walk round the stones but through the opening. |

The editor registers the last three but not `KlyPortal` (see
[What the editor keeps](walkthrough/project#what-the-editor-keeps)), so
you place the frames in the editor and add `KlyPortal` in the file.

## Place the frames

:::steps
### Place the hall's frame
Open the editor with the Entrance Hall active. Drag `kit/portal.gltf` from
the **Assets** panel onto the floor near the west wall. In the
**Inspector**, name it `portal_to_meadow` and set its `KlyTransform`
position to (10, 0.2, 20), rotation to none (the frame faces +Z, into the
room) and scale to 1.

### Give it a collider
Click **Add Component**, add `KlyRigidBody` (leave `motion` at 0, set
`friction` 0.5) and `KlyCollider`. Set the collider's `type` to 5 and its
`asset` to the frame's model: the same GUID as the `KlyStaticMesh`'s
`asset`, `8751538168900059013` (the Inspector's asset picker lists
`kit/portal.gltf`).

### Place the Meadow's frame
Switch the breadcrumb's world to **Outdoors** (the Meadow is active).
Drag `kit/portal.gltf` onto the meadow, name it `portal_to_hall`, set its
position to (32, 0, 40) and give it the same `KlyRigidBody` and
`KlyCollider`. Mind the height: if your terrain isn't at 0 m there, set y
to the ground's height.

### Save and quit
`Ctrl+S`, `Ctrl+Q`.
:::

## Make them portals

:::steps
### Find the hall's frame in its zone file
Open `worlds/Main/zones/x+0000.y+0000.z+0000.kzone` and find the entity
the editor wrote:

```kdl
entity 1234567890123456789 {
    KlyName name="portal_to_meadow"
    KlyTransform { pos 10.0 0.2 20.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyStaticMesh asset=8751538168900059013 mesh=0
    KlyRigidBody motion=0 friction=0.5 ...
    KlyCollider type=5 asset=8751538168900059013
}
```

The number after `entity` is the entity's GUID (yours is random). Write it
down: the link needs it. (The Inspector shows the same GUID in
hexadecimal.)

### Add KlyPortal
Add a line to the entity, after `KlyTransform`:

```kdl
    KlyPortal mesh=8751538168900059013 face=0
```

### Do the same in the Meadow
Open `worlds/Outdoors/zones/x+0000.y+0000.z+0000.kzone`, find
`portal_to_hall`, note its GUID and add the same `KlyPortal` line.
:::

The example's two entities, for comparison (the example's GUIDs are
fixed; the `material` arrives in chapter 9):

```kdl
entity 5350631499571921664 {
    KlyName name="portal_to_meadow"
    KlyTransform { pos 10.0 0.2 20.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyPortal mesh=8751538168900059013 face=0
    KlyStaticMesh asset=8751538168900059013 mesh=0 material=1711240101113413769
    KlyRigidBody motion=0 friction=0.5 gravity_factor=1.0 allow_sleeping=#true
    KlyCollider type=5 asset=8751538168900059013
}
```

## Link them

:::steps
### Write links.klinks
Create `links.klinks` in the project folder with one line, using your two
GUIDs (`a` is the hall's frame, `b` the Meadow's):

```kdl
portal a=1234567890123456789 b=9876543210987654321 zone-a="w:Main/x+0000.y+0000.z+0000" zone-b="w:Outdoors/x+0000.y+0000.z+0000"
```

The example's is:

```kdl
portal a=5350631499571921664 b=5350631499571921665 zone-a="w:Main/x+0000.y+0000.z+0000" zone-b="w:Outdoors/x+0000.y+0000.z+0000"
```

`zone-a` and `zone-b` name the zones the portals stand in, by their fully
qualified IDs, so the runtime can stream the far side in before you get
there. A link goes both ways. With `one-way=#true` it becomes a window:
only `a` shows the view and nothing can pass through.

### Commit
`git add -A && git commit -m "Chapter 4: portals"`
:::

### What just happened

At load the runtime reads `links.klinks` into its link registry and pairs
the two `KlyPortal`s whenever both zones are loaded. Each frame it renders
the far side of every visible portal from a camera placed relative to the
partner portal, and draws that view on the face. Each link also gives the
zone graph an edge between the two zones, so the Meadow is kept at LOD
while you are in the hall and is loaded in full once you are within 32 m
of the frame or it fills enough of the screen.

A link maps one portal's front onto the other's, turned round: walking
into the hall's frame from its front (the side the face points to, +Z
here, into the room) brings you out of the front of the Meadow's frame.
Walking into a frame from behind, or round it, does nothing. [Link worlds with a portal](worlds/portals)
explains the transform and how to turn one side.

## Bring in the game module

Seeing through a portal needs nothing more. Walking through one needs a
`KlyPortalTraveller` on the player, and in this project the game module
adds it, together with the character controller that makes Jac collide
with walls and the camera brain that chapter 8 uses. You write that module
in chapter 11; to play the next chapters, use the example's now.

:::steps
### Copy the module source
```sh
mkdir -p src
cp -r .../examples/jac/src/jac_game src/
```

### List it in the project
Add a line to `project.kproj`, after the worlds:

```kdl
module "jac_game"
```

### Run with modules
The player builds modules only when asked, and needs to know where the
engine's headers are. From the engine's checkout:

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player ~/projects/jac --modules
```

The first run compiles `src/jac_game/jac_game.c` with `zig cc` into
`.klyto/bin/` and the console logs `jac_game generation 1 loaded`.
:::

The module looks for things the later chapters add (a character file, a
camera named `main_camera`, a director named `intro`) and carries on
without them.

## Check your work

Run the player with `--modules`. You should now see, from the start in the
Entrance Hall, the stone frame near the west wall with the Meadow's sunlit
grass and hills inside it. Walk round the frame: the view inside shifts as
a window would. Walk through it from the front. You come out in the Meadow
with no pause, the frame behind you showing the hall. Walk back through it
to return.

Compare with the example (`KLY_INCLUDE_DIR=include zig-out/bin/klyto-player
examples/jac --modules`); its frames glow (chapter 9).

## Troubleshooting

- **The face is black or shows nothing**: the link isn't made. Check the
  console for `portal:` warnings:
  - `portal: links.klinks:1: malformed portal link (kept as is)`: a
    property is missing or misspelt.
  - `portal: link ...-... names an unknown zone`: a `zone-a` or `zone-b`
    is wrong; they need the `w:<World>/` prefix.
  - `portal: ... or ... is already linked`: a GUID appears in two links.
- **You walk into the opening and stop**: the player has no
  `KlyPortalTraveller`. Run with `--modules`, and look for
  `runtime: game module 'jac_game' failed to build` or
  `runtime: no engine include directory for module builds (set KLY_INCLUDE_DIR)`.
- **`runtime: game module 'jac_game' has no sources under src/`**: the
  source must be at `src/jac_game/*.c` or `src/jac_game.c`.
- **The `KlyPortal` line is gone**: the editor saved the zone after you
  added it. Take it back from Git and quit the editor before editing zone
  files.

## Next

- [5. Death and the Spirit world](walkthrough/spirit)
- [Link worlds with a portal](worlds/portals)
- [Your first game module](gameplay/first-module)
