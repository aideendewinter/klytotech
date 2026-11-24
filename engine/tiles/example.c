/* Built-in example tileset: a small interior kit for the Room tool.
 *
 * Walls are whole cells. Side sockets: W joins wall to wall along the wall's
 * run, S is a wall's side (facing a room or the outside), F/A/C are floor,
 * room-air and ceiling edges, O is outside air. Vertical faces are free. Wall
 * pieces also declare which neighbours they join (connects), so the Room
 * tool's wall layout picks straight runs, corners and junctions exactly. The
 * door sits on the Opening layer and only fits an aligned wall_door. */
#include "tiles/tiles_internal.h"

static const char example_text[] =
    "tileset \"interior\" version=1 {\n"
    "    grid 2.0 3.0 2.0\n"
    "    tags \"wall\" \"doorway\" \"floor\" \"ceiling\" \"air\" \"outside\"\n"
    "    socket \"W\"\n"
    "    socket \"S\"\n"
    "    socket \"F\"\n"
    "    socket \"A\"\n"
    "    socket \"C\"\n"
    "    socket \"O\"\n"
    "    socket \"open\" any=#true\n"
    "    socket \"v\" vertical=#true\n"
    "    compat \"S\" \"F\"\n"
    "    compat \"S\" \"A\"\n"
    "    compat \"S\" \"C\"\n"
    "    compat \"S\" \"O\"\n"
    "    tile \"wall\" mesh=\"kit/wall.glb\" weight=10 rotations=2 {\n"
    "        faces px=\"W\" nx=\"W\" pz=\"S\" nz=\"S\" top=\"v\" bottom=\"v\"\n"
    "        tags \"wall\"\n"
    "        connects \"px\" \"nx\"\n"
    "    }\n"
    "    tile \"wall_window\" mesh=\"kit/wall_window.glb\" weight=3 rotations=2 {\n"
    "        faces px=\"W\" nx=\"W\" pz=\"S\" nz=\"S\" top=\"v\" bottom=\"v\"\n"
    "        tags \"wall\"\n"
    "        connects \"px\" \"nx\"\n"
    "        exterior-only\n"
    "    }\n"
    "    tile \"wall_corner\" mesh=\"kit/wall_corner.glb\" weight=10 rotations=4 {\n"
    "        faces px=\"W\" nx=\"S\" pz=\"W\" nz=\"S\" top=\"v\" bottom=\"v\"\n"
    "        tags \"wall\"\n"
    "        connects \"px\" \"pz\"\n"
    "    }\n"
    "    tile \"wall_t\" mesh=\"kit/wall_t.glb\" weight=10 rotations=4 {\n"
    "        faces px=\"W\" nx=\"W\" pz=\"W\" nz=\"S\" top=\"v\" bottom=\"v\"\n"
    "        tags \"wall\"\n"
    "        connects \"px\" \"nx\" \"pz\"\n"
    "    }\n"
    "    tile \"wall_x\" mesh=\"kit/wall_x.glb\" weight=10 {\n"
    "        faces sides=\"W\" top=\"v\" bottom=\"v\"\n"
    "        tags \"wall\"\n"
    "        connects \"px\" \"nx\" \"pz\" \"nz\"\n"
    "    }\n"
    "    tile \"wall_end\" mesh=\"kit/wall_end.glb\" weight=10 rotations=4 {\n"
    "        faces px=\"W\" nx=\"S\" pz=\"S\" nz=\"S\" top=\"v\" bottom=\"v\"\n"
    "        tags \"wall\"\n"
    "        connects \"px\"\n"
    "    }\n"
    "    tile \"pillar\" mesh=\"kit/pillar.glb\" weight=10 {\n"
    "        faces sides=\"S\" top=\"v\" bottom=\"v\"\n"
    "        tags \"wall\"\n"
    "        connects\n"
    "    }\n"
    "    tile \"wall_door\" mesh=\"kit/wall_door.glb\" weight=10 rotations=2 {\n"
    "        faces px=\"W\" nx=\"W\" pz=\"S\" nz=\"S\" top=\"v\" bottom=\"v\"\n"
    "        tags \"doorway\"\n"
    "        connects \"px\" \"nx\"\n"
    "    }\n"
    "    tile \"floor\" mesh=\"kit/floor.glb\" weight=10 {\n"
    "        faces sides=\"F\" top=\"v\" bottom=\"v\"\n"
    "        tags \"floor\"\n"
    "    }\n"
    "    tile \"ceiling\" mesh=\"kit/ceiling.glb\" weight=10 {\n"
    "        faces sides=\"C\" top=\"v\" bottom=\"v\"\n"
    "        tags \"ceiling\"\n"
    "    }\n"
    "    tile \"air\" weight=10 {\n"
    "        faces sides=\"A\" top=\"v\" bottom=\"v\"\n"
    "        tags \"air\"\n"
    "        empty\n"
    "    }\n"
    "    tile \"outside\" weight=10 {\n"
    "        faces sides=\"O\" top=\"v\" bottom=\"v\"\n"
    "        tags \"outside\"\n"
    "        empty\n"
    "    }\n"
    "    tile \"door\" layer=\"opening\" mesh=\"kit/door.glb\" weight=10 rotations=2 {\n"
    "        faces sides=\"open\" top=\"v\" bottom=\"v\"\n"
    "        on \"structure\" \"wall_door\" align=#true\n"
    "    }\n"
    "}\n";

const char *kly_tileset_example_text(void) { return example_text; }

bool kly_tileset_load_example(KlyTileset *ts) {
    KlyTilesetError err;
    bool ok = kly_tileset_parse(ts, kly_str(example_text), &err);
    if (!ok) kly_log_error("example tileset: line %u: %s", err.line, err.msg);
    return ok;
}
