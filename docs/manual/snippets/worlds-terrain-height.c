/* A small command-line tool (not a game module): loads a project, reads the
 * terrain tile of one column of the Outdoors world and prints the surface
 * height at a world position. Link it against the engine like the apps in
 * apps/. */
#include "kly/mem.h"
#include "kly/terrain.h"
#include "kly/world.h"

#include <stdio.h>
#include <stdlib.h>

// [height]
static int print_height(const char *root, const char *world_key, double x, double z) {
    KlyStrBuf err = { 0 };
    KlyProject *p = kly_project_load(root, NULL, &err); /* no ECS needed */
    if (!p) {
        fprintf(stderr, "%s\n", kly_sb_cstr(&err));
        kly_sb_free(&err);
        return 1;
    }
    KlyWorld *w = kly_project_world(p, world_key);
    /* Settings come from the world's `terrain` node; tiles from
     * <root>/worlds/<world>/terrain/<column>.kterr. */
    KlyTerrain *t = w ? kly_terrain_create(&(KlyTerrainDesc){ .world = w, .root = root }) : NULL;
    int rc = 1;
    if (t) {
        KlyTerrainColumn c = kly_terrain_column_at(t, x, z);
        kly_terrain_load_columns(t, &c, 1);
        float h;
        char id[48];
        kly_terrain_column_format(c, id, sizeof id);
        if (kly_terrain_height_at(t, x, z, &h)) {
            printf("column %s: height %.3f m%s\n", id, (double)h, kly_terrain_hole_at(t, x, z) ? " (hole)" : "");
            rc = 0;
        } else {
            printf("column %s has no terrain tile\n", id);
        }
        kly_terrain_destroy(t);
    }
    kly_project_destroy(p);
    return rc;
}
// [/height]

int main(int argc, char **argv) {
    if (argc != 5) {
        fprintf(stderr, "usage: %s PROJECT WORLD X Z\n", argv[0]);
        return 2;
    }
    return print_height(argv[1], argv[2], strtod(argv[3], NULL), strtod(argv[4], NULL));
}
