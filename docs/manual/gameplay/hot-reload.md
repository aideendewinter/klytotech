---
title: Hot reload
summary: Change a script's code and its fields while the game runs, keep every value, and know what a reload keeps and what it can't.
time: 15 minutes
needs: Your first script (gameplay/first-module)
---

Every time you save a script, the editor rebuilds it and swaps the new code
in, in the editor and in a running game, without restarting anything. Your
entities keep their components and every value in them, even when you add,
remove or change fields.

In this guide you change the `Bobber` script from
[Your first script](gameplay/first-module) while the crate bobs: you change
a field's type, add three fields, and watch the crate carry on from where it
was.

:::shot gameplay-play-running
The editor in play mode: the game in the viewport, the Play panel showing Running with its tick-time plot, and the Console with the play session's lines
caption: Play mode. Saving a script while it runs reloads it in the game.
:::

## Change the script while it plays

:::steps
### Play
Open the example with your bobbing crate and press **F5**. The crate
floats up and down.

### Replace the script
Click **Edit Script** on the crate's `Bobber` (or find the `Bobber` tab in
the Code panel) and replace the file with this version:

:::snippet snippets/gameplay-bobber-v2.c#script
:::

Compared with the first version: **Period** is a `double` now, and
**Sway**, **Spin** and `base_x` are new.

### Save
Press **Ctrl+S**. After a moment's build, the crate goes on bobbing from
where it was, and now also sways and turns. The Inspector shows the new
fields with their defaults.

### Tune it
Keep the crate selected and change **Sway** and **Spin** in the Inspector.
The running game takes each change at once. The values stay when you
stop with **Shift+F5**; save the zone (**Ctrl+S**) to keep them.
:::

### What just happened

The editor built the new code and moved every `Bobber` into the new layout,
**field by field, by name**:

- `height` and `base_y`: same name, same type, kept.
- `period`: `float` to `double`, converted.
- `sway`, `spin`, `base_x`: new. They start at their `KLY_DEFAULTS`
  values, or zero without one. `on_start` doesn't run again (the crate
  already started), which is why `on_update` fills in a zero `base_x`.

| Old field to new | What happens |
| --- | --- |
| Same name and type | Kept. |
| A number to a wider number (`int` to `float`, `float` to `double`, `bool` to a number) | Converted. |
| An integer to another integer | Converted if the value fits, else zero, with a warning in the Console. |
| `float` to an integer, `double` to `float` | Zero, with a warning. |
| An enum to an enum | Matched by the value's name. |
| Removed | Dropped, with a warning. |
| **Renamed** | Counts as removed plus new: **the value is lost.** |

:::warn
**A rename loses data.** To rename a field you care about, add the new one,
copy the value across in code, play once, then remove the old one.
:::

The same rules apply when a save made with an older script is loaded: see
[Saves](gameplay/saves).

## When the build fails

Save a script with a mistake in it and nothing breaks: the version that
built last stays loaded, in the editor and in the game, and the error goes
to the **Problems** panel and the Code panel (see
[Your first script](gameplay/first-module#in-the-editor)). Fix it and save
again.

## Rules for scripts that reload

1. **Keep state in fields.** A `static` variable starts again from zero
   after every reload. Fields are kept: hide the ones designers shouldn't
   see with `KLY_HIDDEN`.
2. **Expect new fields to start at their defaults.** `on_start` has
   already run, so a field it fills in starts at zero: check for that, as
   `base_x` above.
3. **Don't rename fields you care about.** See the warning above.
4. **Don't keep pointers between callbacks.** An entity's component may
   move in memory; get it again with `kly_get_mut` each time, and store
   other entities by GUID (`kly_guid`, `kly_by_guid`) or name.

:::note
**Undo is cleared when a script's fields change.** When a reload changes a
component's layout, the editor clears its undo history (the Console says
*undo history cleared: a component's layout changed*). Reloads that only
change code keep it.
:::

Hot reload is for working on the game: when a reload happens depends on
when you save, so a session with a reload in it can't be
[replayed](gameplay/replays). The same goes for Inspector edits made while
the game runs.

## Troubleshooting

**Nothing changes when you save.** Check the Code panel's header: *Build
failed* means the old code is still running (see Problems). While the game
is **paused**, the reload waits until you resume or step.

**The entity jumps when the script reloads.** A field it relies on came
out of the reload as zero (it is new, or was renamed). Guard new fields as
`base_x` is guarded above.

**A value is gone after a reload.** The field was renamed, or changed to a
type that can't hold the value; the Console has a warning naming it.

## Next

- [Scripts and components](gameplay/components): fields, callbacks and the
  script API.
- [Saves](gameplay/saves): what a save keeps of your fields.
- [Deterministic replays](gameplay/replays): record a session and check it.
- [Editor extensions](gameplay/extensions): editor tools that reload the
  same way.
- See the reference: [Code](editor-tools/code), [Play mode](editor/play).
