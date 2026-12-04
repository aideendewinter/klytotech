#include "kly_test.h"
#include "kly/reflect.h"
#include "kly/log.h"

#define HEALTH_FIELDS(F)                          \
    F(float, current, KLY_RANGE(0.0f, 10000.0f)) \
    F(float, max, KLY_RANGE(1.0f, 10000.0f))     \
    F(bool, invulnerable, KLY_NONE)
KLY_COMPONENT(Health, HEALTH_FIELDS)
KLY_COMPONENT_IMPL(Health, HEALTH_FIELDS)

#define INVENTORY_FIELDS(F)                       \
    F(KlyString, owner, KLY_NONE)                 \
    F(KlyVec(uint32_t), items, KLY_NONE)          \
    F(Health, health, KLY_NONE)                   \
    F(uint64_t, target, KLY_ENTITY_REF)           \
    F(KlyVec3, pos, KLY_UNITS("m"))
KLY_COMPONENT(Inventory, INVENTORY_FIELDS)
KLY_COMPONENT_IMPL(Inventory, INVENTORY_FIELDS)

KLY_TEST(reflect_xmacro_descriptor) {
    KlyTypeRegistry *reg = kly_types_create();
    KlyTypeId hid = kly_types_register(reg, Health__kly_desc());
    KLY_REQUIRE(hid >= KLY_TYPE_BUILTIN_COUNT);
    const KlyTypeDesc *d = kly_types_get(reg, hid);
    KLY_EXPECT_STR(d->name, "Health");
    KLY_EXPECT_EQ_INT(d->size, sizeof(Health));
    KLY_EXPECT_EQ_INT(d->field_count, 3);
    KLY_EXPECT_EQ_INT(d->fields[0].type, KLY_TYPE_F32);
    KLY_EXPECT_EQ_INT(d->fields[2].type, KLY_TYPE_BOOL);
    KLY_EXPECT(d->fields[1].has_range);
    KLY_EXPECT_NEAR(d->fields[1].range_min, 1.0, 0);
    KLY_EXPECT_EQ_INT(d->fields[1].offset, offsetof(Health, max));
    KLY_EXPECT(!d->has_heap);
    KLY_EXPECT_EQ_INT(kly_types_find(reg, "Health"), hid);

    KlyTypeId iid = kly_types_register(reg, Inventory__kly_desc());
    KLY_REQUIRE(iid);
    const KlyTypeDesc *inv = kly_types_get(reg, iid);
    KLY_EXPECT(inv->has_heap);
    KLY_EXPECT_EQ_INT(inv->fields[0].type, KLY_TYPE_STRING);
    KLY_EXPECT_EQ_INT(inv->fields[1].type_desc->kind, KLY_KIND_VECTOR);
    KLY_EXPECT_EQ_INT(inv->fields[1].type_desc->elem_type, KLY_TYPE_U32);
    KLY_EXPECT_EQ_INT(inv->fields[2].type, hid);
    KLY_EXPECT_EQ_INT(inv->fields[3].type, KLY_TYPE_ENTITY);
    KLY_EXPECT_STR(inv->fields[4].units, "m");
    kly_types_destroy(reg);
}

KLY_TEST(reflect_unknown_field_type_fails) {
    KlyTypeRegistry *reg = kly_types_create();
    kly_log_set_stderr(false);
    KlyFieldDesc f[] = { { .name = "x", .type_name = "NoSuchType" } };
    KlyTypeDesc d = { .name = "Broken", .kind = KLY_KIND_STRUCT, .size = 4, .align = 4,
                      .fields = f, .field_count = 1 };
    KLY_EXPECT_EQ_INT(kly_types_register(reg, &d), 0);
    KLY_EXPECT_EQ_INT(kly_types_find(reg, "Broken"), 0);
    kly_log_set_stderr(true);
    kly_types_destroy(reg);
}

