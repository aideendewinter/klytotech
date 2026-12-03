---
title: Your first game module
summary: Write a hot-reloadable C module from an empty file, declare it in the project, give it a component and a system, and watch it move something in the example project.
time: 30 minutes
needs: A built checkout (zig build), Zig 0.17.1 on PATH, a C editor
---

Gameplay in Klytotech is C. You write it as a **game module**: a shared
library the engine compiles from your project's `src/` folder with `zig cc`,
loads into the running game and reloads when you change the source. In this
guide you write one from an empty file: a `Bobber` component that makes an
entity float up and down, and the system that moves it. You add a bobbing
crate to the Entrance Hall of the example project and play it.

By the end you will know:

- where module sources live and how `project.kproj` declares them;
- the four things every module file has: `KLY_MODULE_DECLARE()`,
  `kly_module_load`, `kly_module_unload`, and components declared with
  `KLY_COMPONENT`;
- what the field attributes (`KLY_RANGE`, `KLY_UNITS`, `KLY_READ_ONLY`,
  `KLY_TRANSIENT`, `KLY_HIDDEN` and the rest) do;
- how a module reaches engine components (`KLY_MODULE_USES`,
  `KLY_MOD_LOOKUP`) and registers its own (`KLY_MODULE_REGISTER`);
- how the player builds modules (`--modules`, `KLY_INCLUDE_DIR`);
- what the editor shows of a module's components today, which is less than
  you might expect.

The whole module is about sixty lines. The page
[Components and systems](gameplay/components) goes deeper into each piece.

## How a module is put together

A game module is one library with two exported functions and a version
stamp. The engine calls `kly_module_load` when the library loads (at start
and after every rebuild) and `kly_module_unload` before it goes away.

The rule that shapes everything else: **a module links nothing from the
engine.** It can't call `kly_get_id`, `kly_rng_stream` or any other engine
function directly. Instead the engine hands `kly_module_load` a context,
`KlyModuleCtx`, whose `api` member is a table of function pointers
(`KlyModuleApi`, in `include/kly/module.h`) for the ECS, and whose
`host_user` is the runtime's own table (`KlyGameApi`, in
`include/kly/runtime.h`). Headers are for types, macros and `static inline`
helpers (`kly_v3`, `kly_quat_mul`, `kly_field`) only. This is what lets the
same library load into the player, the editor's play process and the test
executables on Linux and Windows alike.

The second rule: **all state that must outlive a reload lives in
components**, which the engine owns. Your library's globals are fresh on
every load.

## Build the engine and copy the example

:::steps
### Build the engine
From the checkout, run `zig build`. You need `zig-out/bin/klyto-player`;
`zig-out/include/` holds a copy of the public headers.

```sh
zig build
ls zig-out/bin
```

Among the files you should see `klyto-editor`, `klyto-example-jac` and
`klyto-player`.

### Copy the example project
Work on a copy, so the generated example stays as it is (`klyto-example-jac`
regenerates `examples/jac` and would overwrite your changes there).

```sh
cp -r examples/jac ~/jac-bobber
```

```powershell
Copy-Item -Recurse examples\jac $HOME\jac-bobber
```

The copy has the example's own module in `src/jac_game/jac_game.c`. You add
a second one next to it.

### Play the copy once with its module
Check that modules build on your machine before adding your own:

```sh
KLY_INCLUDE_DIR=$PWD/include zig-out/bin/klyto-player ~/jac-bobber --modules --headless --ticks 120
```

```powershell
$env:KLY_INCLUDE_DIR = "$PWD\include"; zig-out\bin\klyto-player.exe $HOME\jac-bobber --modules --headless --ticks 120
```

The first run compiles `jac_game` (a few seconds) and cooks the copy's
assets. Among the log lines on stderr you should see the module's own
message, and at the end the tick count on stdout:

```text
[info] jac_game:0: jac_game generation 1 loaded
120 ticks
```
:::

## Where module sources live

`project.kproj` names the project's modules, one `module` node each. The
example's file, in full:

```kdl
project "Jac's First Session" version="0.1.0"
world "Main"
world "Outdoors"
world "Spirit"
pair "Main" "Spirit" mirror="prefetch"
module "jac_game"
start "w:Main/x+0000.y+0000.z+0000"
```

For a module named `NAME`, the runtime compiles:

- every `.c` file in `src/NAME/`, in sorted order, into one library; or,
  when that folder has none,
