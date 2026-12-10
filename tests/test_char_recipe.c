/* The character description's parts and wear: .kchar version 2 (round
 * trip, version 1 migration), hashing and equality, the sanitizer's part
 * and wear rules with and without a library, the parts and wear library
 * read from fake .kpb / .kwear files (valid, corrupt, wrong magic,
 * another core base, sorted order, earlier directories first), and the
 * helpers that add and remove parts and wear. No base is needed. */
#include "kly_test.h"
#include "kly/character.h"
#include "kly/fs.h"
#include "kly/log.h"

#include <math.h>
#include <stdio.h>

/* ---- fake library files ---- */

static void put_file(const char *dir, const char *sub, const char *name, const KlyStrBuf *bytes) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, sub);
    kly_fs_mkdirs(path);
    snprintf(path, sizeof path, "%s/%s/%s", dir, sub, name);
    KLY_CHECK(kly_fs_write(path, bytes->data, bytes->len));
}

static KlyCharPartDesc part_desc(const char *id, const char *label, uint64_t core) {
    KlyCharPartDesc d = { 0 };
    snprintf(d.id, sizeof d.id, "%s", id);
    snprintf(d.label, sizeof d.label, "%s", label);
    d.core_hash = core;
    return d;
}

static void add_param(KlyCharPartDesc *d, const char *name, float lo, float hi, float def) {
    KlyCharPartParam *q = &d->params[d->param_count++];
    snprintf(q->name, sizeof q->name, "%s", name);
    q->min = lo, q->max = hi, q->def = def;
}

static void add_conflict(KlyCharPartDesc *d, const char *id) { snprintf(d->conflicts[d->conflict_count++], KLY_CHAR_WEAR_ID_MAX, "%s", id); }

/* The head, then a chunk the library must not need (geometry follows META). */
static void put_part(const char *dir, const KlyCharPartDesc *d) {
    KlyStrBuf sb = { 0 };
    kly_char_part_write_head(d, &sb);
    static const char vert[12] = { 'V', 'E', 'R', 'T', 4, 0, 0, 0, 0, 0, 0, 0 };
    kly_sb_append(&sb, (KlyStr){ vert, sizeof vert });
    char name[64];
    snprintf(name, sizeof name, "%s.kpb", d->id);
    put_file(dir, "parts", name, &sb);
    kly_sb_free(&sb);
}

static KlyCharWearDesc wear_desc(const char *id, const char *label, uint8_t kind, uint64_t core) {
    KlyCharWearDesc d = { 0 };
    snprintf(d.id, sizeof d.id, "%s", id);
    snprintf(d.label, sizeof d.label, "%s", label);
    snprintf(d.author, sizeof d.author, "%s", "Test author");
    snprintf(d.licence, sizeof d.licence, "%s", "CC0");
    snprintf(d.diffuse, sizeof d.diffuse, "%s_diffuse.png", id);
    d.kind = kind;
    d.layer = 3;
    d.core_hash = core;
    return d;
}

static void put_wear(const char *dir, const KlyCharWearDesc *d) {
    KlyStrBuf sb = { 0 };
    kly_char_wear_write_head(d, &sb);
    char name[80];
    snprintf(name, sizeof name, "%s.kwear", d->id);
    put_file(dir, "wear", name, &sb);
    kly_sb_free(&sb);
}

#define CORE 0x5eedc0de12345678ull

/* The proof parts and two wear items: legs_digitigrade can't be worn with
 * boots01; tail lists horns (one side is enough). */