KLY_TEST(reflect_deep_copy_equal_hash_fini) {
    KlyTypeRegistry *reg = kly_types_create();
    kly_types_register(reg, Health__kly_desc());
    KlyTypeId iid = kly_types_register(reg, Inventory__kly_desc());
    Inventory a, b;
    kly_value_init(reg, iid, &a, 1);
    kly_value_init(reg, iid, &b, 1);
    a.owner = kly_strdup("Jac");
    kly_vec_push(&a.items, 3u);
    kly_vec_push(&a.items, 5u);
    a.health = (Health){ 50, 100, false };
    KLY_EXPECT(!kly_value_equal(reg, iid, &a, &b));
    kly_value_copy(reg, iid, &b, &a, 1);
    KLY_EXPECT(kly_value_equal(reg, iid, &a, &b));
    KLY_EXPECT(a.owner != b.owner);         /* deep copy */
    KLY_EXPECT(a.items.data != b.items.data);
    KLY_EXPECT_EQ_U64(kly_value_hash(reg, iid, &a, 0), kly_value_hash(reg, iid, &b, 0));
    b.items.data[1] = 6;
    KLY_EXPECT(!kly_value_equal(reg, iid, &a, &b));
    KLY_EXPECT(kly_value_hash(reg, iid, &a, 0) != kly_value_hash(reg, iid, &b, 0));
    kly_value_fini(reg, iid, &a, 1);
    kly_value_fini(reg, iid, &b, 1);
    kly_types_destroy(reg);
}

KLY_TEST(reflect_reregister_keeps_id_and_migrates_by_name) {
    KlyTypeRegistry *reg = kly_types_create();
    KlyFieldDesc v1f[] = {
        { .name = "hp", .type = KLY_TYPE_I32, .offset = 0 },
        { .name = "name", .type = KLY_TYPE_STRING, .offset = 8 },
        { .name = "gone", .type = KLY_TYPE_F32, .offset = 16 },
        { .name = "big", .type = KLY_TYPE_I64, .offset = 24 },
    };
    KlyTypeDesc v1 = { .name = "Mob", .kind = KLY_KIND_STRUCT, .size = 32, .align = 8,
                       .version = 1, .fields = v1f, .field_count = 4 };
    KlyTypeId id = kly_types_register(reg, &v1);
    uint64_t h1 = kly_types_get(reg, id)->layout_hash;

    /* v2: hp becomes float, name moves, gone removed, big shrinks, speed added. */
    KlyFieldDesc v2f[] = {
        { .name = "name", .type = KLY_TYPE_STRING, .offset = 0 },
        { .name = "hp", .type = KLY_TYPE_F32, .offset = 8 },
        { .name = "speed", .type = KLY_TYPE_F32, .offset = 12 },
        { .name = "big", .type = KLY_TYPE_I8, .offset = 16 },
    };
    KlyTypeDesc v2 = { .name = "Mob", .kind = KLY_KIND_STRUCT, .size = 24, .align = 8,
                       .version = 2, .fields = v2f, .field_count = 4 };
    unsigned char old_val[32], new_val[24];
    kly_value_init(reg, id, old_val, 1);
    *(int32_t *)(old_val + 0) = 75;
    *(char **)(old_val + 8) = kly_strdup("goblin");
    *(float *)(old_val + 16) = 2.5f;
    *(int64_t *)(old_val + 24) = 1000; /* doesn't fit in i8 */

    KLY_EXPECT_EQ_INT(kly_types_register(reg, &v2), id);
    const KlyTypeDesc *nd = kly_types_get(reg, id);
    const KlyTypeDesc *od = kly_types_previous(reg, id);
    KLY_REQUIRE(od);
    KLY_EXPECT(nd->layout_hash != h1);
    KLY_EXPECT_EQ_U64(od->layout_hash, h1);

    kly_value_init(reg, id, new_val, 1);
    *(float *)(new_val + 12) = 1.0f; /* default for the new field */
    KlyStrBuf log = { 0 };
    kly_value_migrate(reg, od, old_val, nd, new_val, &log);
    KLY_EXPECT_NEAR(*(float *)(new_val + 8), 75.0, 0);
    KLY_EXPECT_STR(*(char **)(new_val + 0), "goblin");
    KLY_EXPECT_NEAR(*(float *)(new_val + 12), 1.0, 0);
    KLY_EXPECT_EQ_INT(*(int8_t *)(new_val + 16), 0);
    KLY_EXPECT(strstr(kly_sb_cstr(&log), "Mob.gone: removed") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&log), "Mob.big") != NULL);
    kly_sb_free(&log);
    kly_free(*(char **)(old_val + 8));
    kly_value_fini(reg, id, new_val, 1);
    kly_types_destroy(reg);
}