- the single file `src/NAME.c`.

Headers (`.h`) in `src/NAME/` are watched for hot reload too, and `src/` is
on the include path, so modules can share headers through it. The library is
written to `.klyto/bin/NAME.<n>.so` (`.dll` on Windows), with a new number
`<n>` for every build so a library in use is never overwritten.

:::note
**New projects already have one.** A project made with **New Project** from
the First Person or Third Person template gets `src/game.c` with empty
`kly_module_load` and `kly_module_unload` functions and `module "game"` in its
`project.kproj`. The Empty template has no module.
:::

## Write the module

:::steps
### Declare the module in the project
Open `~/jac-bobber/project.kproj` and add a line after `module "jac_game"`:

```kdl
module "jac_game"
module "bobber"
```

Modules load in this order.

### Create the source file
```sh
mkdir -p ~/jac-bobber/src/bobber
```

Create `~/jac-bobber/src/bobber/bobber.c` and start it with the includes,
the ABI stamp and the storage for an engine component's id:

:::snippet snippets/gameplay-bobber.c#head
:::

`KLY_MODULE_DECLARE()` exports `kly_module_api_version`. The host compares
it with its own `KLY_MODULE_API_VERSION` and refuses a library built against
another version of the module API.

`KLY_MODULE_USES(KlyTransform)` defines the variable that holds the
`KlyTransform` component's id in this library (`KlyTransform__kly_type`).
The engine has its own copy of that variable, but your library can't see
it, so it keeps one and fills it in at load.

### Declare a component
Add the `Bobber` component:

:::snippet snippets/gameplay-bobber.c#component
:::

`KLY_COMPONENT(Bobber, BOBBER_FIELDS)` declares the C struct (one member
per `F(...)` line, in order) and `KLY_COMPONENT_IMPL` defines its type
descriptor, the `KlyTypeDesc` the engine uses for the inspector, zone files,
saves, replay digests and hot-reload migration. Because both come from the
same list, the struct and its description can't drift apart. Put
`KLY_COMPONENT` in a header if several files use the component, and
`KLY_COMPONENT_IMPL` in exactly one `.c` file.

Each `F(type, name, attributes)` line takes a C type the reflection knows:
`bool`, the fixed-width integers (`int8_t` to `uint64_t`), `float`,
`double`, `KlyVec2`, `KlyVec3`, `KlyVec4`, `KlyQuat`, `KlyIVec3`,
`KlyDVec3`, `KlyString` (an owned `char *`), or the name of another
reflected struct. Attributes, which you may combine by writing them one
after the other:

| Attribute | Effect |
| --- | --- |
| `KLY_NONE` | No attribute. |
| `KLY_RANGE(lo, hi)` | Slider range for the inspector. Not enforced at run time: clamp in code if it matters. |
| `KLY_UNITS("m")` | Unit label (`"m"`, `"s"`, `"m/s"`, `"deg"`, ...). |
| `KLY_READ_ONLY` | Shown but not editable: values the code computes. |
| `KLY_HIDDEN` | Not shown. Still saved and still part of the replay digest. |
| `KLY_TRANSIENT` | Never saved and left out of replay digests: caches and values recomputed every tick. |
| `KLY_COLOR` | Edited with a colour picker (`KlyVec3`, `KlyVec4`). |
| `KLY_ASSET_REF` | A `uint64_t` holding an asset GUID. |
| `KLY_ENTITY_REF` | A `uint64_t` holding an entity handle: saves and digests store the target's GUID. |
| `KLY_EDITOR_ONLY` | Stripped from cooked game data. |

