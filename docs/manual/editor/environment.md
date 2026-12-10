---
title: Environment and sky
summary: Every field of the Environment panel: sky, suns, moons and stars, calendar, clouds, fog, exposure, colour grade and light probes.
---

The **Environment** panel sets a world's sky, sun, clouds, fog, exposure
and colour grade, and its suns, moons, stars and calendar. The viewport
follows every change while you drag, and so does a running game. Wind and
ocean are in the same panel, described on [Water](editor/water). The task
guide is [Sky, time of day and grading](look/sky).

:::shot editor-environment
The Environment panel on the right with the Sky and Suns, moons and stars sections open, the Meadow in the viewport with the sky preview on
caption: The **Environment** panel on the Outdoors world.
:::

## Open it

**View > Environment**, or click the world in the toolbar's breadcrumb and
choose **Environment**. It is closed in a new project and docks on the
right.

## The top of the panel

| Control | What it does |
| --- | --- |
| **World** | Which world the panel edits (the same choice as **World Settings**). Starts on the active world. *Not the active world: the viewport shows ...* reminds you when you edit another. |
| **Show the sky in the viewport** | The viewport's sky preview (the globe in the viewport toolbar). Off by default. |
| **Light the viewport with the scene's lights** | On by default. Off, the viewport ignores lamps and light probes and is lit by the sky only. |
| **Add room probes** | *Fill the room the camera is in with light probes and a reflection probe*, sized to the room, and selects them. *Not inside a closed room* when the camera isn't in one. One undo step. |
| **Bake probes** | Lights the light probes again. |

A world without settings of its own says *This world uses the default
environment; any change here gives it its own.* **Use defaults**, at the
bottom, takes them away again.

The two viewport switches belong to the editor session and aren't saved.

## Sky

| Field | Range | Default | What it does |
| --- | --- | --- | --- |
| **Sun by direction** | | off | Place the sun by **Sun direction** instead of the time of day. |
| **Time of day** | 0 to 24 h | 15.5 | The sun rises in the east at 6, is highest at 12 and sets at 18. |
| **Sun azimuth** | -180 to 360 degrees | 0 | Turns the sun's path around the vertical. |
| **Sun elevation** | 0 to 90 degrees | 58 | How high the sun climbs at noon. |
| **Sun direction** | -1 to 1 per axis | 0.35, 1, 0.55 | Where the sun is, with **Sun by direction**. |
| **Haze (turbidity)** | 1 to 10 | 2.5 | 1 is clear, 10 milky. |
| **Sun intensity** | 0 to 10 | 1 | |
| **Ambient** | 0 to 10 | 0.7 | Light from the whole sky. |
| **Sun tint**, **Zenith tint**, **Horizon tint** | | white | Tints for the sun and the sky. |
| **Ground** | | dark brown | The colour below the horizon. |

With **Suns, moons and stars** on, the suns there place the sun instead of
**Time of day**, azimuth and elevation.

## Suns, moons and stars

Tick **Suns, moons and stars** to give the world a sky that moves with a
clock and a calendar: suns, moons with phases, stars and tides. Turning it
on starts from the Earth preset.

### Presets

| Button | What it makes |
| --- | --- |
| **Earth** | A planet with Earth's sun and moon, at **Earth latitude** (default 51.48), **Earth longitude** (0) and the date **Earth year**, **Earth month**, **Earth day** (2024-06-21) at noon UTC. |
| **Lattice plane, three moons** | A flat world under a lattice of suns, with a nine-month calendar, three seasons and three moons. |

A preset replaces the whole system. The Earth inputs are used only when
you press **Earth**; they aren't saved.

### Preview

The preview time is the editor's own: it moves the viewport's sky, moons
and tides without changing the world. The **Preview** row shows the date
and time it is at.

| Control | What it does |
| --- | --- |
| **Preview day** | Days from the world's start, -100000 to 100000. |
| **Preview time of day** | 0 to 24 h. |
| **Back to the start** | Back to the world's start. |
| **Start here** | Makes the previewed moment the world's start: the game begins there. |

