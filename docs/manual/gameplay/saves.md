---
title: Saves
summary: Learn what a save keeps, choose which entities persist with the SaveProfile component, make things the player drops survive a save and load, and build your game's own save menu.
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
Component > Save Profile**, then pick its **Kind**:

| Kind | What a save keeps |
| --- | --- |
| *None* (no **Save Profile**) | Nothing while the entity is untouched. If a script changes it (a field, a component added or removed, the entity destroyed), the change is kept, as for *ZoneLocal*. **An entity made while playing, without a profile, isn't saved.** |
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
way. Name it `crumb`, set its **Scale** to `0.25`, and add **Dynamic**.
Then **Add Component > Save Profile** and set **Kind** to *ZoneLocal*.
Copies of it will have the same profile, so a save keeps them.

### Write the script
Choose **File > New Script...**, name it `CrumbDropper` and click
**Create**, then replace the file with:

:::snippet snippets/gameplay-crumbs.c#script
:::

`KLY_SCRIPT_OPTIONS(..., .player = true)` puts it on the player when the
game starts. `kly_spawn` copies the `crumb` entity, with all its
components, into the player's zone at the player's feet (Unity's
`Instantiate`). Made with **File > New Script...**, the script isn't on
any entity you placed: it only needs to be on the player.

`dropped` is saved with the player; `glow` is `KLY_TRANSIENT`, worked out
again every tick, so it isn't.

### Try it
Press **F5**, walk around and press **F** a few times. Each press leaves a
small crate and logs `crumb 1 dropped`, `crumb 2 dropped`, ...
:::

## A save menu for your game

Your scripts save and load the game themselves, into **slots**: named
saves the player picks from, like any game's save menu. A slot has a name
(`slot1`, `autosave`, `chapter-2`), a line of text your game writes (the
room, the play time) and the date it was saved.

:::steps
### Add the actions
Open **View > Input Map** and add three button actions as before:
`quicksave` on **F8**, `quickload` on **F9** and `saves` on **F10**.

### Write the script
Choose **File > New Script...**, name it `QuickSave` and click
**Create**, then replace the file with:

:::snippet snippets/gameplay-save-menu.c#script
:::

### Save, then load
Press **F5**. Drop a few crumbs, press **F8** (*saved to slot1* in the
**Console**), walk away and drop some more, then press **F9**: Jac is
back where you saved, with the crumbs you had then, and the Console says
*loaded slot1*.
:::

### What just happened

`kly_save_slot(s, 1, meta)` asked for a save into slot 1, with `meta` as
its text. The save happens **at the end of the tick**, after every script
has run, so it holds the whole tick's changes. The next tick,
`kly_save_finished` is true for that one tick and says how it went.

`kly_load_slot(s, 1)` loads at the end of the tick too. The next tick
runs the loaded game: every entity, every script field and the game's
clock (`s->tick`, `s->time`) are as they were when you saved. Your
script's own fields came back with the player, so `saves` counts on from
the saved number.

| Call | Does |
| --- | --- |
| `kly_save_game(s, "name", "text")`, `kly_save_slot(s, n, "text")` | Saves to a named slot, or to slot `n` (`slot1`, `slot2`, ...). |
| `kly_load_game(s, "name")`, `kly_load_slot(s, n)` | Loads a slot. |
| `kly_delete_game(s, "name")`, `kly_delete_slot(s, n)` | Deletes a slot. |
| `kly_save_list(s, slots, cap)` | The slots, newest first: each one's `name`, `meta` (your text), `saved_at` (the date, seconds since 1970), `tick` and `seconds` (the game's clock when saved). |
| `kly_save_busy(s)` | A request waits for the end of this tick. |
| `kly_save_finished(s, &status)` | A request finished at the end of the last tick: `status.op` (`KLY_SAVE_OP_SAVE`, `_LOAD`, `_DELETE`), `status.ok`, `status.slot`, `status.error`. |
| `kly_game_loaded(s)` | The game was just loaded, from a slot or from the command line's `--load`. |

A slot's name is letters, digits, `-` and `_`. In the editor's play mode
the slots are files in your project's `.klyto/saves` folder; a built
game keeps them in the player's own settings folder, beside their
settings.

## List the slots

`kly_save_list` fills an array. Add this script to any entity to print
the slots when you press **F10**:

:::snippet snippets/gameplay-save-menu.c#list
:::

The list is read the first time a script asks and again after each save
or delete your game makes, so every script sees the same list in between.

## Buttons in a pause menu

With a UI layout of **Save** and **Load** buttons (ids `save1`, `load1`,
`save2`, ...; see [A HUD with kgui](look/hud)), the menu is a few lines:

:::snippet snippets/gameplay-save-menu.c#menu
:::

## State a script keeps for itself

Everything a save keeps is in components, so a script's state is saved
when it is in **fields**: a score, a quest step, which doors are open.
For state that belongs to the whole game rather than to one thing in it,
put a script on the player (`.player = true`) or on an entity with a
*Global* **Save Profile**: it is saved wherever the player is. `static`
variables are never saved. To do something when a game has been loaded
(close the menu, show a message), check `kly_game_loaded(s)`.

## Saves and replays

A recorded session that saves and loads [replays](gameplay/replays)
exactly. The recording keeps what the game read from the save folder:
the list of slots, each loaded save and each result. A replay takes them
from the recording and never reads, writes or deletes a slot, so it plays
the same whether the slots are still there or not, and it doesn't touch
the player's saves.

## Save and load from the command line

Your built game also saves as it exits and loads at start from its
command line, which is handy for testing (see [Command line](reference/cli)):

```powershell
.\Jacs-First-Session.exe --save my.ksave
.\Jacs-First-Session.exe --load my.ksave
```

## What a load does

A load starts again from your zones as built, then applies the save:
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

**A load fails.** `status.error` says why: there is no save in that slot,
or the file is damaged or from another project. The game goes on
untouched.

**The game loads again and again.** A script that loads at a tick
(`if (s->tick == 600) kly_load_slot(...)`) meets that tick again after
the load. Load from a button or an action, or keep a field that says it
already happened.

## Next

- [Deterministic replays](gameplay/replays): record a session and check
  it plays back the same.
- [NPC agents](gameplay/agents): characters who live on while their zone
  isn't loaded, and are saved with the game.
- [File formats](reference/formats): the save file.
