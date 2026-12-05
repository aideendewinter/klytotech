---
title: Saves
summary: Learn what a save keeps, choose which entities persist with the SaveProfile component, and make things the player drops survive a save and load.
time: 20 minutes
needs: Scripts and components (gameplay/components)
---

A Klytotech save doesn't copy the world. Your zones already describe how
everything starts, so a save keeps only **what changed**: the fields your
scripts set, the entities they destroyed or made, and the player. Saves are
small, a zone nobody touched costs nothing, and a save made with an older
version of your scripts still loads.

In this guide you see what a save keeps of your scripts, decide which
entities persist, and write a script that lets the player drop crates that
are still there after loading.

## What a save keeps

Each entity's **save profile** decides. Set it in the Inspector with **Add
Component > SaveProfile**, then pick its **kind**:

| Kind | What a save keeps |
| --- | --- |
| *None* (no `SaveProfile`) | Nothing while the entity is untouched. If a script changes it (a field, a component added or removed, the entity destroyed), the change is kept, as for *ZoneLocal*. **An entity made while playing, without a profile, isn't saved.** |
| *ZoneLocal* | What differs from the zone as you built it, saved with its zone. Entities made while playing are saved whole. |
| *Global* | The whole entity, wherever it is, even while its zone isn't loaded. The player is *Global*; use it for characters who travel or items the player carries. |

Inside a component, **every field is saved** except `KLY_TRANSIENT` ones.
`KLY_HIDDEN` and `KLY_READ_ONLY` fields are saved like the others, which is
what you want for state a script keeps for itself.

What that means for the scripts from the earlier guides:

- the bobbing crate: its `Bobber` fields and position change every tick, so
  they are saved, and it carries on from the same place;
- collected coins: destroyed, so they stay collected;
- the player's `Score`: on a *Global* entity, saved whole.

The example's pushable crate in the Entrance Hall has a *ZoneLocal*
profile, so wherever you push it is where it is after loading.

## Things the player drops

:::steps
### Add a drop action
Open **View > Input Map**. Type `drop` into the *action name* field, click
**Add button**, then **Capture binding** and press **F**.

### Make the crumb to copy
Drag `crate` from the Assets panel's `kit` folder into the hall, out of the
way. Name it `crumb`, set its **scale** to `0.25`, and add **KlyDynamic**.
Then **Add Component > SaveProfile** and set **kind** to *ZoneLocal*.
Copies of it will have the same profile, so a save keeps them.

### Write the script
Select any entity, choose **Add Component > New Script...**, name it
`CrumbDropper`, and replace the file with:

:::snippet snippets/gameplay-crumbs.c#script
:::

`KLY_SCRIPT_OPTIONS(..., .player = true)` puts it on the player when the
game starts. `kly_spawn` copies the `crumb` entity, with all its
components, into the player's zone at the player's feet (Unity's
`Instantiate`). Remove the `CrumbDropper` that New Script added to the
entity you had selected: it only needs to be on the player.

`dropped` is saved with the player; `glow` is `KLY_TRANSIENT`, worked out
again every tick, so it isn't.

### Try it
Press **F5**, walk around and press **F** a few times. Each press leaves a
small crate and logs `crumb 1 dropped`, `crumb 2 dropped`, ...
:::

## Save and load

:::warn
**Saving and loading are outside the editor for now.** Scripts have no save
or load call, and play mode has no save button, so a pause menu with Save
and Load can't be built yet. Your built game saves and loads from its
command line, which is enough to test that your scripts' state comes back.
See [Known issues](reference/known-issues).
:::

:::steps
### Build the game
**File > Build Game...**, then **Build** (see
[Package your game](ship/package)). Open the output folder.

### Play and save at exit
Start the game from a terminal in that folder with `--save`, for example on
Windows:

```powershell
.\Jacs-First-Session.exe --save my.ksave
```

Drop a few crumbs and close the window. The save is written as the game
exits.

### Load it
```powershell
.\Jacs-First-Session.exe --load my.ksave
```

Jac stands where you left, the crumbs are where you dropped them, the
pushed crate is where you pushed it, and the next **F** logs the next
number: `CrumbDropper.dropped` came back with the player.
:::

### What just happened

Loading started the game from your zones as built, then applied the save:
changed fields were set again, destroyed entities removed, the crumbs made
again with their saved fields, and the player restored whole.

Saved components are matched to your scripts **by name, and fields by
name**, with the same rules as a [hot reload](gameplay/hot-reload): add or
remove fields after saving and the save still loads. A renamed field loses
its value; a script that no longer exists has its saved data skipped.

The same state always gives the same save file, byte for byte. Two runs
of the same session save identical files; if yours differ, a script keeps
state outside its fields, or uses the clock or `rand()` (see
[Deterministic replays](gameplay/replays#rules)).

## Troubleshooting

**The crumbs are gone after loading.** The `crumb` entity they copy needs a
`SaveProfile` of *ZoneLocal* (or *Global*): copies without one aren't
saved.

**A field comes back as zero.** It is `KLY_TRANSIENT`, or it was renamed
since the save.

**The game says it could not start.** The save file is missing, damaged, or
from another project.

## Next

- [Deterministic replays](gameplay/replays): record a session and check
  it plays back the same.
- [NPC agents](gameplay/agents): characters who live on while their zone
  isn't loaded, and are saved with the game.
- [File formats](reference/formats): the save file.
