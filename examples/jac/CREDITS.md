# Credits

Jac's First Session is the Klytotech example project. Its architecture kit
(walls, floors, ceilings, doors, the crate, the lamps, the paintings and their
textures under `assets/kit/`) is made by its generator, `gen_jac.c`, and shares
Klytotech's license.

The furniture and props come from these packs, in `assets/thirdparty/`. The
installed editor's copy of the example has them; in a source checkout `zig build
example-assets -Dfetch-art` fetches them (they aren't committed), and the
project runs without them. Their authors ask for no attribution, and we give it
anyway: when you ship something made from this project, keep these credits.

| Pack | Author | License | What we use |
| --- | --- | --- | --- |
| [KayKit Furniture Bits 1.0](https://kaylousberg.itch.io/furniture-bits) ([source](https://github.com/KayKit-Game-Assets/KayKit-Furniture-Bits-1.0)) | Kay Lousberg | [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/) | `armchair_pillows`, `couch_pillows`, `table_low`, `table_medium_long`, `chair_A_wood`, `lamp_standing`, `lamp_table`, `rug_oval_B`, `rug_rectangle_stripes_A`, `cabinet_medium_decorated`, `cabinet_small_decorated`, `shelf_B_large_decorated`, `book_set`, `cactus_medium_A`, `cactus_small_B`, `pictureframe_standing_A` |
| [KayKit Medieval Hexagon Pack 1.0](https://kaylousberg.itch.io/kaykit-medieval-hexagon) ([source](https://github.com/KayKit-Game-Assets/KayKit-Medieval-Hexagon-Pack-1.0)) | Kay Lousberg | [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/) | `barrel`, `crate_A_big`, `crate_B_small`, `sack`, `wheelbarrow`, `resource_lumber`, `bucket_water`, `rock_single_C`, `rock_single_E`, `tree_single_B`, `tree_single_A_cut` |
