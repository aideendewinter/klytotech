---
title: Prefabs
summary: Save an entity and its children as a prefab asset, place it in zones from the Assets panel, change single instances with overrides, and spawn prefabs from scripts.
time: 20 minutes
needs: Scripts and components (gameplay/components)
---

A **prefab** is an entity and its children saved as an asset, a
`.kprefab` file under `assets/`. You place it in zones as often as you
like, and scripts make new instances while the game runs. When you change
the prefab, every placed instance changes with it, except where you
changed that instance on purpose.

In this guide you make a lamp prefab, place a few lamps, give one of
them a brighter bulb, and write a cannon that fires a prefab.

## Make a prefab

:::steps
### Build the entity
Make the lamp the way you would any entity: drag a model from Assets into
the viewport, then **Create Child** in the Outliner's right-click menu for
the bulb, and give the bulb a **Light**.

### Create Prefab...
Right-click the lamp (the parent) in the Outliner and choose **Create
Prefab...**. The path is filled in as `prefabs/lamp.kprefab`; change it
if you like and click **Create**.

:::shot gameplay-prefabs-create
The Create Prefab dialog over the editor, for two crates stacked in the hall, its path filled in as prefabs/crate_stack.kprefab, with Create and Cancel buttons
caption: Create Prefab... on an entity with a child.
:::

The lamp and its children are written to the file, and the lamp in the
zone becomes the prefab's first **instance**: the Inspector shows
*Prefab prefabs/lamp.kprefab* above its components.
:::

The prefab keeps every component and field of the entities, and the
links between them (a field that points at the bulb points at the new
bulb in each instance). The root is saved at the origin: where an
instance stands is up to the instance.

## Place it

Drag `lamp.kprefab` from the Assets panel into the viewport. Each drop is
a new instance, standing where you dropped it, with entities and GUIDs of
its own. **Ctrl+Z** takes a placement back.

## Overrides

Select the bulb of one lamp and raise its **intensity**. The field gets a
small revert arrow by its name: it is now an **override**, a value this
instance keeps whatever the prefab says. The prefab bar counts the
entity's overrides.

| You want | Do |
| --- | --- |
| One field back to the prefab | Click the arrow by its name |
| A whole component back | **Revert** in the component's header (a component the instance added is removed) |
| The whole instance back | **Revert All** in the prefab bar, on the root: every override, and children you deleted come back |
| This instance as the new prefab | **Apply**: writes it to the file; every other instance takes the change and keeps its own overrides |
| Plain entities again | **Unpack**: the entities stay, without their link |

:::shot gameplay-prefabs-override
A second crate stack placed from the prefab, its top crate turned and selected; the Inspector shows the prefab bar with Apply, Revert All and Unpack, and a revert arrow by the overridden rotation
caption: An instance's overridden field, with its revert arrow.
:::

An instance's own position, rotation and name are never overrides: they
always belong to the instance. Adding a component to an instance, or
removing one, is an override too.

## Edit the prefab itself

Double-click `lamp.kprefab` in Assets (or click **Open** in the prefab
bar). An instance of it appears where the view looks, and the bar reads
*Editing prefab prefabs/lamp.kprefab*. Change it as you like, add or
delete children, then click **Save Prefab**. **Close Prefab** removes the
instance you edited in (Ctrl+Z brings it back).

Every placed instance in a loaded zone takes the change right away. A
zone that isn't loaded takes it the next time it loads, and shows as
unsaved then. Changing the `.kprefab` file outside the editor does the
same.

## Prefabs inside prefabs

A prefab can hold instances of other prefabs: a crate stack made of
crates, a street lamp whose bulb is a prefab of its own. Place the inner
prefab, put it under the entity that becomes the outer prefab's root, and
use **Create Prefab...** (or Apply) as usual. The outer prefab keeps a
**reference** to the inner one, never a copy of it:

- **The entities stay separate.** The inner prefab's entities belong to
  the inner prefab and the outer prefab's to the outer one. A component
  added to the stack's root never reaches the crates, and one added to
  the crate prefab never reaches the stack's own entities.
