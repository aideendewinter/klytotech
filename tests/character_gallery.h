/* A few diverse characters shared by the character test suites. */
#ifndef KLY_CHARACTER_GALLERY_H
#define KLY_CHARACTER_GALLERY_H

#include "kly/character.h"

#define GALLERY_COUNT 5

static inline void gallery_character(int i, KlyCharacter *c) {
    kly_char_init(c);
    c->seed = 0x5eed0000u + (uint64_t)i;
    switch (i) {
    case 0:
        c->shape.presentation = 0.1f;
        c->skin.tone = 0.86f;
        c->skin.undertone = KLY_CHAR_UNDERTONE_WARM;
        c->hair.style = KLY_CHAR_HAIR_COILY;
        c->hair.melanin = 0.95f;
        c->hair.volume = 0.7f;
        c->accessories.glasses = KLY_CHAR_GLASSES_ROUND;
        c->accessories.glasses_color = kly_v3(0.75f, 0.55f, 0.20f);
        kly_char_add_garment(c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.85f, 0.55f, 0.15f));
        kly_char_add_garment(c, KLY_CHAR_GARMENT_PANTS, kly_v3(0.15f, 0.20f, 0.35f));
        kly_char_add_garment(c, KLY_CHAR_GARMENT_SHOES, kly_v3(0.9f, 0.9f, 0.88f));
        break;
    case 1:
        c->shape.presentation = -0.8f;
        c->shape.height = 1.63f;
        c->skin.tone = 0.12f;
        c->skin.undertone = KLY_CHAR_UNDERTONE_COOL;
        c->skin.freckles = 0.7f;
        c->hair.style = KLY_CHAR_HAIR_LONG;
        c->hair.melanin = 0.22f;
        c->hair.redness = 0.95f;
        c->hair.length = 0.7f;
        c->accessories.hearing_aids = KLY_CHAR_HEARING_LEFT;
        c->anatomy.chest_size = 0.45f;
        kly_char_add_garment(c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.30f, 0.55f, 0.45f));
        kly_char_add_garment(c, KLY_CHAR_GARMENT_SKIRT, kly_v3(0.45f, 0.18f, 0.35f));
        kly_char_add_garment(c, KLY_CHAR_GARMENT_SHOES, kly_v3(0.15f, 0.12f, 0.1f));
        break;
    case 2:
        c->shape.presentation = 0.9f;
        c->shape.age = 68.0f;
        c->shape.posture = -0.5f;
        c->shape.fat = 0.6f;
        c->shape.fat_abdomen = 0.6f;
        c->shape.height = 1.80f;
        c->skin.tone = 0.55f;
        c->skin.undertone = KLY_CHAR_UNDERTONE_OLIVE;
        c->hair.style = KLY_CHAR_HAIR_SHORT;
        c->hair.facial = KLY_CHAR_FACIAL_FULL_BEARD;
        c->hair.melanin = 0.5f;
        c->hair.gray = 0.75f;
        c->limbs[KLY_CHAR_LEG_LEFT].cut = KLY_CHAR_LIMB_MIDDLE;
        c->limbs[KLY_CHAR_LEG_LEFT].prosthetic = true;
        kly_char_add_garment(c, KLY_CHAR_GARMENT_LONGSLEEVE, kly_v3(0.55f, 0.15f, 0.12f));
        kly_char_add_garment(c, KLY_CHAR_GARMENT_SHORTS, kly_v3(0.35f, 0.32f, 0.25f));
        break;
    case 3:
        c->shape.presentation = -0.2f;
        c->shape.muscle = 0.85f;
        c->shape.shoulder_width = 0.4f;
        c->skin.tone = 0.97f;
        c->skin.vitiligo = 0.55f;
        c->hair.style = KLY_CHAR_HAIR_BOX_BRAIDS;
        c->hair.melanin = 1.0f;
        c->hair.length = 0.6f;
        c->limbs[KLY_CHAR_ARM_RIGHT].cut = KLY_CHAR_LIMB_MIDDLE;
        kly_char_add_garment(c, KLY_CHAR_GARMENT_TOP, kly_v3(0.95f, 0.85f, 0.3f));
        kly_char_add_garment(c, KLY_CHAR_GARMENT_SHORTS, kly_v3(0.1f, 0.1f, 0.12f));
        break;
    default:
        c->shape.age = 9.0f;
        c->skin.tone = 0.40f;
        c->skin.undertone = KLY_CHAR_UNDERTONE_WARM;
        c->hair.style = KLY_CHAR_HAIR_PONYTAIL;
        c->hair.melanin = 0.75f;
        c->hair.dyed = true;
        c->hair.dye = kly_v3(0.25f, 0.55f, 0.85f);
        c->shading = KLY_CHAR_SHADING_TOON;
        kly_char_add_garment(c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.95f, 0.95f, 0.95f));
        kly_char_add_garment(c, KLY_CHAR_GARMENT_SHORTS, kly_v3(0.2f, 0.45f, 0.25f));
        kly_char_add_garment(c, KLY_CHAR_GARMENT_SHOES, kly_v3(0.8f, 0.2f, 0.2f));
        break;
    }
}

#endif
