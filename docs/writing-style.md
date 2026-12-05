# Writing the manual

The manual (`docs/manual/`, published on klytotech.dev) is written for
**game developers**: people who have made games in Unity, Godot, Unreal or
GameMaker, or want to. They know what a scene, a component, a prefab, a
material and a script are. They don't need to know how the engine works
inside, and they shouldn't have to read a file format to get something done.

## Voice

- Talk to the reader ("you"), in plain words, present tense.
- Lead with what the reader wants to make and what they'll see, then how to
  do it in the editor. Explain an idea only when the reader needs it to
  act, in one or two sentences, with a picture if one helps.
- Use the words game developers use. When Klytotech has its own word
  (zone, world, shift, portal link), say what it is the first time, in
  game terms ("a zone is a room or a stretch of landscape; the engine loads
  and saves it as one piece"), and compare it to the Unity/Godot idea when
  that helps.
- Short paragraphs, short sentences. One idea per paragraph.

## Do it in the editor

- Every task is done in the editor: menus, panels, buttons, fields. Name
  them exactly as the editor shows them, in **bold** (**File > New
  Project**, the **Inspector**, **Add Component**).
- No hand-edited KDL, no terminal, no git, no `zig` commands in guides.
  If something can only be done outside the editor, say so plainly as a
  limitation and tell the lead; don't teach the workaround as the normal
  path.
- File formats, command-line tools, engine internals and C APIs live in
  **Reference** pages, linked from guides ("the file format is in
  Reference > Formats") for readers who want them.

## Leave out

- Engine implementation details (job systems, hashes, caches, memory
  layout, GPU passes, solver internals), unless the reader must know them to
  avoid a mistake; then one sentence on the consequence, not the mechanism.
- Determinism explained as a mechanism. Say what it gives the reader
  (replays, small saves, the same result every run) and the rules scripts
  must follow, in the scripting guide.
- History ("this used to…"), apologies, and promises about future versions.

## Shape of a page

1. Front matter: `title`, `summary` (one sentence, what you'll make or
   learn), `time`.
2. One short paragraph: what you'll make, with a screenshot of the result.
3. Steps as numbered lists, each one action, with a screenshot where the
   reader needs to find something.
4. "What just happened" only when the idea matters later; keep it short.
5. Next steps: links to the next page and related guides.

## Code

- Script code is C, written as component scripts (`docs/scripting.md`):
  short, commented for game developers, complete enough to paste.
- Show the smallest script that does the job. No engine-internal APIs in
  guides; the script API (`kly/script.h`) only.
