/* Klytotech physics — a project's layers: names for the game layers and
 * the layer pairs that never collide (project.kproj's `physics-layers`). */
#include "kly/kdl.h"
#include "kly/physics.h"

#include <stdio.h>
#include <string.h>

void kly_physics_layers_default(KlyPhysicsLayers *out) {
    memset(out, 0, sizeof *out);
    static const char *const builtin[] = { "Auto", "Static", "Dynamic", "Kinematic", "Sensor", "Character" };
    for (uint32_t l = 0; l < KLY_LAYER_COUNT; ++l) {
        if (l < KLY_LAYER_USER) snprintf(out->names[l], sizeof out->names[l], "%s", builtin[l]);
        else snprintf(out->names[l], sizeof out->names[l], "User%u", l);
    }
}

/* What a world's layer table starts with (no static game layers). */
bool kly_physics_layers_default_collide(uint32_t a, uint32_t b) {
    if (a == KLY_LAYER_AUTO || b == KLY_LAYER_AUTO || a >= KLY_LAYER_COUNT || b >= KLY_LAYER_COUNT) return false;
    bool as = a == KLY_LAYER_STATIC, bs = b == KLY_LAYER_STATIC;
    if (as && bs) return false;
    if (a == KLY_LAYER_SENSOR && (b == KLY_LAYER_SENSOR || bs)) return false;
    if (b == KLY_LAYER_SENSOR && as) return false;
    if (a == KLY_LAYER_CHARACTER && b == KLY_LAYER_CHARACTER) return false;
    return true;
}

int32_t kly_physics_layers_find(const KlyPhysicsLayers *l, const char *name) {
    if (!name || !name[0]) return -1;
    for (uint32_t i = 0; i < KLY_LAYER_COUNT; ++i)
        if (strcmp(l->names[i], name) == 0) return (int32_t)i;
    return -1;
}

/* A layer argument: a name, or a number. */
static int32_t layer_arg(const KlyPhysicsLayers *l, const KlyKdlValue *v) {
    if (!v) return -1;
    if (kly_kdl_is_number(v)) {
        int64_t i = kly_kdl_as_int(v, -1);
        return i > 0 && i < KLY_LAYER_COUNT ? (int32_t)i : -1;
    }
    int32_t i = kly_physics_layers_find(l, kly_kdl_as_str(v, ""));
    return i > 0 ? i : -1;
}

bool kly_physics_layers_read(KlyPhysicsLayers *out, const KlyKdlNode *node) {
    kly_physics_layers_default(out);
    if (!node) return true;
    bool ok = true;
    /* names first, so `ignore` can use them wherever they are */
    kly_kdl_foreach_child(node, c) {
        if (strcmp(c->name, "name") != 0) continue;
        int64_t i = kly_kdl_as_int(kly_kdl_get_arg(c, 0), -1);
        const char *nm = kly_kdl_as_str(kly_kdl_get_arg(c, 1), "");
        if (i < KLY_LAYER_USER || i >= KLY_LAYER_COUNT || !nm[0]) {
            ok = false;
            continue;
        }
        snprintf(out->names[i], sizeof out->names[i], "%s", nm);
    }
    kly_kdl_foreach_child(node, c) {
        if (strcmp(c->name, "name") == 0) continue;
        if (strcmp(c->name, "ignore") != 0) {
            ok = false;
            continue;
        }
        int32_t a = layer_arg(out, kly_kdl_get_arg(c, 0)), b = layer_arg(out, kly_kdl_get_arg(c, 1));
        if (a < 0 || b < 0) {
            ok = false;
            continue;
        }
        out->ignore[a] |= (uint16_t)(1u << b);
        out->ignore[b] |= (uint16_t)(1u << a);
    }
    return ok;
}

bool kly_physics_layers_write(const KlyPhysicsLayers *l, KlyKdlDoc *doc, KlyKdlNode *parent) {
    KlyPhysicsLayers d;
    kly_physics_layers_default(&d);
    bool any = false;
    for (uint32_t i = 0; i < KLY_LAYER_COUNT; ++i) any |= strcmp(l->names[i], d.names[i]) != 0 || l->ignore[i];
    if (!any) return false;
    KlyKdlNode *n = kly_kdl_add(doc, parent, "physics-layers");
    for (uint32_t i = KLY_LAYER_USER; i < KLY_LAYER_COUNT; ++i) {
        if (strcmp(l->names[i], d.names[i]) == 0) continue;
        KlyKdlNode *c = kly_kdl_add(doc, n, "name");
        kly_kdl_arg(doc, c, kly_kdl_int(i));
        kly_kdl_arg(doc, c, kly_kdl_str(doc, l->names[i]));
    }
    for (uint32_t a = 1; a < KLY_LAYER_COUNT; ++a)
        for (uint32_t b = a; b < KLY_LAYER_COUNT; ++b) {
            if (!((l->ignore[a] >> b) & 1u)) continue;
            KlyKdlNode *c = kly_kdl_add(doc, n, "ignore");
            kly_kdl_arg(doc, c, kly_kdl_str(doc, l->names[a]));
            kly_kdl_arg(doc, c, kly_kdl_str(doc, l->names[b]));
        }
    return true;
}