- **What the outer prefab keeps of a nested one:** which prefab it is,
  the entity it sits under, its position, rotation and scale there, and
  the outer prefab's own overrides of it (a field the stack sets on one
  of its crates, a component it adds or removes there).
- **Change the inner prefab** (open it and Save Prefab, Apply, or edit
  the file outside the editor) and every instance of it takes the change,
  the ones inside other prefabs' instances too, except in the fields the
  outer prefab overrides. The outer prefab's file doesn't change.
- **Edit the outer prefab** (open it, change a crate in it, Save Prefab)
  and the change is recorded as the stack's override, in the stack's
  file. The crate prefab stays as it was.
- **Apply** on an entity of a nested instance writes the outermost
  prefab: what you changed there becomes its override. To write the
  inner prefab itself, use the arrow beside **Apply**, which lists every
  prefab the entity is part of, outermost first ("Apply to Crate stack",
  "Apply to Crate"). Applying to the inner prefab also removes the outer
  prefab's overrides of what you applied, so the outer prefab shows the
  inner one's values from then on.
- **In a zone**, changes to a nested entity stay on that instance until
  you apply them. Revert takes a field back to the value the outer prefab
  gives it, or to the inner prefab's when the outer one doesn't set it.
- **Moving a nested instance** in a zone is that instance's own change;
  Apply on the outer prefab makes it the prefab's place for it.
- **A prefab can't hold itself**, through any number of nested prefabs:
  Apply refuses and says so.
- **In a game**, a nested part is always made from the inner prefab's
  current file, with the outer prefab's overrides on top. Cooking the
  outer prefab checks that the inner one is in the project (the Console
  says when it isn't; that part is then left out).

## Spawn a prefab from a script

`kly_spawn_prefab(s, prefab, pos)` makes an instance in the script's zone
with its root at `pos`, and returns the root. Give the script a field for
the prefab with `KLY_ASSET_REF_OF("kprefab")`, so the Inspector shows a
picker for it (or drag the prefab from Assets onto the field):

:::snippet snippets/gameplay-prefabs.c#cannon
:::

Put this script on the shot prefab's root, so each shot removes itself
(destroying the root removes its children too):

:::snippet snippets/gameplay-prefabs.c#expire
:::

`kly_spawn_prefab_path(s, "prefabs/shot.kprefab", pos)` does the same by
path, when there is no field to pick it in.

A prefab that holds other prefabs comes with them: one call makes its own
entities, then each nested instance under its parent (and theirs in turn),
with the outer prefab's overrides on them. They move with their parents.
`kly_prefab_root(s, e)` gives the instance an entity is part of, and
`kly_find_child(s, root, "Lamp/Bulb")` reaches into it.

## What to know

- **Instances start from the file.** A spawned instance has the values
  saved in the prefab, not those of an instance that is already in the
  game, and its scripts' `on_awake` and `on_start` run from the next
  group of callbacks on, like `kly_spawn`'s copies. It has no timers.
- **The same in every run.** Spawned entities get GUIDs from the game's
  own counter, in the prefab's order (its own entities, then its nested
  prefabs', depth first), so a [replay](gameplay/replays)
  makes the same entities with the same GUIDs, with any number of worker
  threads.
- **Saves.** Placed instances are saved into their zone whole (with a
  link to the prefab, for the editor), so a zone loads without the prefab.
  Spawned instances are entities like any other made while playing: a
  [save](gameplay/saves) keeps them when they have a save profile.
- **References inside a prefab.** A `KlyEntity` field tagged
  `KLY_ENTITY_REF` that points at another entity of the prefab points at
  the matching entity of each instance. A `uint64_t` field tagged
  `KLY_ENTITY_GUID` keeps the GUID it was given, so use it for entities
  outside the prefab.
- **Prefabs ship** with the game: they cook like any asset, and the game
  reads them when a script spawns one.

## Next

- [Spawn and destroy entities](gameplay/spawning): copies of entities
  already in a zone.
- [File formats](reference/formats#kprefab): the `.kprefab` file.
- [Inspector](editor/inspector#prefabs): the prefab bar.
