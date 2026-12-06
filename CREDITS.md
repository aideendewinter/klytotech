# Credits

Klytotech's own code, shaders, procedural art and the example project's
architecture kit are its authors' work, under the [license](LICENSE). This
file credits the third-party content the engine and its example use. CC0
content asks for no attribution; we give it anyway.

Content dependencies are fetched by `zig build` from `build.zig.zon`, never
committed. Art packs are named `art_*` there, and `tools/check-deps.sh`
holds a table of their licenses: it fails a pack that has no row, or whose
license is anything but CC0 or CC-BY (never share-alike, non-commercial or
no-derivatives), or whose own license file says otherwise.

## Example project art

[`examples/jac`](examples/jac) dresses its rooms and the Meadow with models
from these packs, fetched only on request:

```sh
zig build example-assets -Dfetch-art
```

installs the models it uses into `examples/jac/assets/thirdparty/` (ignored
by git). The example runs without them: its architecture, lamps, paintings,
plinths, benches, screens and bookcases, its terrain and its plants are
generated (`examples/jac/gen_jac.c`), and the packs' props are drawn only,
never collided with. The example ships its own
[credits](examples/jac/CREDITS.md), so games started from it keep them.

| Pack | Author | License | What we use |
| --- | --- | --- | --- |
| [KayKit Furniture Bits 1.0](https://kaylousberg.itch.io/furniture-bits) ([source](https://github.com/KayKit-Game-Assets/KayKit-Furniture-Bits-1.0), commit `96d5930`) | [Kay Lousberg](https://www.kaylousberg.com) | [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/) | Couch, armchairs, tables, chairs, lamps, rugs, cabinets, shelves, books, cacti and a standing picture frame in the Entrance Hall, the Gallery and the Library |
| [KayKit Medieval Hexagon Pack 1.0](https://kaylousberg.itch.io/kaykit-medieval-hexagon) ([source](https://github.com/KayKit-Game-Assets/KayKit-Medieval-Hexagon-Pack-1.0), commit `84fa4e9`) | [Kay Lousberg](https://www.kaylousberg.com) | [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/) | Barrel, crates, sack, bucket, wheelbarrow, lumber, rocks, stumps and trees around the Meadow; its pines and stones also scattered over the Outdoors as model foliage |

## Character base

`klyto-charbase` compiles the character creator's base body, its shape and
expression targets, eyes, teeth, tongue, eyelashes and the starter clothes
and hair from these packs when the engine is built
(`share/klytotech/character`). Only their assets are used; the importer
reimplements MakeHuman's file formats and uses none of its code. The build
also writes `share/klytotech/licenses/makehuman-assets.txt`, which names
each MakeHuman item the engine ships (the eyes, teeth, tongue and
eyelashes in the base, and every clothing and hair item in
[`tools/charbase/wear.list`](tools/charbase/wear.list)) with its author,
licence (all CC0) and copyright lines; game builds include it with the
engine's other licences.

| Pack | Author | License | What we use |
| --- | --- | --- | --- |
| [MakeHuman 1.x](https://github.com/makehumancommunity/makehuman) (commit `a8bc2d5`) | The MakeHuman team | Assets [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/) | The base mesh, the macro and modelling targets, the skeleton's joint positions and skin weights |
| [MakeHuman extra targets](https://github.com/makehumancommunity/extra-targets) (commit `7eaba34`) | The MakeHuman community | [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/) | The 52 face units (`faceunits01`) behind the expressions |
| [MakeHuman-2 asset repository](https://github.com/Makehuman-2/MH2_Asset_Repository_CCO), hm08 system assets | The MakeHuman community | [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/) | Eyes (`high-poly`), teeth (`teeth_base`), tongue (`tongue01`), eyelashes (`eyelashes01`) and the starter clothes and hair: `female_sportsuit01`, `male_casualsuit06`, `shoes02`, `shoes03`, `short03`, `bob02`, `long01`, `ponytail01` |

## Data

Built into the engine.

| Data | Author | License | Used for |
| --- | --- | --- | --- |
| [Yale Bright Star Catalogue, 5th revised edition](http://tdc-www.harvard.edu/catalogs/bsc5.html) | D. Hoffleit and W. H. Warren Jr. (Yale University Observatory, 1991) | Public domain ([notice](third_party/notices/bsc5.txt)) | The positions, brightness and colours of the 9,096 stars of catalogue skies (`engine/celestial/stars_bsc5.inc`, made by `tools/gen-stars.py`) |

## Fonts

Built into the engine or the editor, or used by tests only.

| Font | Author | License | Used for |
| --- | --- | --- | --- |
| [Inter 4.1](https://github.com/rsms/inter) | The Inter Project Authors | [SIL OFL 1.1](https://openfontlicense.org) | The editor's text; the default game UI text (built into the engine and every game, used when a project ships no fonts) |
| [JetBrains Mono 2.304](https://github.com/JetBrains/JetBrainsMono) | The JetBrains Mono Project Authors | [SIL OFL 1.1](https://openfontlicense.org) | Code and numbers in the editor |
| [Font Awesome Free 6.7.2](https://fontawesome.com) | Fonticons, Inc. | Icons [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/), font [SIL OFL 1.1](https://openfontlicense.org) | Editor icons (the solid style) |
| [Source Sans 3](https://github.com/adobe-fonts/source-sans) | Adobe | [SIL OFL 1.1](https://openfontlicense.org) | Text tests |
| [Noto Sans Arabic, Noto Sans Hebrew](https://github.com/notofonts) | The Noto Project Authors | [SIL OFL 1.1](https://openfontlicense.org) | Right-to-left text tests |
