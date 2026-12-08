---
title: Anim Graphs
summary: Every control of the Anim Graphs panel, which makes, opens, compiles and previews animation graphs.
---

An animation graph is a state machine with blend trees that decides
which clips a character plays, like Unity's Animator Controller. The
graph itself is drawn and edited as nodes in the **Graph** panel. The
**Anim Graphs** panel is the companion to it: it makes new graphs, lists
the project's animation graphs and opens them in the Graph panel,
compiles the open one and shows its errors, and drives a live preview of
the selected character, where you set the graph's parameters and jump
between its states by hand.

:::shot tools-anim-graphs
The Anim Graphs panel with the greeter selected: anim/greeter.kgraph listed with its Edit button, Compile, the status Compiled into graph, and the Preview section with Drive the preview with the graph ticked, near ticked, distance at 4, the line Base: wave and a button and fade button for idle and wave
caption: The Anim Graphs panel.
:::

## Open it

- Choose **View > Anim Graphs**. It is open by default, docked at the
  bottom of the editor.

To open a graph for editing, press **Edit** next to it in this panel, or
double-click the `.kgraph` file in the **Assets** panel. Both open it in
the **Graph** panel; double-clicking doesn't bring up Anim Graphs.

## Controls

From top to bottom:

| Control | What it does |
| --- | --- |
| Name box | The name of the next new graph. Empty means the selected entity's name (or `graph` with nothing selected). |
| **New Animation Graph** | Writes `assets/anim/<name>.kgraph` and opens it in the Graph panel. If the selected entity has a rig, a clip player or an animator, it also gets an **Animator** playing the new graph (its clip player is removed). Same as **Tools > New Animation Graph**. |
| *Animation graphs* list | Every animation graph under `assets/`, each with **Edit**, which opens it in the Graph panel. Shader graphs (also `.kgraph`) aren't listed. With none it says *No animation graphs (.kgraph) under assets/.* |
| **Compile** | Shown while the Graph panel holds an animation graph. Compiles it, so the preview plays this version. Next to it: *(saved with File > Save)*. |
| Status | What the last action did: *Editing ...*, *Created ... for ...*, *Compiled into graph ...*, *Compile failed: N diagnostics*, *Could not open ...*, *Could not write ...*. |
| Diagnostics | After a failed compile, one line per problem: *node N: message*. The node also carries a badge in the Graph panel. |

The list is refreshed every couple of seconds, so graphs you add outside
the editor show up on their own.

## Preview

The preview plays the selected entity's animator through the compiled
graph, on a private copy: nothing you do here changes the scene. It needs
an entity with an **Animator**; without one the section says *Select an
entity with a KlyAnimator to preview its graph.*

| Control | What it does |
| --- | --- |
| **Drive the preview with the graph** | Turns the preview on. Then: *Play / pause with the Animation panel's transport.* |
| Parameters | One per graph parameter: a number to drag for a float or int, a checkbox for a bool, and **Fire** for a trigger. |
| Layer lines | Each layer's current state and time (`Base: idle  t=1.20`), or the transition in progress (`Base: idle -> wave (40%)`). |
| State buttons | One per state: click it to jump straight to that state. |
| **fade** | Beside each state button: cross-fades to that state over 0.3 s. |

Press play in the [Animation panel](editor-tools/animation) (or **Alt+A**)
to run the preview. The Graph panel highlights the active state, the
running transition and the clips playing.

## Shortcuts

| Key | What it does | When |
| --- | --- | --- |
| **Ctrl+S** | Saves the open graph and the other documents. | Anim Graphs or Graph panel focused |
| **Alt+A** | Plays or pauses the preview. | not typing |

Editing nodes (adding, linking, deleting, copying) happens in the Graph
panel; see [Animation graphs](look/anim-graphs#node-reference).

## Files and undo

- **New Animation Graph** writes `assets/anim/<name>.kgraph` at once.
  Giving the entity its **Animator** is one undo step; the file stays.
- The open graph is written when you save. The game plays the saved
  graph; the preview plays the compiled one.
- The file format is in [Reference > File formats](reference/formats#kgraph).

## Limitations

- **New Animation Graph replaces an existing graph.** Its tooltip says
  the selected entity's **Animator** gets the new graph only when it has
  none yet, but an entity that already has a graph gets the new one in
  its place. Select nothing, or an entity without an animator, to make a
  graph without assigning it, or undo the assignment with **Ctrl+Z**.
  See [Known issues](reference/known-issues).

## See also

- [Animation graphs](look/anim-graphs): build and preview a graph step
  by step, and the node reference.
- [7. A greeter that waves](walkthrough/greeter): the greeter's graph.
- [Animation and Shape Keys](editor-tools/animation): the clips a graph
  plays, and the transport that runs the preview.
- [Timeline](editor-tools/timeline): animation tracks play over the
  graph.
