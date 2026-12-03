/* A seeded zone generator ("ruins") and a small host program that
 * registers it with the runtime, marks a zone as generated and plays.
 * Used by docs/manual/worlds/generators.md. */
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/kdl.h"
#include "kly/rng.h"
#include "kly/runtime.h"
#include "kly/wfc.h"
#include "kly/world.h"
#include "kly/zonegen.h"

#include <stdio.h>
#include <string.h>

// [generator]
/* Bump when the generator's output changes for the same input. */
#define RUINS_VERSION 1u

/* Runs on a streaming I/O job thread: it may only read its input and write
 * into `out`. Everything it produces must follow from `in` alone. */
static bool ruins_generate(const KlyZoneGenInput *in, KlyZoneSink *out, void *user) {
    (void)user;
    /* Parameters from the world file:
     *   generator name="ruins" pillars=12 size=32.0 tiles=#false */
    int64_t pillars = 8;
    double size_m = 32.0;
    bool tiles = false;
    if (in->params) {
        pillars = kly_kdl_as_int(kly_kdl_get_prop(in->params, "pillars"), pillars);
        size_m = kly_kdl_as_float(kly_kdl_get_prop(in->params, "size"), size_m);
        tiles = kly_kdl_as_bool(kly_kdl_get_prop(in->params, "tiles"), tiles);
    }

    /* Tiles: when the world's tileset fits its cells, the runtime passes a
     * seam lattice. Solving this cell's block through it gives the same
     * tiles whichever neighbour generates first. */
    bool ok = true;
    if (tiles && in->seams) {
        KlyWfc *wfc = kly_wfc_create();
        KlyWfcResult r = { 0 };
        ok = kly_wfc_lattice_solve(wfc, in->seams, in->cell.x, in->cell.y, in->cell.z, out->tiles, &r);
        kly_wfc_result_free(&r);
        kly_wfc_destroy(wfc);
    }

    /* Spawns: one RNG seeded from the zone's seed, drawn in a fixed order
     * (one statement per draw: C leaves the order of function arguments
     * open), and ids derived from the same seed, so every run spawns the
     * same entities with the same GUIDs. */
    float half = (float)(size_m * 0.5);
    KlyZoneSpawn floor_slab = {
        .id = kly_zone_spawn_id(in->seed, 0),
        .type = "ruin_floor",
        .pos = kly_v3(half, -0.5f, half),
        .rot = kly_quat_identity(),
    };
    kly_zone_sink_spawn(out, &floor_slab);

    KlyRng rng = kly_rng_seed(in->seed, 1);
    for (int64_t n = 1; n <= pillars; ++n) {
        float x = (float)(kly_rng_f64(&rng) * size_m);
        float z = (float)(kly_rng_f64(&rng) * size_m);
        float turn = kly_rng_f32(&rng) * 2.0f * KLY_PI;
        KlyZoneSpawn sp = {
            .id = kly_zone_spawn_id(in->seed, (uint64_t)n),
            .type = "ruin_pillar",
            .pos = kly_v3(x, 0.0f, z),
            .rot = kly_quat_axis_angle(kly_v3(0, 1, 0), turn),
        };
        kly_zone_sink_spawn(out, &sp);
    }
    return ok;
}
// [/generator]

// [spawn]
/* Main thread: gives a generated entity its components. The entity already
 * has its GUID, KlyTransform, (InZone, zone) and the type as its name. */
static void on_spawn(void *user, KlyRuntime *rt, KlyEntity e, const char *type) {
    (void)user;
    KlyEcs *ecs = kly_runtime_ecs(rt);
    if (strcmp(type, "ruin_floor") == 0) {
        /* A static 32 x 1 x 32 m slab whose top is at y = 0, where a new game puts the player. */
        KlyRigidBody rb = kly_rigid_body_default(KLY_MOTION_STATIC);
        kly_set_id(ecs, e, KLY_ID(KlyRigidBody), &rb);
        kly_set(ecs, e, KlyCollider, { .type = KLY_SHAPE_BOX, .half_extents = kly_v3(16.0f, 0.5f, 16.0f) });
    } else if (strcmp(type, "ruin_pillar") == 0) {
        KlyAssetDb *db = kly_runtime_assets(rt);
        kly_set(ecs, e, KlyStaticMesh,
                { .asset = db ? kly_assets_find(db, "kit/pillar.gltf") : 0, .mesh = 0, .material = 0 });
    }
}
// [/spawn]

// [host]
int main(int argc, char **argv) {
    const char *project = argc > 1 ? argv[1] : "MyGame";
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){
        .project_path = project,
        .assets = true,
        .hooks = { .spawn = on_spawn },
    });
    if (!rt) return 1;

    /* 1. Register the generator for every cell of world "Ruins". */
    KlyZoneGenId id = kly_zone_generator_register(kly_runtime_zone_generators(rt), &(KlyZoneGenDesc){
        .name = "ruins",          /* matches generator name="ruins" in Ruins.kworld */
        .world_key = "Ruins",
        .whole_world = true,
        .version = RUINS_VERSION,
        .generate = ruins_generate,
    });
    if (!id) return 1;

    /* 2. Mark the zones to generate, before any of them streams in. */
    KlyWorld *w = kly_runtime_world(rt, "Ruins");
    for (uint32_t i = 0; w && i < kly_world_zone_count(w); ++i) {
        KlyZoneKey z = kly_world_zone_at(w, i);
        kly_world_zone_set_generator(w, z, (KlyZoneGenerator){
            .generated = true, .seed = kly_world_zone_seed(w, z), .version = RUINS_VERSION });
    }

    /* 3. Play: zones load (and generate) as the player reaches them. */
    if (!kly_runtime_new_game(rt)) return 1;
    kly_runtime_run_ticks(rt, 60);

    /* 4. Check: the first pillar of each zone (spawn 1), found by its GUID. */
    KlyEcs *ecs = kly_runtime_ecs(rt);
    for (uint32_t i = 0; w && i < kly_world_zone_count(w); ++i) {
        KlyZoneKey z = kly_world_zone_at(w, i);
        uint64_t seed = kly_wfc_zone_seed(kly_world_seed(w), z);
        KlyEntity e = kly_entity_by_guid(ecs, kly_zone_spawn_id(seed, 1));
        const KlyTransform *t = e ? kly_get(ecs, e, KlyTransform) : NULL;
        char fq[KLY_ZONE_FQID_MAX];
        kly_world_zone_fqid(w, z, fq, sizeof fq);
        if (t) printf("%s: first pillar at %.2f %.2f %.2f\n", fq, (double)t->pos.x, (double)t->pos.y, (double)t->pos.z);
        else printf("%s: not loaded\n", fq);
    }
    kly_runtime_destroy(rt);
    return 0;
}
// [/host]
