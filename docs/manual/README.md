# Writing the manual

`docs/manual/` is the source of the documentation on klytotech.dev.
`zig build docs-site` turns it into HTML (`tools/docs-site/`), and
`zig build docs-snippets` compiles every C file under `snippets/` against
`include/`, so code in the guides breaks the build when the API changes.

```sh
zig build docs-site -Ddocs-out=/tmp/site -Ddocs-version=main
```

## Layout

- `manual.kdl`: the navigation. Every page is listed here, in reading order.
- `<section>/<page>.md`: one page per file. A `page` in `manual.kdl` with
  `source=` renders a Markdown file from elsewhere (the files in `docs/`).
- `images/`: screenshots captured by `apps/screenshots` (`zig build
  screenshots -Dshot-set=docs`). `docs/images/` (the README gallery) is
  searched too. **Every image is a capture of the engine or the editor.**
- `snippets/`: C sources included by `:::snippet`.

## A page

```markdown
---
title: Link worlds with a portal
summary: One sentence shown under the title and in search results.
time: 15 minutes
needs: The example project, built
---

Opening paragraph.

## A section

Text, **bold**, *italic*, `code`, [a link](worlds/shifts), [an anchor](gameplay/replays#verify),
[outside](https://example.com).
```

Front matter keys: `title` (required), `summary`, `time`, `needs`,
`platforms`. Guides set `time` and `needs`.

Links to other pages are written as page ids (`section/page`, the path
without `.md`) and may end in `#anchor`; the build fails on a link to a page
or heading that doesn't exist. Headings get anchors from their text
(lower case, spaces to `-`), or set one explicitly: `## Verify a replay {#verify}`.

Markdown supported: `#`–`####` headings, paragraphs, `-` and `1.` lists
(nested by indenting two or more spaces), fenced code with a language (`c`,
`sh`, `powershell`, `kdl`, `zig`, `text`), tables, `>` quotes, inline
code, bold, italic and links. Raw HTML is not.

## Directives

A directive starts with `:::name` on its own line and ends at a line `:::`.

`:::steps` — a numbered sequence. Each `### heading` inside starts a step.

```markdown
:::steps
### Open the Build panel
Choose **View > Build**.

### Pick a tileset
...
:::
```

`:::shot NAME` — a screenshot (`images/NAME.png`). The first line is its
alt text (what the picture shows, for someone who can't see it); an
optional second line, after `caption:`, is the caption.

```markdown
:::shot editor
The editor in the Entrance Hall: viewport, outliner, inspector, Zone Map and the Build panel
caption: The editor on `examples/jac`.
:::
```

A shot that hasn't been captured yet renders as a marked box naming it, and
`--strict` (CI) fails on it; list the shots a page needs in
`images/WANTED.md` with how to frame them.

`:::compare BEFORE AFTER` — two captures of the same view under a before
and after slider. First line: alt text for both; `caption:` as above.

`:::snippet snippets/FILE.c#REGION` — the lines between `// [REGION]` and
`// [/REGION]` in the file, as a C code block (without `#REGION`, the whole
file). Like every directive it needs its closing `:::` line, even though it
has no body:

```markdown
:::snippet snippets/gameplay-bobber.c#system
:::
```

`:::note` and `:::warn` — call-outs. Start with a bold phrase.

## Style

- Write for someone who knows how to program but has never seen the
  engine. Say what each step does and what you should see after it.
- Plain technical prose. The mythic names belong to sections in
  `manual.kdl`, not to the text of guides.
- Every command, flag, panel name, file format and function must exist in
  the engine as it is: check the source, never guess. When a feature is
  missing or rough, say so and link `reference/known-issues`.
- Spelling follows the existing docs: British (colour, optimise).
