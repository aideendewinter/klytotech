---
title: Water, waves and wind
summary: Give a world a wind that sways its plants, an ocean with waves and tides, and ponds or pools anywhere; make things float.
time: 20 minutes
needs: The example project open in the editor
---

A world can have three kinds of moving air and water:

- a **wind** that sways grass and trees and blows hair about, with gusts
  that roll across the land;
- an **ocean**: an endless sea to the horizon, with waves the wind makes,
  foam on the crests and along the shore, and a level that rises and falls
  with the tides;
- **water volumes**: ponds, pools and lakes, each a box filled with still
  water up to its top.

Characters wade into water and swim once it is deeper than about two
thirds of their height. Bodies with **Buoyancy** float, bob on the waves
and sink when they are heavier than the water they would push aside. All of
it runs the same on every machine and in every replay.

In this guide you give the Meadow a wind, add a sea, and float a crate.

:::shot pond
The Meadow's pond from its south bank: reeds and stones on a muddy shore, the water reflecting the sky with foam at its edge, the portal frame beyond
caption: The example's pond: a water volume.
:::

## Give a world a wind

:::steps
### Open the Environment panel
Choose **View > Environment** and pick the **Outdoors** world at the top.

### Set the wind
Open the **Wind** section and set **Speed** to `8` (metres per second) and
**Direction** to `90`: the wind now blows towards +Z. The grass and trees
in the viewport lean and sway with it.

### Make it gusty
Raise **Gusts** to `0.6`. Gusts are patches of stronger wind, **Gust Size**
metres across, that roll along with the wind. **Variation** and **Veer**
let the weather slowly strengthen, weaken and turn the wind over **Weather
Period** seconds.
:::

A world without a wind keeps the gentle sway the terrain's own settings
give its plants. **Remove wind** goes back to that.

## Add a sea

:::steps
### Turn the ocean on
In the **Ocean** section tick **Ocean**. A sea fills the world up to
**Sea Level** (metres), out to the horizon in every direction, and
covers any ground lower than that.

### Shape the waves
The waves come from the wind: a stronger wind makes longer, higher waves.
**Wave Height** scales them (`0` is a flat calm), **Longest Wave** sets
their length yourself, **Choppiness** sharpens the crests and **Spread**
fans their directions out. The panel shows how high they are.

### Pick the look
**Shallow Color** is the water over a near bottom, **Deep Color** the
colour deep water scatters back. **Clarity** is how far you see into it, in
metres. **Crest Foam** whitens breaking crests and **Shore Foam** is the
depth, in metres, where the water foams against the land.
:::

### Tides

When the world has a sky with suns and moons (the **Suns, moons and
stars** section of the Environment panel), and **Tides** is on, the sea
level rises and falls with them: shores flood at high tide and dry out at
low tide. **Tide Measured At** is the place whose tide the whole sea
follows. Drag that section's **Preview day** and **Preview time of day**
to see the sea, and the sky, at a later hour in the viewport; in Play the
tide moves with the game's clock.

## Add a pond

:::steps
### Make the entity
Create an entity where the pond goes. Its position is the middle of the
water's box.

### Add the Water component
Click **Add Component** and pick **Water**. **Half Extents** is half the
box's size: the top of the box is the water's surface, the bottom how deep
it goes. Turning the entity about its vertical axis turns the pond.

### Set its look
The fields are the ocean's look: colours, **Clarity**, **Shore Foam**,
**Ripples**. Leave one at `0` for its default. **Density** is what floats
in it (fresh water is 1000 kg per cubic metre).
:::

Sink the box into a hollow in the terrain: the ground hides its sides and
the water foams where it meets the bank.

## Float something

:::steps
### Pick a body
Select an entity with a **Rigid Body** (Motion **Dynamic**) and a
**Collider**, such as a crate.

### Add Buoyancy
Click **Add Component** and pick **Buoyancy**. Play: the crate floats if it
is lighter than the water it would push aside (its **Mass** against its
volume), and sinks if it is heavier.

### Tune it
**Volume** overrides the collider's (a hollow hull floats higher with a
larger one). **Drag** and **Angular Drag** slow it in the water.
**Resolution** is how finely its shape is sampled: raise it for long
boats that should pitch on the waves. **Submerged** shows how much of it is
under water.
:::

## In scripts

Scripts ask what an entity is in with `kly_water_at`, or simply
`kly_in_water`; read the wind with `kly_wind` and the sea level with
`kly_sea_level`. This one notices when a buoy is pushed under:

:::snippet snippets/worlds-water-buoy.c#script
:::

See [Scripts and components](gameplay/components) for how a script is
made.

See the reference: [Water](editor/water) lists every control.

## Next

- [Scatter foliage](worlds/foliage): the plants the wind sways.
- The file formats of the `wind` and `ocean` nodes are in
  [Reference > Formats](reference/formats#wind).