static void make_library_dir(const char *dir) {
    KlyCharPartDesc ears = part_desc("ears_pointed", "Pointed ears", CORE);
    ears.mirror = 1;
    snprintf(ears.rings[ears.ring_count++], KLY_CHAR_RING_NAME_MAX, "ear_l");
    snprintf(ears.rings[ears.ring_count++], KLY_CHAR_RING_NAME_MAX, "ear_r");
    add_param(&ears, "point", 0, 1, 0.5f);
    put_part(dir, &ears);
    KlyCharPartDesc horns = part_desc("horns", "Horns", CORE);
    horns.kind = KLY_CHAR_PART_ADDON;
    horns.material = 1;
    add_param(&horns, "length", 0, 1, 0.4f);
    add_param(&horns, "curl", -1, 1, 0.0f);
    put_part(dir, &horns);
    KlyCharPartDesc tail = part_desc("tail", "Tail", CORE);
    snprintf(tail.rings[tail.ring_count++], KLY_CHAR_RING_NAME_MAX, "sacrum");
    add_param(&tail, "length", 0.2f, 1.5f, 1.0f);
    add_conflict(&tail, "horns");
    put_part(dir, &tail);
    KlyCharPartDesc legs = part_desc("legs_digitigrade", "Digitigrade legs", CORE);
    snprintf(legs.rings[legs.ring_count++], KLY_CHAR_RING_NAME_MAX, "knee_l");
    snprintf(legs.rings[legs.ring_count++], KLY_CHAR_RING_NAME_MAX, "knee_r");
    add_conflict(&legs, "boots01");
    put_part(dir, &legs);
    KlyCharWearDesc boots = wear_desc("boots01", "Boots", KLY_CHAR_WEAR_CLOTHING, CORE);
    put_wear(dir, &boots);
    KlyCharWearDesc shirt = wear_desc("shirt01", "Shirt", KLY_CHAR_WEAR_CLOTHING, CORE);
    put_wear(dir, &shirt);
    KlyCharWearDesc bob = wear_desc("bob01", "Bob", KLY_CHAR_WEAR_HAIR, CORE);
    put_wear(dir, &bob);
}

static void lib_dir(char *buf, size_t cap, const char *name) {
    snprintf(buf, cap, "%s/char_recipe_%s", kly_test_tmpdir(), name);
    kly_fs_remove_tree(buf);
    kly_fs_mkdirs(buf);
}

static uint32_t g_warnings;
static void count_warnings(KlyLogLevel level, const char *file, int line, const char *msg, void *user) {
    KLY_UNUSED(file);
    KLY_UNUSED(line);
    KLY_UNUSED(user);
    if (level == KLY_LOG_WARN && strstr(msg, "character library")) g_warnings++;
}

static KlyCharPart make_part(const char *id, float p0, KlyVec3 color) {
    KlyCharPart p = { .params = { p0 }, .color = color };
    snprintf(p.id, sizeof p.id, "%s", id);
    return p;
}

static KlyCharWear make_wear(const char *id, KlyVec3 tint) {
    KlyCharWear w = { .tint = tint };
    snprintf(w.id, sizeof w.id, "%s", id);
    return w;
}

static void dressed(KlyCharacter *c) {
    kly_char_init(c);
    kly_vec_push(&c->parts, make_part("horns", 0.6f, kly_v3(0.3f, 0.25f, 0.22f)));
    c->parts.data[0].params[1] = -0.25f;
    kly_vec_push(&c->parts, make_part("ears_pointed", 0.8f, kly_v3(0.78f, 0.72f, 0.62f)));
    kly_vec_push(&c->wear, make_wear("shirt01", kly_v3(1, 1, 1)));
    kly_vec_push(&c->wear, make_wear("bob01", kly_v3(0.5f, 0.3f, 0.2f)));
}

/* ---- .kchar ---- */

/* Parts and wear survive a write and a read unchanged, written by id,
 * and writing again gives the same bytes. */
