/* A hand-written game module (src/spinners/spinners.c): a component, a
 * system that runs over every entity with it through a query, and an
 * observer that runs when the component is added. Scripts are the usual
 * way; this is for code that wants the ECS directly.
 * docs/scripting.md, "Systems, queries and events". */
// [module]
#include "kly/module.h"

#include <math.h>

/* The component: registered by this module, shown in the Inspector. */
#define SPINNER_FIELDS(F)                                        \
    F(float, degrees_per_second, KLY_UNITS("deg/s"))             \
    F(uint32_t, turns, KLY_READ_ONLY)                            \
    F(float, angle, KLY_HIDDEN)
KLY_COMPONENT(Spinner, SPINNER_FIELDS)
KLY_COMPONENT_IMPL(Spinner, SPINNER_FIELDS)

/* An engine component this module uses: its id is looked up in load(). */
KLY_MODULE_USES(KlyTransform)

KLY_MODULE_DECLARE()

/* The system: called once per tick with batches of matching entities.
 * Field 0 is the query's first term (Spinner), field 1 its second. */
static void spin_system(KlyIter *it) {
    Spinner *sp = kly_field(it, Spinner, 0);
    KlyTransform *tr = kly_field(it, KlyTransform, 1);
    for (uint32_t i = 0; i < it->count; ++i) {
        sp[i].angle += sp[i].degrees_per_second * it->dt;
        if (sp[i].angle >= 360.0f) {
            sp[i].angle -= 360.0f;
            sp[i].turns++;
        }
        tr[i].rot = kly_quat_axis_angle(kly_v3(0, 1, 0), sp[i].angle * (KLY_PI / 180.0f));
    }
}

/* An observer: runs when a Spinner is added, after its value is made. */
static void spinner_added(KlyEcs *ecs, KlyEntity e, KlyId id, void *data, void *user) {
    (void)ecs, (void)e, (void)id, (void)user;
    Spinner *sp = data;
    if (sp->degrees_per_second == 0) sp->degrees_per_second = 90;
}

KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    KLY_MODULE_REGISTER_DESC(ctx, Spinner, .on_add = spinner_added);
    KLY_MOD_LOOKUP(ctx, KlyTransform);
    KLY_MODULE_TYPES_DONE(ctx); /* the editor wants the types only */

    ctx->api->system_register(ctx, &(KlySystemDesc){
        .name = "spin",
        .phase = KLY_PHASE_UPDATE,
        .query = { .terms = {
            { KLY_ID(Spinner), KLY_ACCESS_WRITE, KLY_OPER_AND },
            { KLY_ID(KlyTransform), KLY_ACCESS_WRITE, KLY_OPER_AND },
        } },
        .fn = spin_system,
    });
    kly_mod_logf(ctx, KLY_LOG_INFO, "spinners loaded (generation %u)", ctx->generation);
}

KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) { (void)ctx; }
// [/module]
