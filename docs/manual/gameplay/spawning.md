---
title: Spawn and destroy entities
summary: Copy a template entity from a script on a timer, keep track of the copies across ticks and saves, and remove entities after a while.
time: 20 minutes
needs: Scripts and components (gameplay/components)
---

There are two ways to make things at run time. `kly_spawn_prefab` makes
an instance of a [prefab](gameplay/prefabs), an asset holding an entity
and its children. `kly_spawn` copies an entity that is already in the
zone, its **template**: the copy gets every component of the original,
with its values, and a GUID of its own. It's Unity's `Instantiate`, with
an entity in the scene standing in for the prefab.

Use a prefab for anything with children, anything several zones spawn,
or anything that should start from the same values every time. Use a
template for a quick copy of something already in the zone, current
values and all.

For a plain block, ball or ramp there is a third way: `kly_spawn_shape`
makes an entity of a built-in shape with its collider and a body (see
[Shapes](editor/shapes#from-scripts)).

In this guide you make a spawner that copies a crate every two seconds
near itself, and a script that removes an entity after a while.


## The template

:::steps
### Place it
Drag `crate` from the Assets panel's `kit` folder into a corner of the
hall, where it can rest on the floor. Name it `crate_template`. Players
see it as one more crate. The copies take its rotation and scale, and
the position the spawner gives them.

### Give it what the copies need
Add **Rigid Body** (*Dynamic*), a **Collider** (*Box*) and **Dynamic**,
so the crate falls, collides and is drawn where it is each frame. Every
copy gets the same components with the same values.
:::

## The spawner

:::steps
### Create it
**Edit > Create Entity** where crates should appear, name it `spawner`,
and add a script with **Add Component > New Script...** named `Spawner`:

:::snippet snippets/gameplay-spawn.c#spawner
:::

### Point it at the template
Save, then in the Inspector click the **Template** field's picker and
click `crate_template` in the Outliner (or in the viewport).

### Play
Press **F5**. A crate appears every two seconds, ten in all. Tick
**Replace** and play again: each new crate replaces the one before.
:::

## What to know about spawning

- **The copy lands at the end of the step.** `kly_spawn` returns a handle
  you can pass to other calls in the same callback group (`kly_guid`,
  `kly_destroy`, `kly_set`), but the entity exists from the next group of
  callbacks on. Its scripts' `on_awake` and `on_start` run then.
- **Keep GUIDs, not handles.** A handle is only good for the step it was
  made in, and an entity can disappear with its zone. Store
  `kly_guid(s, e)` in a `uint64_t` field and get the entity back with
  `kly_by_guid`, which returns 0 when it is gone. Saves and replays keep
  these fields, so a loaded game finds the same copies.
- **Copies go in this entity's zone**, at a position relative to that
  zone, whatever zone the template is in. `kly_spawn(s, 0, pos)` makes an
  empty entity with only a transform.
- **Copies are the same in every run.** Their GUIDs come from the game's
  own counter, and `kly_random_range` draws the same numbers every run,
  so a [replay](gameplay/replays) spawns the same crates in the same
  places.

## Destroy after a while

`kly_destroy(s, e)` removes an entity, at the end of the step; its
scripts' `on_destroy` runs then. Put this on anything that should
expire, such as the crumbs from [Saves](gameplay/saves):

:::snippet snippets/gameplay-spawn.c#lifetime
:::

:::warn
**Don't put Lifetime on a template.** The template would expire too, and
then there is nothing left to copy. The copies of a template carry its
values, so give the template the components its copies need, but not one
that removes it.
:::

`on_destroy` also runs when an entity's zone unloads, because the player
walked away. Don't treat it as "killed": if a script needs to know, set a
field before calling `kly_destroy`.

## Templates or prefabs

- A template lives in a zone, and a template in a zone that isn't loaded
  can't be copied. Keep templates in the zone that spawns them, or make
  them prefabs, which load from assets wherever they are spawned.
- `kly_spawn` copies one entity, not its children; `kly_spawn_prefab`
  makes the prefab's root and all its children.
- A copy has the template's current values; a prefab instance has the
  values saved in the prefab.
- Neither copies timers: a new entity's scripts start with none.

To turn the crate into a prefab instead, right-click `crate_template` in
the Outliner, choose **Create Prefab...**, and spawn it with
`kly_spawn_prefab(s, prefab, at)` (see [Prefabs](gameplay/prefabs#spawn-a-prefab-from-a-script)).

## Next

- [Timers, sequences and events](gameplay/timers): timers that fire a
  callback, instead of counting in a field.
- [Prefabs](gameplay/prefabs): make, place and spawn prefabs.
- [Saves](gameplay/saves): which spawned entities a save keeps.
- [Scripting reference](gameplay/scripting#the-script-api): every call.