### System

| Field | Range | Default | What it does |
| --- | --- | --- | --- |
| **Time rate** | 0 to 1000000 × | 1 | How fast the sky's clock runs against game time. |
| **World** | **Sphere (a planet)**, **Plane** | Sphere | A round world, or a flat one. |
| **Seed** | | 1 | Seeds random choices (lattice suns, procedural stars). |
| **North heading** | -360 to 360 degrees | 0 | Which way north is in the world. |
| **Earth** | | off | Use Earth's real sky (sphere only). |
| **Latitude**, **Longitude** | degrees | 45, 0 | Where on the planet the world is. |
| **Axial tilt** | 0 to 180 degrees | 23.44 | The planet's tilt (not with **Earth**). |
| **Year** | days | 0 | The length of a year; 0 takes it from the calendar. |
| **Noon** | 0 to 1 of a day | 0.5 | When noon falls in the calendar's day. |

### Calendar

**Calendar** is **Gregorian** or **Custom**; switching resets the calendar.
A Gregorian calendar has only **UTC offset** (-14 to 14 h). A custom one:

| Field | What it does |
| --- | --- |
| **Day length** | Seconds in a day (default 86400). |
| **First year** | The number of the first year. |
| **Day units** | Subdivisions of the day, largest first: **Unit name** and **Unit count**. **Add unit** (up to 8), **Remove unit**. |
| **Months** | **Month name** and **Month days**. **Add month** (up to 24), **Remove month**. |
| **Leap every (years)**, **Leap days** | A leap rule; 0 is never. |
| **Intercalary min**, **Intercalary max**, **Intercalary name** | Days outside the months, between the two counts. |
| **Years file (JSON)**, **Import years**, **Clear years** | Years with set lengths, read from a JSON list (`year`, `days`, `intercalary`). The path is read as typed, not from the project folder. |

### Suns

Each sun: **Name**, **Sun temperature** (0 to 60000 K, 5778; 0 is white),
**Sun tint**, **Sun intensity** (0 to 100, 1), **Sun diameter** (0.001 to
60 degrees, 0.53), **Sun limb darkening** (0 to 1, 0.6), **Sun corona**
(0 to 10, 0.3), **Sun spots** (0 to 1), **Casts shadows** (on), **Tide**
(0 to 100, 0.46), **Offset along** and **Offset across** (degrees),
**Orbit period** (days; 0 is fixed) and **Remove sun**. **Add sun** adds
one, up to 8.

On a **Plane** world, **Sun lattice** fills the sky with a grid of suns
moving overhead: **Spacing**, **Row spacing**, **Height**, **Speed**, the
lattice suns' look (**Lattice temperature** to **Lattice spots**), **Size
variation**, **Temperature min** and **max**, **Companion chance** and
**Companion offset** with the companions' look, **Suns evaluated**,
**Lattice tide**, and **Home x**, **Home z** (where the year's seasons are
measured). **Seasons** lists points in the year (**At (year)**,
**Culmination**, **Rise offset**, **Day length**), with **Add season** and
**Remove season**.

### Moons

Each moon: **Name**; **Earth's Moon** (sphere worlds: the real Moon);
otherwise **Orbit** (**Path**, **Through the plane**, **Above the plane**),
**Period** (days, 29.53), **Period max**, **Phase offset**,
**Inclination** (5.1 degrees), **Node period**, **Retrograde chance**,
**Vanish chance**, **Hidden from** and **Hidden to**, and on a plane
**Orbit centre**, **Orbit radius** and **Orbit heading**. Its look:
**Diameter** (0.52 degrees), **Albedo** (0.12), **Tint**, **Colours
through a cycle** with a **Colour** each, **Tide**, **Tide max**,
**Texture** (an equirectangular image), **Mesh**, **Shape** and **Lumps**
(without a mesh), **Seas** (without a texture), **Seed**, **Spin period**
(0 is tidally locked), and **Remove moon**. **Add moon** adds one, up to
8. **Moonlight** (0 to 1, 0.02) sets how bright moonlit nights are.