KLY_TEST(reflect_enum_migrates_by_constant_name) {
    KlyTypeRegistry *reg = kly_types_create();
    KlyEnumConst c1[] = { { "Full", 0 }, { "Lod", 1 }, { "None", 2 } };
    KlyTypeDesc e1 = { .name = "Level", .kind = KLY_KIND_ENUM, .constants = c1, .constant_count = 3 };
    KlyTypeId id = kly_types_register(reg, &e1);
    KLY_EXPECT_EQ_INT(kly_types_get(reg, id)->size, 4);
    KLY_EXPECT_STR(kly_enum_name(kly_types_get(reg, id), 1), "Lod");
    KlyEnumConst c2[] = { { "None", 0 }, { "Lod", 5 }, { "Full", 9 } };
    KlyTypeDesc e2 = { .name = "Level", .kind = KLY_KIND_ENUM, .constants = c2, .constant_count = 3 };
    kly_types_register(reg, &e2);
    int32_t src = 1, dst = 0;
    kly_value_migrate(reg, kly_types_previous(reg, id), &src, kly_types_get(reg, id), &dst, NULL);
    KLY_EXPECT_EQ_INT(dst, 5);
    kly_types_destroy(reg);
}

KLY_TEST(reflect_vector_of_structs) {
    KlyTypeRegistry *reg = kly_types_create();
    KlyTypeId hid = kly_types_register(reg, Health__kly_desc());
    KlyTypeDesc vd = { .name = "HealthList", .kind = KLY_KIND_VECTOR, .elem_type = hid };
    KlyTypeId vid = kly_types_register(reg, &vd);
    KlyVec(Health) a = { 0 }, b = { 0 };
    kly_vec_push(&a, (Health){ 1, 2, true });
    kly_value_copy(reg, vid, &b, &a, 1);
    KLY_EXPECT_EQ_INT(b.len, 1);
    KLY_EXPECT(b.data[0].invulnerable);
    KLY_EXPECT(kly_value_equal(reg, vid, &a, &b));
    kly_value_fini(reg, vid, &a, 1);
    kly_value_fini(reg, vid, &b, 1);
    kly_types_destroy(reg);
}

/* KLY_ENUM: names for an integer field, a hint only (same type and layout
 * hash as without it), parsed with implicit and explicit values. */
#define MOOD_FIELDS(F) F(uint32_t, mood, KLY_ENUM("Calm Angry=5 Furious"))
KLY_COMPONENT(Mood, MOOD_FIELDS)
KLY_COMPONENT_IMPL(Mood, MOOD_FIELDS)

KLY_TEST(reflect_enum_names_hint) {
    KlyStr names[8];
    int64_t values[8];
    KLY_REQUIRE(kly_enum_spec_parse("Calm Angry=5  Furious", names, values, 8) == 3);
    KLY_EXPECT(kly_str_eq_c(names[0], "Calm") && values[0] == 0);
    KLY_EXPECT(kly_str_eq_c(names[1], "Angry") && values[1] == 5);
    KLY_EXPECT(kly_str_eq_c(names[2], "Furious") && values[2] == 6);
    KLY_EXPECT_EQ_INT(kly_enum_spec_parse("", names, values, 8), 0);
    KLY_EXPECT_EQ_INT(kly_enum_spec_parse("A B C D", names, values, 2), 4); /* the count, past cap */
    KlyStr n;
    KLY_EXPECT(kly_enum_spec_name("Static Kinematic Dynamic", 2, &n) && kly_str_eq_c(n, "Dynamic"));
    KLY_EXPECT(!kly_enum_spec_name("Static Kinematic Dynamic", 3, &n));
    KlyTypeRegistry *reg = kly_types_create();
    KlyTypeId id = kly_types_register(reg, Mood__kly_desc());
    KLY_REQUIRE(id);
    const KlyTypeDesc *d = kly_types_get(reg, id);
    KLY_EXPECT_EQ_INT(d->fields[0].type, KLY_TYPE_U32);
    KLY_EXPECT_STR(d->fields[0].enum_names, "Calm Angry=5 Furious");
    uint64_t with = d->layout_hash;
    typedef struct MoodPlain { uint32_t mood; } MoodPlain;
    static const KlyFieldDesc plain_fields[] = { { .name = "mood", .type = KLY_TYPE_U32, .offset = 0 } };
    KlyTypeId pid = kly_types_register(reg, &(KlyTypeDesc){ .name = "MoodPlain", .kind = KLY_KIND_STRUCT, .size = sizeof(MoodPlain),
                                                            .align = _Alignof(MoodPlain), .fields = plain_fields, .field_count = 1 });
    KLY_REQUIRE(pid);
    /* the hint isn't layout: the same field without it hashes the same */
    KLY_EXPECT_EQ_U64(kly_types_get(reg, pid)->layout_hash, with);
    kly_types_destroy(reg);
}
