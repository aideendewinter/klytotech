---
title: Link worlds with a portal
summary: Mark a portal face on a model, place two portal entities, link them in links.klinks and walk through, across zones or worlds.
time: 30 minutes
needs: The example project (examples/jac), built; a text editor
---

A portal is a mesh with one face marked as the portal surface. Two linked
portals show each other's view and let entities pass through, whether
they are in neighbouring zones, far apart in one world, or in different
worlds. The example project already has one link: the portal in the
Entrance Hall (world `Main`) opens onto the Meadow (world `Outdoors`).

In this guide you will:

1. read how the Hall–Meadow link is made, file by file;
2. add a second pair of portals, one in the Library and one in the Spirit
   world, and link them;
3. walk through it, and log every crossing from a small game module.

:::shot meadow
The Meadow seen from behind its portal frame: through the frame, the Entrance Hall's sitting room
caption: The Meadow's portal (`portal_to_hall`) showing the Entrance Hall in world `Main`.
:::

:::note
**Linking is done in files.** The editor has no Link command or link
gizmo yet: you place portal entities in the editor and write the link
itself into `links.klinks` (between worlds) or the world's `.kworld` file
(within one world). The editor's viewport doesn't draw the view through a
portal either; you see it in the player and in Play mode. See
[Known issues](reference/known-issues).
:::

## How a portal is made

A working portal needs four things:

| Piece | Where it lives | What it holds |
| --- | --- | --- |
| A portal face | the model (`.gltf` / `.glb`) | one planar primitive marked as the portal |
| A `KlyPortal` component | an entity in a zone file | the model asset and which of its portal faces to use |
| A link | `links.klinks`, or the world's `.kworld` | the two portals' GUIDs and the zones that hold them |
| A `KlyPortalTraveller` component | every entity that should pass through | its sweep state and crossing count |

### The portal face

The model importer (`engine/assets/cook_model.c`) treats a primitive as a
portal face when:

- its material is named `KLY_PORTAL` (Blender's duplicates such as
  `KLY_PORTAL.001` count too), or
- the material, primitive or mesh glTF extras contain `"kly_portal": true`.

The face must be planar within the model's `portal_tolerance` import
setting (metres, default 0.001). The importer fits a plane, an outward
normal and a bounding rectangle to it and stores them in the cooked
model; the face is not drawn into the depth buffer with the rest of the
mesh. A face that isn't flat enough is left out, with an importer warning.

The example's frame, `assets/kit/portal.gltf`, is written by
`examples/jac/gen_jac.c`: the stone frame is one primitive and the face
is a second primitive with the material `KLY_PORTAL`, a rectangle from
x = -1 to 1 and y = -0.3 to 2.8 at z = 0, facing +Z. Its front is the +Z
side.

### The portal entity

This is the Entrance Hall's portal, from
`examples/jac/worlds/Main/zones/x+0000.y+0000.z+0000.kzone`:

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

and its partner in the Meadow, from
`examples/jac/worlds/Outdoors/zones/x+0000.y+0000.z+0000.kzone`:

```kdl
entity 5350631499571921665 {
    KlyName name="portal_to_hall"
    KlyTransform { pos 32.0 0.0 40.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyPortal mesh=8751538168900059013 face=0
    KlyStaticMesh asset=8751538168900059013 mesh=0 material=1711240101113413769
    KlyRigidBody motion=0 friction=0.5 gravity_factor=1.0 allow_sleeping=#true
    KlyCollider type=5 asset=8751538168900059013
}
```

- `KlyPortal mesh` is the model's asset GUID (from
  `assets/kit/portal.gltf.kmeta`) and `face` the index of the portal face
  among the model's portal faces: `0` for the first.
