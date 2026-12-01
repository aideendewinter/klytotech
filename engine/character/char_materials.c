/* Shader-graph material slots of a character (KlyCharacterMaterials, see
 * kly/character.h): which slot a baked material belongs to. */
#include "kly/character.h"

#include <string.h>

KLY_COMPONENT_IMPL(KlyCharacterMaterials, KLY_CHARACTER_MATERIALS_FIELDS)

KlyId kly_char_materials_register(KlyEcs *ecs) {
    KlyId id = kly_component_lookup(ecs, "KlyCharacterMaterials");
    if (!id) id = kly_register(ecs, KlyCharacterMaterials);
    else KlyCharacterMaterials__kly_type = (KlyTypeId)id;
    return id;
}

static bool starts_with(const char *s, const char *prefix) { return strncmp(s, prefix, strlen(prefix)) == 0; }

uint64_t kly_char_material_slot(const KlyCharacterMaterials *m, const char *material) {
    if (!m || !material) return 0;
    if (strcmp(material, "skin") == 0) return m->skin;
    if (strcmp(material, "eyes") == 0) return m->eyes;
    if (strcmp(material, "mouth") == 0) return m->mouth;
    if (strcmp(material, "teeth") == 0) return m->teeth;
    if (strcmp(material, "tongue") == 0) return m->tongue;
    if (strcmp(material, "hair") == 0 || starts_with(material, "hair.") || strcmp(material, "brows") == 0) return m->hair;
    if (starts_with(material, "garment")) return m->garments;
    return m->accessories; /* glasses, jewellery and whatever else the bake adds */
}

static uint32_t bound(int32_t t, const uint32_t *bindless, uint32_t count) {
    return t >= 0 && (uint32_t)t < count && bindless ? bindless[t] : KLY_BINDLESS_NONE;
}

KlyMaterialDesc kly_char_material_desc(const KlyCharMaterial *m, const uint32_t *bindless, uint32_t count) {
    KlyMaterialDesc d = m->desc;
    d.base_color_texture = bound(m->texture, bindless, count);
    if (d.base_color_texture == KLY_BINDLESS_NONE && m->texture >= 0) d.base_color = kly_v4(0.75f, 0.6f, 0.5f, 1);
    uint32_t n = bound(m->normal_texture, bindless, count), orm = bound(m->orm_texture, bindless, count);
    if (n != KLY_BINDLESS_NONE) {
        d.normal_texture = n;
        d.texture_mask |= KLY_MATERIAL_TEX_NORMAL;
    }
    if (orm != KLY_BINDLESS_NONE) {
        d.metal_rough_texture = d.occlusion_texture = orm;
        d.texture_mask |= KLY_MATERIAL_TEX_METAL_ROUGH | KLY_MATERIAL_TEX_OCCLUSION;
    }
    return d;
}