KLY_TEST(char_recipe_kchar_round_trip) {
    KlyCharacter c, d;
    dressed(&c);
    KlyStrBuf a = { 0 }, b = { 0 }, warn = { 0 };
    kly_char_write_kdl(&c, &a);
    const char *text = kly_sb_cstr(&a);
    KLY_EXPECT(strstr(text, "kchar version=2") != NULL);
    KLY_EXPECT(strstr(text, "id=\"horns\"") != NULL);
    KLY_EXPECT(strstr(text, "id=\"bob01\"") != NULL);
    KLY_EXPECT(strstr(text, "params 0.6 -0.25 0.0 0.0") != NULL);
    kly_char_init(&d);
    KlyCharGates g = kly_char_gates_default();
    KLY_EXPECT(kly_char_read_kdl(&d, kly_sb_str(&a), &g, &warn));
    if (warn.len) fprintf(stderr, "    %s", kly_sb_cstr(&warn));
    KLY_EXPECT(warn.len == 0);
    KLY_EXPECT(kly_char_equal(&c, &d));
    KLY_EXPECT_EQ_U64(kly_char_hash(&c), kly_char_hash(&d));
    KLY_REQUIRE(d.parts.len == 2 && d.wear.len == 2);
    KLY_EXPECT_STR(d.parts.data[0].id, "horns");
    KLY_EXPECT_STR(d.wear.data[1].id, "bob01");
    kly_char_write_kdl(&d, &b);
    KLY_EXPECT(a.len == b.len && memcmp(a.data, b.data, a.len) == 0);
    /* an id longer than the description holds is cut (and then malformed
     * ids are dropped by the sanitizer, not here) */
    const char *long_id = "kchar version=2\ncharacter {\n parts {\n  - id=\"abcdefghijklmnopqrstuvwxyz_0123456789\"\n }\n}\n";
    kly_sb_clear(&warn);
    KLY_EXPECT(kly_char_read_kdl(&d, kly_str(long_id), &g, &warn));
    KLY_REQUIRE(d.parts.len == 1);
    KLY_EXPECT_EQ_INT((int)strlen(d.parts.data[0].id), KLY_CHAR_PART_ID_MAX - 1);
    KLY_EXPECT(strstr(kly_sb_cstr(&warn), "too long") != NULL);
    kly_sb_free(&a);
    kly_sb_free(&b);
    kly_sb_free(&warn);
    kly_char_fini(&c);
    kly_char_fini(&d);
}

/* The retired ear point shape: a pointed ear in an old file (version 1,
 * or version 2 of an earlier release) becomes the pointed-ears part with
 * the value as its point, and the shape is cleared, so only the part
 * points the ear; a round ear adds nothing; the writer no longer writes
 * the field. */
KLY_TEST(char_recipe_kchar_v1_migration) {
    KlyCharGates g = kly_char_gates_default();
    KlyCharacter c;
    kly_char_init(&c);
    KlyStrBuf warn = { 0 };
    KLY_EXPECT(kly_char_read_kdl(&c, kly_str("kchar version=1\ncharacter {\n shape ear_point=0.7\n}\n"), &g, &warn));
    KLY_REQUIRE(c.parts.len == 1);
    KLY_EXPECT_STR(c.parts.data[0].id, "ears_pointed");
    KLY_EXPECT(c.parts.data[0].params[0] == 0.7f);
    KLY_EXPECT(c.shape.ear_point == 0.0f); /* no slider effect left over */
    KLY_EXPECT(c.wear.len == 0);
    /* written back, the field is gone and it reads the same */
    KlyStrBuf a = { 0 };
    kly_char_write_kdl(&c, &a);
    KLY_EXPECT(strstr(kly_sb_cstr(&a), "ear_point") == NULL);
    KlyCharacter d;
    kly_char_init(&d);
    KLY_EXPECT(kly_char_read_kdl(&d, kly_sb_str(&a), &g, &warn));
    KLY_EXPECT(kly_char_equal(&c, &d));
    /* round ears: nothing */
    KLY_EXPECT(kly_char_read_kdl(&c, kly_str("kchar version=1\ncharacter {\n shape ear_point=0.0\n}\n"), &g, &warn));
    KLY_EXPECT(c.parts.len == 0 && c.shape.ear_point == 0.0f);
    /* a version 2 file an earlier release wrote with the slider: the same */
    KLY_EXPECT(kly_char_read_kdl(&c, kly_str("kchar version=2\ncharacter {\n shape ear_point=0.7\n}\n"), &g, &warn));
    KLY_REQUIRE(c.parts.len == 1);
    KLY_EXPECT(c.parts.data[0].params[0] == 0.7f && c.shape.ear_point == 0.0f);
    /* a file that already names the part keeps its own point */
    const char *both = "kchar version=1\ncharacter {\n shape ear_point=0.4\n parts {\n  - id=\"ears_pointed\" {\n   params 0.9 0 0 0\n  }\n }\n}\n";
    KLY_EXPECT(kly_char_read_kdl(&c, kly_str(both), &g, &warn));
    KLY_REQUIRE(c.parts.len == 1);
    KLY_EXPECT(c.parts.data[0].params[0] == 0.9f);
    KLY_EXPECT(c.shape.ear_point == 0.0f);
    kly_sb_free(&a);
    kly_sb_free(&warn);
    kly_char_fini(&c);
    kly_char_fini(&d);
}