In `Bobber`, `height` and `period` are the settings, `time` is the state the
system advances (read-only: you can watch it but shouldn't type into it),
`base_y` and `ready` are bookkeeping nobody needs to see, and `offset` is
recomputed from `time` every tick, so it is transient.

### Write the system
A system is a function the scheduler calls every tick. This one asks for
every entity that has both a `Bobber` and a `KlyTransform`:

:::snippet snippets/gameplay-bobber.c#system
:::

The scheduler calls the function once per batch of matching entities (a
chunk of an archetype table). `it->count` is the number of rows,
`kly_field(it, T, i)` the array of the query's `i`-th term, and `it->dt` the
fixed simulation step (1/60 s by default). Never use wall-clock time in a
system: see [Deterministic replays](gameplay/replays).

`KlyTransform` is zone-local: `pos` is relative to the origin of the
entity's zone, in metres, with +Y up.

### Register everything in load
:::snippet snippets/gameplay-bobber.c#load
:::

In order:

1. `KLY_MOD_LOOKUP(ctx, KlyTransform)` asks the engine for the id of its
   component named `"KlyTransform"` and stores it in the variable
   `KLY_MODULE_USES` made. Do this in every `load`: after a reload the new
   library's variables start at zero.
2. `KLY_MODULE_REGISTER(ctx, Bobber)` registers your component (by its name,
   `"Bobber"`). The first time, the engine creates it; after a reload with a
   changed struct, it migrates the live values field by field.
3. `system_register` adds the system to the `Update` phase. The host tags it
   with your module's id and removes it before the next `load`, so you never
   unregister systems yourself.
4. `kly_mod_logf` writes to the engine's log through the API table.

### Write unload
:::snippet snippets/gameplay-bobber.c#unload
:::

`unload` releases what the module owns outside the ECS: memory it
allocated, queries it created with `query_new`. This module has none. See
[Hot reload](gameplay/hot-reload) for what must go here.

### Check that it compiles
The runtime compiles with `zig cc -std=c17` and the engine headers. You can
run the same compiler yourself for quick feedback:

```sh
zig cc -std=c17 -fsyntax-only -Wall -Wextra -Iinclude ~/jac-bobber/src/bobber/bobber.c
```

No output means no errors and no warnings.
:::

## Put a bobbing crate in the hall

The editor can't add a game module's component yet (see
[below](#in-the-editor)), so you add the entity to the zone file by hand.
Zone files are KDL text: one `entity GUID { ... }` node per entity, one line
per component, fields as properties named after the struct members.

:::steps
### Open the Entrance Hall's zone file
Open `~/jac-bobber/worlds/Main/zones/x+0000.y+0000.z+0000.kzone`. It starts
with the zone node, then the entities: the floor, `player_start`, the crate,
the greeter (with its `JacGreeter radius=4.0` line, a component of the
`jac_game` module) and so on.

### Add an entity at the end of the file
```kdl
entity 7310000000000000001 {
    KlyName name="bobbing_crate"
    KlyTransform { pos 15.0 0.7 18.0; rot 0.0 0.0 0.0 1.0; scale 0.5 0.5 0.5; }
    KlyStaticMesh asset=8614101272992829041 mesh=0
    KlyDynamic
    Bobber height=0.5 period=2.0
}
```

- The number after `entity` is the entity's GUID: any 64-bit value no other
  entity of the project uses. Saves and replay reports name entities by it.
- `asset=8614101272992829041` is the GUID of `assets/kit/crate.gltf`, the
  same model the hall's pushable crate uses (it is in
  `assets/kit/crate.gltf.kmeta`).
- `KlyDynamic` matters: static meshes are cooked into their zone's batch
  when the zone loads, and an entity without `KlyDynamic` (or a moving
  rigid body) wouldn't be drawn where your system puts it.
- `Bobber height=0.5 period=2.0` sets two fields; the others start at zero.

### Play it in a window
```sh
KLY_INCLUDE_DIR=$PWD/include zig-out/bin/klyto-player ~/jac-bobber --modules
```

The log shows both modules loading, in the order of `project.kproj`:

```text
[info] jac_game:0: jac_game generation 1 loaded
[info] bobber:0: bobber generation 1 loaded
```

A small crate floats half a metre up and down every two seconds near the
spot where Jac starts. Walk with W, A, S, D; close the window to quit.
:::

### What just happened

`--modules` made the runtime read the `module` nodes of `project.kproj`
and, for each, collect the sources, run
`zig cc -shared -fPIC -std=c17 -fvisibility=hidden -ffp-contract=off
-fno-fast-math -O0 -g -fsanitize=undefined -fsanitize-trap=undefined` with
`-I<project>/src` and `-I$KLY_INCLUDE_DIR`, and load the result **before any
zone loads**, so the zone loader already knows the `Bobber` component when
it reads the hall. The `zig` it runs is `$ZIG` if set, else `zig` on `PATH`.

Modules are built in debug mode with UndefinedBehaviorSanitizer in trap
mode: undefined behaviour in your code stops the process at the faulty
instruction instead of corrupting state silently.

Then every tick, in the `Update` phase, the scheduler ran `bob_system` on
the one entity that matched, and the renderer drew the crate at its new
transform.

## In the editor {#in-the-editor}

The editor doesn't load game modules into its own process: it builds and
runs them only in the play process. Its ECS therefore doesn't know your
components. In this version that has three consequences, found in the
source (`engine/world/world_zone_file.c`, `engine/editor/ed_zones.c`,
`engine/editor/ed_play.c`):

- When it loads a zone, each module component is skipped with a warning in
  the **Console** panel, for example
  `skipping unknown component "Bobber"`. The **Inspector** shows the
  entity's other components only, so you can't see or edit `Bobber` there.
- **Save** (File > Save, Ctrl+S) rewrites every loaded zone from the
  editor's ECS, without the skipped components.
- **Play** starts the play process from a snapshot of the zones loaded in
  the editor, written the same way, so in those zones the module
  components are missing while you play.

:::shot gameplay-console-unknown
The editor on the example project: the Console lists "skipping unknown component" warnings for JacGreeter and JacDoor (and for KlyLight, KlyPortal and KlyPortalTraveller), and the Inspector shows the greeter without its JacGreeter component
caption: The editor skips components it has no type for, here the example module's.
:::

:::warn
**Don't save these zones from the editor.** Until the editor learns module
types, keep module components in zone files you edit by hand, keep those
files under version control, and play them with `klyto-player --modules`.
Saving a loaded zone in the editor drops its module components. See
[Known issues](reference/known-issues).
:::

What the editor does give you for modules is the play process, with hot
reload, its log in the Console, and a live view of the selected entity's
`KlyTransform` in the **Play** panel: see [Hot reload](gameplay/hot-reload).

## Troubleshooting

**`[warn] ... skipping unknown component "Bobber"` when playing.** The zone
loaded before your module did, or without it. Pass `--modules`; check the
module is listed in `project.kproj`; look further up the log for why it
didn't build.

**`runtime: no engine include directory for module builds (set
KLY_INCLUDE_DIR)`**, followed by a compiler error such as
`fatal error: 'kly/module.h' file not found`. Set `KLY_INCLUDE_DIR` to the
checkout's `include/` (or `zig-out/include`), as an absolute path if you run
from another directory.

**`runtime: game module 'bobber' has no sources under src/`.** The folder
or file name must match the `module` name exactly: `src/bobber/*.c` or
`src/bobber.c`.

**`runtime: game module 'bobber' failed to build:`** followed by the
compiler's output, then `runtime: game module 'bobber' is not running`. Fix
the error the compiler names; the game plays on without the module.

**`compiler not found: zig cc ...`.** No `zig` on `PATH`. Put Zig 0.17.1 on
`PATH` or set `ZIG` to the executable.

**`module 'bobber': dlopen failed: ...: undefined symbol: kly_get_id`** (on
Windows, `LoadLibrary(...) failed`). The module called an engine function
directly, here through the `kly_get` macro of `kly/ecs.h`. Use the API
table: `ctx->api->get_id(...)` or `KLY_MOD_GET(ctx, e, T)`. The same goes
for every non-inline engine function (`kly_rng_*`, `kly_save_*`,
`kly_quat_slerp`, `kly_hash_bytes`, ...).

**`module 'bobber': ... does not export kly_module_load`.** The function is
missing, misspelt, or declared without `KLY_EXPORT` (modules are built with
`-fvisibility=hidden`, so unexported functions are invisible).

**`module 'bobber': ... was built against module API 2, host has 1`.** The
headers you compiled against don't match the engine you run. Point
`KLY_INCLUDE_DIR` at the checkout the player was built from.

**The crate doesn't move.** Check that the entity has `KlyDynamic`, that
`period` isn't zero (the system clamps it to 0.1 s, so a zero still moves,
fast), and that you see `bobber generation 1 loaded` in the log.

## Next

- [Components and systems](gameplay/components): queries, access modes,
  exclusive and parallel systems, the game API.
- [Hot reload](gameplay/hot-reload): change `bobber.c` while the game runs.
- [Deterministic replays](gameplay/replays): record a session and verify
  your module replays exactly.
- [Saves](gameplay/saves): what a save keeps of your components.
- [11. The gameplay module](walkthrough/gameplay): the example's own module,
  `jac_game`, step by step.
- [The license, explained](ship/license): your module's code is yours.