### Stars

**Stars** is **None**, **Catalogue** (the real sky, default) or
**Procedural**. Then **Star brightness** (1), **Faintest magnitude**
(catalogue, 6.5) or **Star density** and **Star seed** (procedural),
**Twinkle** (0.3), and unless the world is Earth, **Axis azimuth**, **Axis
elevation**, **Rotation period** (-1 is once a day, 0 never) and **Yearly
drift**.

### Tides

**Tide amplitude** (0 to 100 m, 0.5) and **Mean sea level** (m). The
ocean's tides follow them (see [Water](editor/water)).

## Clouds

| Field | Range | Default |
| --- | --- | --- |
| **Cloud coverage** | 0 (clear) to 1 (overcast) | 0.35 |
| **Cloud scale** | 0.05 to 10 | 1 |
| **Cloud speed** | 0 to 100 m/s | 4 |
| **Cloud direction** | -360 to 360 degrees | 30 |
| **Cloud shadows** | 0 to 1 | 0 |

## Fog and exposure

| Field | Range | Default | What it does |
| --- | --- | --- | --- |
| **Exposure** | 0.05 to 16 | 1 | How bright the image is. |
| **Fog** | | off | Turns fog on. |
| **Fog density** | 0.00001 to 1 per m | 0.004 | How thick it is. |
| **Fog height falloff** | 0 to 10 per m | 0 | How fast it thins with height; 0 is even. |
| **Fog base height** | m | 0 | The height it is thickest at. |
| **Fog anisotropy** | -0.9 to 0.9 | 0.6 | How much it glows towards the sun. |
| **Fog distance** | 0 to 4096 m | 120 | How far the fog is computed. |
| **Automatic fog albedo** | | on | **Fog albedo** follows the default light grey. Turning it off keeps the colour shown; turning it on goes back. |
| **Fog albedo** | | light grey | The fog's colour. While automatic, the picker shows the automatic colour; changing it turns **Automatic fog albedo** off. |
| **Automatic fog light** | | on | **Fog light** follows the sky's horizon colour (with suns, moons and stars, at the preview time). Turning it off keeps the colour shown; turning it on goes back. |
| **Fog light** | | the sky's horizon | The light in the fog. While automatic, the picker shows the colour in use; changing it turns **Automatic fog light** off. |

## Colour grade

| Field | Range | Default | What it does |
| --- | --- | --- | --- |
| **Grade** | | on | Turns the grade on; off hides the rest. |
| **Saturation** | 0 to 4 | 1.06 | |
| **Contrast** | 0 to 4 | 0.9 | |
| **Temperature** | -1 (cool) to 1 (warm) | 0.12 | |
| **Tint** | -1 (green) to 1 (magenta) | 0.02 | |
| **Lift**, **Gamma**, **Gain** | per channel | slightly warm | Shadows, mid-tones and highlights. |
| **LUT** | | none | A look-up table image, applied by the viewport and the game. |
| **LUT strength** | 0 to 1 | 1 | |
| **LUT preview** | | | The LUT image. |

## Light probes in the Inspector

A **Light Probe** component has two buttons in the Inspector: **Fit to
room** (*Resize the box to the walls, floor and ceiling around the
probe*; one undo step) and **Bake probes**. See [Lights and
shadows](look/lights).

## Undo, selection and play mode

A change (a whole drag) is one undo step, *Environment*; **Use defaults**
is one too. The preview time, the Earth inputs, the viewport switches and
**Bake probes** aren't undo steps. **Add room probes** selects the probes
it made.

Every change reaches a running game at once, between two ticks. The
preview time never does.

## Next

- [Sky, time of day and grading](look/sky): the task guide.
- [Water](editor/water): wind and ocean.