/* The retired ear point is no control: never available, refused by
 * kly_char_set, left alone by randomize and cleared by sanitizing. */
KLY_TEST(char_recipe_ear_point_retired) {
    KlyCharGates g = kly_char_gates_default();
    int32_t i = kly_char_param_find("ear_point");
    KLY_REQUIRE(i >= 0);
    KLY_EXPECT(kly_char_param_info((uint32_t)i)->flags & KLY_CHAR_PARAM_RETIRED);
    KlyCharacter c;
    kly_char_init(&c);
    KLY_EXPECT(!kly_char_param_available(&c, (uint32_t)i, &g));
    KLY_EXPECT(!kly_char_set(&c, (uint32_t)i, 0.8f, &g));
    KLY_EXPECT(c.shape.ear_point == 0.0f);
    for (uint64_t seed = 1; seed < 40; ++seed) {
        kly_char_randomize(&c, &g, seed, KLY_CHAR_RANDOM_ALL);
        KLY_EXPECT(c.shape.ear_point == 0.0f);
    }
    c.shape.ear_point = 0.6f;
    KLY_EXPECT(kly_char_sanitize(&c, &g) >= 1);
    KLY_EXPECT(c.shape.ear_point == 0.0f);
    kly_char_fini(&c);
}

/* Every part and wear field takes part in equality and the hash. */
KLY_TEST(char_recipe_hash_and_equal) {
    KlyCharacter a, b;
    dressed(&a);
    kly_char_init(&b);
    kly_char_copy(&b, &a);
    KLY_EXPECT(kly_char_equal(&a, &b));
    uint64_t h = kly_char_hash(&a);
    KLY_EXPECT_EQ_U64(kly_char_hash(&b), h);
    /* bytes after an id's end don't count */
    memset(b.parts.data[0].id + 6, 'x', KLY_CHAR_PART_ID_MAX - 7);
    b.parts.data[0].id[5] = 0;
    KLY_EXPECT(kly_char_equal(&a, &b));
    KLY_EXPECT_EQ_U64(kly_char_hash(&b), h);
    for (int k = 0; k < 7; ++k) {
        kly_char_copy(&b, &a);
        switch (k) {
        case 0: b.parts.data[0].id[0] = 'g'; break;
        case 1: b.parts.data[1].params[3] = 0.01f; break;
        case 2: b.parts.data[0].color.y += 0.01f; break;
        case 3: b.wear.data[0].id[0] = 't'; break;
        case 4: b.wear.data[1].tint.z = 0.9f; break;
        case 5: b.wear.len--; break;
        case 6: { /* the order counts */
            KlyCharPart t = b.parts.data[0];
            b.parts.data[0] = b.parts.data[1];
            b.parts.data[1] = t;
        } break;
        }
        KLY_EXPECT(!kly_char_equal(&a, &b));
        KLY_EXPECT(kly_char_hash(&b) != h);
    }
    kly_char_fini(&a);
    kly_char_fini(&b);
}

/* ---- sanitizing ---- */

/* Without a library: malformed and repeated ids go, non-finite values and
 * colours outside 0..1 are fixed, unknown ids stay; a second pass finds
 * nothing. */
