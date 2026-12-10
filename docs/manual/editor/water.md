---
title: Water
summary: Where water and wind are edited, and every field of the Wind and Ocean sections, the Water component and the Buoyancy component.
---

There is no Water panel. A world's **wind** and **ocean** are sections of
the [Environment](editor/environment) panel; ponds, pools and rivers are
the **Water** component on an entity, in the [Inspector](editor/inspector);
things float with the **Buoyancy** component. The task guide is [Water,
waves and wind](worlds/water).

:::shot editor-water
The Environment panel scrolled to its Wind and Ocean sections on the Outdoors world, the Meadow's pond in the viewport
caption: **Wind** and **Ocean** in the Environment panel.
:::

## Wind

In **Environment**, under **Wind**. This is the world's one wind: it
sways plants, blows hair about and raises the ocean's waves; **Foliage
sway** in **World Settings > Terrain** scales how much plants sway in it.
A world without a wind says *No wind: foliage sways by World Settings >
Terrain (Foliage sway, Wind direction). Any change gives the world a
wind, which then drives foliage too.*: until you change a field, plants
use those two settings. A world with a wind says *The world's one wind:
waves, hair and foliage (World Settings > Terrain > Foliage sway scales
how much).*

| Field | Range | Default | What it does |
| --- | --- | --- | --- |
| **Speed** | 0 to 60 m/s | 5 | The mean wind speed. |
| **Direction** | -360 to 360 degrees | 30 | Where it blows towards: 0 is +X, 90 is +Z. |
| **Gusts** | 0 to 1 | 0.35 | How strong gusts are. |
| **Gust size** | 1 to 1000 m | 40 | How big a gust is. |
| **Variation** | 0 to 1 | 0.3 | How much the speed wanders over time. |
| **Veer** | 0 to 180 degrees | 20 | How far the direction wanders. |
| **Weather period** | 1 to 86400 s | 600 | How long the wind takes to change its mood. |
| **Wind seed** | | 1 | Which gusts and changes. |
| **Remove wind** | | | Takes the wind out of the world. |

## Ocean

In **Environment**, under **Ocean**. Tick **Ocean** to give the world a
sea; the fields appear once it has one. Unticking it turns the sea off but
keeps its settings; **Remove ocean** deletes them.

| Field | Range | Default | What it does |
| --- | --- | --- | --- |
| **Sea level** | metres | 0 | The height of the calm sea. |
| **Tides** | | on | The sea rises and falls with the moons (needs the sky's suns and moons, see [Environment](editor/environment)). |
| **Tide measured at X**, **Z** | metres | 0 | Where the tide is measured. |
| **Wave height** | 0 to 10 | 1 | A multiplier on the waves the wind raises; 0 is flat. |
| **Longest wave** | 0 to 600 m | 0 | The longest wavelength; 0 takes it from the wind. |
| **Choppiness** | 0 to 1 | 0.6 | How sharp the crests are. |
| **Spread** | 0 to 180 degrees | 45 | How far wave directions spread around the wind. |
| **Waves** | 1 to 12 | 8 | How many wave trains make up the surface. |
| **Wave seed** | | 1 | Which waves. |
| **Density** | 1 to 20000 kg/m³ | 1025 | How heavy the water is, for floating. |
| **Shallow colour**, **Deep colour** | | blue-green, dark blue | The water's colour where it is shallow and deep. |
| **Clarity** | 0.1 to 1000 m | 6 | How far you see into the water. |
| **Crest foam** | 0 to 1 | 0.6 | Foam on the wave crests. |
| **Shore foam** | 0 to 10 m | 1.2 | How wide the foam along the shore is. |
| **Refraction** | 0 to 1 | 0.5 | How much the water bends what is under it. |
| **Ripples** | 0 to 1 | 0.5 | Small ripples on the surface. |

A line under the fields gives the result: how high the waves are, how high
the crests reach, and the tide at the sky's preview time. The viewport's
waves and tide follow the Environment panel's preview time.

## The Water component

Add it with **Add Component > Water** in the Inspector. The box round the
entity is water up to its top: bodies float in it and characters wade and
swim. The box turns with the entity's yaw only. A new Water component is
10 × 10 m and 2 m deep.

| Field | Range | What it does (0 means the default) |
| --- | --- | --- |
| **Half Extents** | metres | Half the size of the box. The surface is at its top. Has handles in the viewport. |
| **Shallow Color**, **Deep Color** | | The water's colours (default: as the ocean's). |
| **Clarity** | 0 to 1000 m | How far you see into it (default 3). |
| **Foam** | 0 to 1 | Foam on the surface (default 0). |
| **Shore Foam** | 0 to 10 m | Foam along the edges (default 0.4). |
| **Refraction** | 0 to 1 | How much it bends what is under it (default 0.5). |
| **Ripples** | 0 to 1 | Small ripples (default 0.4). |
| **Density** | 0 to 20000 kg/m³ | How heavy it is (default 1000, fresh water). |

## The Buoyancy component

On an entity with a dynamic **Rigid Body** and a **Collider**, **Buoyancy**
makes it float in the ocean and in Water boxes.

| Field | Range | What it does (0 means the default) |
| --- | --- | --- |
| **Volume** | m³ | The volume that displaces water; default the collider's. A larger one floats higher, like a hollow hull. |
| **Drag** | 0 to 100 per second | How much the water slows it (default 1). |
| **Angular Drag** | 0 to 100 per second | How much the water slows its turning (default 0.5). |
| **Resolution** | 0 to 8 | How finely the collider is sampled (default 4). |
| **Submerged** | read-only | How much of it is under water, while the game runs. |

## Undo and play mode

Each change to the wind or ocean is one undo step (a whole drag is one),
and so are **Remove wind** and **Remove ocean**. Water and Buoyancy fields
undo like any Inspector field.

Wind and ocean changes reach a running game at once: the waves, floating
and swimming take them from the next tick. The Water and Buoyancy
components of the selected entity reach it too, like any field you change
in the Inspector while the game runs (see [Play mode](editor/play)).

## Next

- [Water, waves and wind](worlds/water): the task guide.
- [Environment and sky](editor/environment): the rest of the Environment panel.