- `KlyPortal` also has `guid` (the portal GUID links use; 0, the default,
  means the entity's own GUID, which is what the example relies on) and
  `quality` (0 follows the `render.portal.quality` setting, 1 always
  renders the view in full, 2 always reduced). Its other fields (the face
  rectangle, `link`, `link_flags`) are a transient cache the portal system
  fills in.
- `KlyStaticMesh` draws the frame (with the `materials/portal_glow.kmat`
  shader-graph material); `KlyRigidBody` and `KlyCollider type=5` (a mesh
  collider of the same model) make the frame solid. The portal system
  puts portal entities' own bodies on the layer `KLY_LAYER_PORTAL_FRAME`.

`KlyTransform` is zone-local, so the hall's portal stands 10 m into its
32 m cell along X, 0.2 m up (the hall's floor), 20 m along Z. Both
portals have the identity rotation, so both face +Z.

### The link

`examples/jac/links.klinks`, in full:

```kdl
portal a=5350631499571921664 b=5350631499571921665 zone-a="w:Main/x+0000.y+0000.z+0000" zone-b="w:Outdoors/x+0000.y+0000.z+0000"
```

| Property | Meaning |
| --- | --- |
| `a`, `b` | the two portal GUIDs (decimal or `0x` hexadecimal) |
| `zone-a`, `zone-b` | fully qualified IDs of the zones holding them |
| `one-way=#true` | optional: `a` shows `b`, nothing passes through, `b` shows nothing |

Links between worlds go in `links.klinks`. A link inside one world is the
same `portal` node written at the top level of that world's `.kworld`
file (the world keeps nodes it doesn't own verbatim, and the portal
system reads `portal` nodes from every world's file). Each portal takes
part in at most one link.

The zone IDs matter even while the portals are unloaded: every link adds
a portal edge at level LOD between the two zones in the neighbour graph
(source to destination only, for a one-way link), so the streamer knows
the far side exists before either portal is loaded. See
[Make a world of zones](worlds/zones).

### The traveller

Only entities with `KlyPortalTraveller` pass through. The example's two
cameras carry it in the hall's zone file:

```kdl
entity 5350631499571922432 {
    KlyName name="main_camera"
    ...
    KlyDynamic
    KlyPortalTraveller
    SaveProfile kind="Global"
}
```

Jac, the player, gets it from the game module on first sight
(`examples/jac/src/jac_game/jac_game.c`):

```c
if (!api->has_id(ecs, e, KLY_ID(KlyPortalTraveller))) /* Jac goes through portals */
    api->set_id(ecs, e, KLY_ID(KlyPortalTraveller), &(KlyPortalTraveller){ 0 });
```

so the player walks through portals only when it runs with `--modules`.
`KlyPortalTraveller` has `linear_velocity` and `angular_velocity` (for
movers without a physics body; bodies carry their own), the read-only
`last_portal` (GUID of the portal entered last) and `crossings` (a
count), and hidden sweep state.

## Walk through the example's portal

:::steps
### Run the example with its game module
From the checkout:

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player examples/jac --modules
```

You start in the Entrance Hall, after the intro cutscene. The glowing
stone frame by the reading nook shows the Meadow through it: grass,
flowers and the pond under the afternoon sky, in the Outdoors world's
own lighting and fog.

:::shot hall
The Entrance Hall's sitting room, with furniture and pendant lamps
caption: The Entrance Hall, world `Main`. The portal to the Meadow stands at (10, 0.2, 20) in this zone.
:::

### Walk into the portal's front
The frame faces +Z, so approach it from the +Z side and walk towards -Z
(W walks away from the camera). As Jac's centre crosses the face, Jac is
in the Meadow, coming out of `portal_to_hall` with the same speed and
heading turned to match, and the camera follows without a jump.

### Look back
Turn round: the Meadow's portal shows the hall you just left.

:::shot pond
The pond in the Meadow with reeds and stones, the portal frame beyond it
caption: Looking back at the portal across the pond, which is the death zone of [the shift guide](worlds/shifts).
:::
:::

### What just happened

Each physics step, after bodies have moved, `kly_portal_step` sweeps every
traveller's centre from its previous to its current position and tests
the segment against every linked portal, in the portal's frame at the
start and at the end of the step (so moving portals work). A crossing
counts when the centre goes from in front of the plane to strictly behind
it, inside the rectangle. Grazing the plane, passing outside the
rectangle, or coming from the back does nothing.

On a crossing, position, rotation and linear and angular velocity go
through the link transform: the source frame mapped onto the destination
frame turned 180 degrees about its up axis, so entering A's front means
leaving B's front. Because the destination is in another world, the
entity's `(InWorld, w)` and `(InZone, z)` change and its physics body
moves to the Outdoors world's physics system. Entities attached to it with
`(KlyAttachedTo, e)` (cameras, held items) move in the same step, up to
four attachment levels deep.

Crossings are applied in entity GUID order, and an entity crosses at most
one portal per step (the earliest along its sweep), so a recorded session
replays exactly.

## Physics: objects partly through

While a traveller with a physics body straddles the plane inside the
rectangle, the portal system makes a kinematic **ghost** of its body on
the far side, at the link transform, so the part poking through collides
there (the ghost pushes; nothing pushes back). Body and ghost are on the
layer `KLY_LAYER_PORTAL_PASSING`, which doesn't collide with
`KLY_LAYER_PORTAL_FRAME`, so the frame around the portal doesn't stop
them. The ghost changes sides when the centre crosses and goes when the
object leaves the plane. The runtime also draws the object cut at the
plane, with the part through drawn on the far side.

Saves keep ghosts: a game saved with an object halfway through loads with
the same ghost.

## Rendering through

For each frame, linked portal faces in the camera's world that face the
camera are culled and sorted by screen area, largest first. Each visible
portal renders the destination from a virtual camera (the camera moved
by the link transform) with an oblique near plane on the exit portal, so
nothing behind the exit shows. A portal into another world draws that
world's zones, lighting, sky and fog. When the camera gets closer to the
face than its near plane, the face turns into a thin box behind the plane
so it never clips open.

Four player settings control the cost (category *Portals*):

| Setting | Default | Range |
| --- | --- | --- |
| `render.portal.quality` | `full` | `full`, or `reduced`: half resolution, no ambient occlusion, volumetrics, motion blur or depth of field, the main view's shadows |
| `render.portal.recursion_depth` | 2 | 0 to 4: portals seen through portals |
| `render.portal.views_per_frame` | 6 | 1 to 16: past this, a portal shows its last frame's image, else a fallback colour |
| `render.portal.resolution_scale` | 1 | 0.25 to 1 |

`KlyPortal.quality` overrides the quality per portal, for a portal that
must always look its best. See [Settings and performance](ship/performance).

## Streaming across a portal

A link's LOD edge keeps the far zone shown as its baked LOD. Each tick
the runtime promotes the destination zone to Full (entities, physics and
full meshes) while its portal is within 32 m of a view's focus, or faces
the view's camera inside its view cone and covers at least a tenth of the
screen height. So the Meadow is fully loaded only while you are near or
looking at the hall's portal, and the rest of the Outdoors world stays
unloaded.

## Link a second pair of portals

Now make a link of your own: a portal in the Library
(`w:Main/x+0002.y+0000.z+0000`) that opens onto the Spirit world's
Library (`w:Spirit/x+0002.y+0000.z+0000`), a bare floor with four pillars.
There is no link command in the editor yet, so you write the two portal
entities and the link into the files, on a copy of the example.

:::warn
**Why not place the frames in the editor?** You can drag
`kit/portal.gltf` into a zone and add `KlyPortal` in the Inspector, but
the editor doesn't load game modules: saving rewrites the active zone and
its Full neighbours without the components the modules define, and the
Library's Full neighbour, the Gallery, holds the example's `JacDoor`s. On
your own project, with portals in zones whose neighbours have no such
components, placing them in the editor is fine. See
[Known issues](reference/known-issues).
:::

:::steps
### Make a copy of the example
```sh
zig-out/bin/klyto-example-jac my-jac
```

It prints `wrote my-jac`. Keep the editor closed while you edit the copy's
files: saving in the editor rewrites `project.kproj`, `links.klinks` and
every `.kworld` from its own copy.

### Add the Library's portal
Append this entity to `my-jac/worlds/Main/zones/x+0002.y+0000.z+0000.kzone`,
after the last `entity` block and before the `section "tiles"` node:

```kdl
entity 5350631499572000001 {
    KlyName name="portal_to_spirit"
    KlyTransform { pos 10.0 0.2 13.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyPortal mesh=8751538168900059013 face=0
    KlyStaticMesh asset=8751538168900059013 mesh=0 material=1711240101113413769
    KlyRigidBody motion=0 friction=0.5 gravity_factor=1.0 allow_sleeping=#true
    KlyCollider type=5 asset=8751538168900059013
}
```

It is the hall's portal with a new GUID (any 64-bit number no other entity
uses), a new name and a new place: 10 m along X and 13 m along Z in the
Library's cell, on the open floor in front of the north bookcases, facing
+Z into the room. The asset GUIDs are the frame model's and the glow
material's, the same as the hall's.

### Add its partner in the Spirit world
Append the partner to `my-jac/worlds/Spirit/zones/x+0002.y+0000.z+0000.kzone`:

```kdl
entity 5350631499572000002 {
    KlyName name="portal_to_library"
    KlyTransform { pos 16.0 0.2 12.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyPortal mesh=8751538168900059013 face=0
    KlyStaticMesh asset=8751538168900059013 mesh=0 material=1711240101113413769
    KlyRigidBody motion=0 friction=0.5 gravity_factor=1.0 allow_sleeping=#true
    KlyCollider type=5 asset=8751538168900059013
}
```

The Spirit zones' floor slab tops out at y = 0.2, like the Library's, so
the frame stands on it, between the four pillars.

### Write the link
Add a second line to `my-jac/links.klinks`:

```kdl
portal a=5350631499572000001 b=5350631499572000002 zone-a="w:Main/x+0002.y+0000.z+0000" zone-b="w:Spirit/x+0002.y+0000.z+0000"
```

For a link between two zones of the same world, write the node into that
world's `.kworld` file instead.

### Check the files
```sh
zig-out/bin/klyto-player my-jac --headless --ticks 600
```

It prints `600 ticks`. A link that names a missing portal or zone is
logged with one of the warnings under *Troubleshooting*, which is a quick
check without opening a window.

### Walk through
```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player my-jac --modules
```

Walk east from the Entrance Hall through the Gallery into the Library.
The new frame shows the Spirit world's bare floor and pillars. Walk into
its front: you come out in the Spirit world, facing +Z, between the
pillars. Turn round and walk back through to return to the Library.
:::

## Log crossings from game code

Game modules can't register for the portal system's crossing callback,
but `KlyPortalTraveller` is reflected state any system can read:
`crossings` goes up by one per crossing and `last_portal` names the
portal. This module makes the player a traveller (as `jac_game` does) and
logs each crossing:

:::snippet snippets/worlds-portals.c#system
:::

The component it keeps per traveller:

:::snippet snippets/worlds-portals.c#component
:::

and its entry points:

:::snippet snippets/worlds-portals.c#load
:::

To try it, save the whole file as `my-jac/src/travel.c` and add
`module "travel"` to `my-jac/project.kproj` (editor closed). The
runtime builds `src/<name>/*.c` or `src/<name>.c` for each module listed.
Each crossing then logs a line starting `crossed portal 4a41430000000300, now in Outdoors at`
(the hall portal's GUID in hexadecimal), followed by Jac's position in the
destination world.

Code that teleports a traveller itself should call
`kly_portal_traveller_reset` (engine code) so the next sweep doesn't
treat the jump as motion; see [Your first game module](gameplay/first-module)
for building and hot-reloading modules.

## Troubleshooting

**You walk through the frame and nothing happens.** Check that you
entered from the front (the side the face's normal points to; the kit's
is +Z), that the walker has `KlyPortalTraveller` (the player gets it only
from `jac_game`, so run with `--modules`; without it the log says
`skipping unknown component` for the example's game components), and that
both zones are loaded: a portal renders and lets things through only
while both ends are loaded with a face.

**`portal: links.klinks:2: malformed portal link (kept as is)`.** The node
is missing `a`, `b`, `zone-a` or `zone-b`, or a zone ID doesn't name an
existing zone (IDs are `w:<world>/x+0000.y+0000.z+0000`, with signs and at
least four digits). For a `.kworld` file the message names the world key
instead of the file.

**`portal: <guid> or <guid> is already linked`.** A portal can be in
one link only. Each new link needs two new portal entities.

**`portal: GUID ... is used by several entities`.** Two loaded entities
resolve to the same portal GUID (for example a copied zone file). Only
the lowest entity is used.

**`model kit/....gltf: portal face in mesh 0 is not planar (deviation ... > 0.001)`.**
The importer dropped the face. Flatten it in your modelling tool, or
raise `portal_tolerance` in the model's import settings.

**`portal: no physics binding for Outdoors; body of ... left behind`.** The
entity moved through but the destination world had no physics system to
take its body, so the body stayed behind.

**The view through the portal is a flat colour.** The per-frame portal
view budget ran out (`render.portal.views_per_frame`) or the recursion
depth was reached; raise them, or set `KlyPortal.quality`.

## Next

- [World shifts](worlds/shifts): move between paired worlds at the same place, without a portal
- [Make a world of zones](worlds/zones): the neighbour graph that portal edges join
- [4. A portal between worlds](walkthrough/portal): the walkthrough's version of this guide
- [Shader-graph materials](look/shader-graphs): the frame's glowing material
- [Settings and performance](ship/performance): the portal quality settings
- [Known issues](reference/known-issues)