KLY_TEST(char_recipe_sanitize_without_library) {
    KlyCharGates g = kly_char_gates_default();
    KlyCharacter c;
    kly_char_init(&c);
    kly_vec_push(&c.parts, make_part("horns", NAN, kly_v3(2, -1, NAN)));
    kly_vec_push(&c.parts, make_part("", 0, kly_v3(0, 0, 0)));             /* empty */
    kly_vec_push(&c.parts, make_part("Horns Big", 0, kly_v3(0, 0, 0)));    /* not a-z0-9_ */
    kly_vec_push(&c.parts, make_part("horns", 0.3f, kly_v3(0, 0, 0)));     /* repeated */
    KlyCharPart full = make_part("x", 0, kly_v3(0, 0, 0));
    memset(full.id, 'a', sizeof full.id);                                  /* no end */
    kly_vec_push(&c.parts, full);
    kly_vec_push(&c.parts, make_part("someones_wings", 5.0f, kly_v3(0.5f, 0.5f, 0.5f))); /* unknown: kept, unclamped */
    kly_vec_push(&c.wear, make_wear("shirt01", kly_v3(NAN, 1.5f, -0.2f)));
    kly_vec_push(&c.wear, make_wear("shirt01", kly_v3(1, 1, 1)));
    kly_vec_push(&c.wear, make_wear("bad id!", kly_v3(1, 1, 1)));
    uint32_t fixes = kly_char_sanitize(&c, &g);
    KLY_EXPECT(fixes >= 9);
    KLY_REQUIRE(c.parts.len == 2 && c.wear.len == 1);
    KLY_EXPECT_STR(c.parts.data[0].id, "horns");
    KLY_EXPECT(c.parts.data[0].params[0] == 0.0f);
    KLY_EXPECT(c.parts.data[0].color.x == 1.0f && c.parts.data[0].color.y == 0.0f);
    KlyVec3 def = KLY_CHAR_PART_COLOR_DEFAULT;
    KLY_EXPECT(c.parts.data[0].color.z == def.z);
    KLY_EXPECT_STR(c.parts.data[1].id, "someones_wings");
    KLY_EXPECT(c.parts.data[1].params[0] == 5.0f);
    KLY_EXPECT(c.wear.data[0].tint.x == 1.0f && c.wear.data[0].tint.y == 1.0f && c.wear.data[0].tint.z == 0.0f);
    KLY_EXPECT_EQ_INT(kly_char_sanitize(&c, &g), 0);
    KLY_EXPECT(kly_char_id_valid("legs_digitigrade", KLY_CHAR_PART_ID_MAX));
    KLY_EXPECT(!kly_char_id_valid("legs-digitigrade", KLY_CHAR_PART_ID_MAX));
    KLY_EXPECT(!kly_char_id_valid("", KLY_CHAR_PART_ID_MAX));
    kly_char_fini(&c);
}

/* With a library: parameters clamped to their declared ranges and unused
 * ones zeroed, a part conflicting with an earlier part dropped, a wear
 * item conflicting with a part dropped (the part stays). */
KLY_TEST(char_recipe_sanitize_with_library) {
    char dir[1024];
    lib_dir(dir, sizeof dir, "sanitize");
    make_library_dir(dir);
    const char *dirs[1] = { dir };
    KlyCharLibrary *lib = kly_char_library_open(dirs, 1, CORE);
    KLY_REQUIRE(kly_char_library_part_count(lib) == 4);
    KlyCharGates g = kly_char_gates_default();
    KlyCharacter c;
    kly_char_init(&c);
    kly_vec_push(&c.parts, make_part("horns", 3.0f, kly_v3(0.5f, 0.5f, 0.5f)));
    c.parts.data[0].params[1] = -4.0f; /* curl: -1..1 */
    c.parts.data[0].params[2] = 0.5f;  /* horns declare two */
    kly_vec_push(&c.parts, make_part("tail", 0.0f, kly_v3(0.5f, 0.5f, 0.5f)));             /* tail lists horns: dropped */
    kly_vec_push(&c.parts, make_part("legs_digitigrade", 0.0f, kly_v3(0.5f, 0.5f, 0.5f))); /* no parameters */
    c.parts.data[2].params[0] = 0.25f;
    kly_vec_push(&c.parts, make_part("someones_wings", 9.0f, kly_v3(0.5f, 0.5f, 0.5f)));   /* unknown: kept */
    kly_vec_push(&c.wear, make_wear("boots01", kly_v3(1, 1, 1))); /* the legs win */
    kly_vec_push(&c.wear, make_wear("shirt01", kly_v3(1, 1, 1)));
    uint32_t fixes = kly_char_sanitize_with_library(&c, &g, lib);
    KLY_EXPECT_EQ_INT(fixes, 6);
    KLY_REQUIRE(c.parts.len == 3 && c.wear.len == 1);
    KLY_EXPECT_STR(c.parts.data[0].id, "horns");
    KLY_EXPECT(c.parts.data[0].params[0] == 1.0f && c.parts.data[0].params[1] == -1.0f && c.parts.data[0].params[2] == 0.0f);
    KLY_EXPECT_STR(c.parts.data[1].id, "legs_digitigrade");
    KLY_EXPECT(c.parts.data[1].params[0] == 0.0f);
    KLY_EXPECT_STR(c.parts.data[2].id, "someones_wings");
    KLY_EXPECT(c.parts.data[2].params[0] == 9.0f);
    KLY_EXPECT_STR(c.wear.data[0].id, "shirt01");
    KLY_EXPECT_EQ_INT(kly_char_sanitize_with_library(&c, &g, lib), 0);
    /* the first of two conflicting parts stays, whichever it is */
    kly_vec_clear(&c.parts);
    kly_vec_push(&c.parts, make_part("tail", 1.0f, kly_v3(0.5f, 0.5f, 0.5f)));
    kly_vec_push(&c.parts, make_part("horns", 0.5f, kly_v3(0.5f, 0.5f, 0.5f)));
    KLY_EXPECT_EQ_INT(kly_char_sanitize_with_library(&c, &g, lib), 1);
    KLY_REQUIRE(c.parts.len == 1);
    KLY_EXPECT_STR(c.parts.data[0].id, "tail");
    kly_char_fini(&c);
    kly_char_library_close(lib);
    kly_fs_remove_tree(dir);
}

/* ---- the library ---- */

/* Valid files are listed in id order with their META; corrupt files,
 * files of the other kind, bad ranges and files of another core base are
 * skipped with one warning each; an id already found in an earlier
 * directory is skipped without one. */
KLY_TEST(char_recipe_library_scan) {
    char dir[1024], dir2[1024];
    lib_dir(dir, sizeof dir, "scan");
    lib_dir(dir2, sizeof dir2, "scan2");
    make_library_dir(dir);
    /* corrupt: a part's head cut inside META */
    KlyCharPartDesc cut = part_desc("antlers", "Antlers", CORE);
    add_param(&cut, "size", 0, 1, 0.5f);
    KlyStrBuf sb = { 0 };
    kly_char_part_write_head(&cut, &sb);
    sb.len -= 6;
    put_file(dir, "parts", "antlers.kpb", &sb);
    /* wrong magic: a wear head named as a part */
    kly_sb_clear(&sb);
    KlyCharWearDesc w = wear_desc("cape01", "Cape", KLY_CHAR_WEAR_CLOTHING, CORE);
    kly_char_wear_write_head(&w, &sb);
    put_file(dir, "parts", "cape01.kpb", &sb);
    /* a default outside its range */
    KlyCharPartDesc bad = part_desc("fins", "Fins", CORE);
    add_param(&bad, "size", 1, 0, 0.5f);
    put_part(dir, &bad);
    /* another core base */
    KlyCharPartDesc other = part_desc("snout", "Snout", CORE + 1);
    put_part(dir, &other);
    /* a wear kind that doesn't exist */
    KlyCharWearDesc wk = wear_desc("mask01", "Mask", 9, CORE);
    put_wear(dir, &wk);
    /* not a part file at all, and a file the scan ignores */
    KlyStrBuf junk = { 0 };
    kly_sb_append_c(&junk, "hello");
    put_file(dir, "parts", "notes.kpb", &junk);
    put_file(dir, "parts", "readme.txt", &junk);
    /* the second directory: horns again (skipped), and gloves */
    KlyCharPartDesc horns2 = part_desc("horns", "Other horns", CORE);
    put_part(dir2, &horns2);
    KlyCharWearDesc gloves = wear_desc("gloves01", "Gloves", KLY_CHAR_WEAR_CLOTHING, CORE);
    put_wear(dir2, &gloves);

    g_warnings = 0;
    int sink = kly_log_add_sink(count_warnings, NULL);
    const char *dirs[3] = { dir, dir2, "/nonexistent/char_recipe" };
    KlyCharLibrary *lib = kly_char_library_open(dirs, 3, CORE);
    kly_log_remove_sink(sink);
    KLY_EXPECT_EQ_INT(g_warnings, 6); /* antlers, cape01, fins, snout, mask01, notes */
    KLY_REQUIRE(kly_char_library_part_count(lib) == 4);
    static const char *const part_order[4] = { "ears_pointed", "horns", "legs_digitigrade", "tail" };
    for (uint32_t i = 0; i < 4; ++i) KLY_EXPECT_STR(kly_char_library_part(lib, i)->id, part_order[i]);
    KLY_REQUIRE(kly_char_library_wear_count(lib) == 4);
    static const char *const wear_order[4] = { "bob01", "boots01", "gloves01", "shirt01" };
    for (uint32_t i = 0; i < 4; ++i) KLY_EXPECT_STR(kly_char_library_wear(lib, i)->id, wear_order[i]);
    KLY_EXPECT(kly_char_library_part(lib, 4) == NULL && kly_char_library_wear(lib, 4) == NULL);
    /* META as written */
    const KlyCharPartDesc *h = kly_char_library_find_part(lib, "horns");
    KLY_REQUIRE(h != NULL);
    KLY_EXPECT_STR(h->label, "Horns"); /* the first directory's */
    KLY_EXPECT(h->kind == KLY_CHAR_PART_ADDON && h->material == 1 && h->param_count == 2);
    KLY_EXPECT_STR(h->params[1].name, "curl");
    KLY_EXPECT(h->params[1].min == -1.0f && h->params[1].max == 1.0f && h->params[1].def == 0.0f);
    KLY_EXPECT_EQ_U64(h->core_hash, CORE);
    KLY_EXPECT(h->path && strstr(h->path, "horns.kpb") != NULL);
    const KlyCharPartDesc *e = kly_char_library_find_part(lib, "ears_pointed");
    KLY_REQUIRE(e != NULL);
    KLY_EXPECT(e->mirror == 1 && e->ring_count == 2);
    KLY_EXPECT_STR(e->rings[1], "ear_r");
    const KlyCharWearDesc *b = kly_char_library_find_wear(lib, "bob01");
    KLY_REQUIRE(b != NULL);
    KLY_EXPECT(b->kind == KLY_CHAR_WEAR_HAIR && b->layer == 3);
    KLY_EXPECT_STR(b->label, "Bob");
    KLY_EXPECT_STR(b->author, "Test author");
    KLY_EXPECT_STR(b->licence, "CC0");
    KLY_EXPECT_STR(b->diffuse, "bob01_diffuse.png");
    KLY_EXPECT_STR(b->normal, "");
    KLY_EXPECT(kly_char_library_find_part(lib, "antlers") == NULL);
    KLY_EXPECT(kly_char_library_find_part(lib, "nothing") == NULL);
    /* conflicts, from either side */
    KLY_EXPECT(kly_char_library_conflict(lib, "tail", "horns"));
    KLY_EXPECT(kly_char_library_conflict(lib, "horns", "tail"));
    KLY_EXPECT(kly_char_library_conflict(lib, "legs_digitigrade", "boots01"));
    KLY_EXPECT(!kly_char_library_conflict(lib, "horns", "boots01"));
    kly_char_library_close(lib);
    /* any core base: snout is in */
    g_warnings = 0;
    sink = kly_log_add_sink(count_warnings, NULL);
    lib = kly_char_library_open(dirs, 1, 0);
    kly_log_remove_sink(sink);
    KLY_EXPECT_EQ_INT(g_warnings, 5);
    KLY_EXPECT(kly_char_library_find_part(lib, "snout") != NULL);
    kly_char_library_close(lib);
    /* the directories' order decides which horns */
    const char *rev[2] = { dir2, dir };
    sink = kly_log_add_sink(count_warnings, NULL);
    lib = kly_char_library_open(rev, 2, CORE);
    kly_log_remove_sink(sink);
    KLY_EXPECT_STR(kly_char_library_find_part(lib, "horns")->label, "Other horns");
    kly_char_library_close(lib);
    /* an empty library */
    lib = kly_char_library_create();
    KLY_EXPECT(kly_char_library_part_count(lib) == 0 && kly_char_library_wear_count(lib) == 0);
    KLY_EXPECT(kly_char_library_find_part(lib, "horns") == NULL);
    kly_char_library_close(lib);
    kly_sb_free(&sb);
    kly_sb_free(&junk);
    kly_fs_remove_tree(dir);
    kly_fs_remove_tree(dir2);
}

/* Adding a part gives it its defaults and takes off what it conflicts
 * with; adding wear takes off the parts it conflicts with; an unknown or
 * repeated id isn't added. */
KLY_TEST(char_recipe_add_and_remove) {
    char dir[1024];
    lib_dir(dir, sizeof dir, "add");
    make_library_dir(dir);
    const char *dirs[1] = { dir };
    KlyCharLibrary *lib = kly_char_library_open(dirs, 1, CORE);
    KlyCharacter c;
    kly_char_init(&c);
    KLY_EXPECT(kly_char_add_part(&c, lib, "horns"));
    KLY_EXPECT(!kly_char_add_part(&c, lib, "horns"));
    KLY_EXPECT(!kly_char_add_part(&c, lib, "wings"));
    KLY_REQUIRE(c.parts.len == 1);
    KLY_EXPECT(c.parts.data[0].params[0] == 0.4f && c.parts.data[0].params[1] == 0.0f);
    KlyVec3 def = KLY_CHAR_PART_COLOR_DEFAULT;
    KLY_EXPECT(memcmp(&c.parts.data[0].color, &def, sizeof def) == 0);
    KLY_EXPECT(kly_char_add_wear(&c, lib, "boots01"));
    KLY_EXPECT(!kly_char_add_wear(&c, lib, "boots01"));
    KLY_EXPECT(c.wear.len == 1 && c.wear.data[0].tint.x == 1.0f);
    /* the tail replaces the horns; digitigrade legs take the boots off */
    KLY_EXPECT(kly_char_add_part(&c, lib, "tail"));
    KLY_EXPECT(kly_char_find_part(&c, "horns") < 0 && kly_char_find_part(&c, "tail") == 0);
    KLY_EXPECT(kly_char_add_part(&c, lib, "legs_digitigrade"));
    KLY_EXPECT(c.wear.len == 0);
    /* boots back on: the legs go */
    KLY_EXPECT(kly_char_add_wear(&c, lib, "boots01"));
    KLY_EXPECT(kly_char_find_part(&c, "legs_digitigrade") < 0 && kly_char_find_wear(&c, "boots01") == 0);
    KLY_EXPECT_EQ_INT(kly_char_sanitize_with_library(&c, &(KlyCharGates){ 0 }, lib), 0);
    KLY_EXPECT(kly_char_remove_part(&c, "tail"));
    KLY_EXPECT(!kly_char_remove_part(&c, "tail"));
    KLY_EXPECT(kly_char_remove_wear(&c, "boots01"));
    KLY_EXPECT(c.parts.len == 0 && c.wear.len == 0);
    kly_char_fini(&c);
    kly_char_library_close(lib);
    kly_fs_remove_tree(dir);
}
