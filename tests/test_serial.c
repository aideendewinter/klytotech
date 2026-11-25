#include "kly_test.h"
#include "kly/kdl.h"
#include "kly/rng.h"
#include "kly/serial.h"

#include <math.h>
#include <stdlib.h>

/* ---- KDL ---- */

KLY_TEST(kdl_parse_basics) {
    const char *src =
        "// a zone file\n"
        "zone \"x+0000.y+0000.z+0000\" name=\"Entrance Hall\" cells=1 {\n"
        "    entity guid=0x1f00 {\n"
        "        Transform { pos 0.0 1.5 -2; scale 1 1 1 }\n"
        "    }\n"
        "    /- entity guid=2\n"
        "    flags #true #false #null big=18446744073709551615 neg=-0b101\n"
        "    raw #\"C:\\path \"quoted\"\"#\n"
        "    esc \"tab\\tnew\\nline \\u{263A}\" /* inline */ n=1_000\n"
        "    (u8)typed 7\n"
        "    cont 1 \\\n"
        "         2\n"
        "}\n";
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    bool ok = kly_kdl_parse(&doc, kly_str(src));
    if (!ok) fprintf(stderr, "%s\n", doc.error);
    KLY_REQUIRE(ok);
    const KlyKdlNode *zone = kly_kdl_child(&doc.root, "zone");
    KLY_REQUIRE(zone);
    KLY_EXPECT_STR(kly_kdl_as_str(kly_kdl_get_arg(zone, 0), NULL), "x+0000.y+0000.z+0000");
    KLY_EXPECT_STR(kly_kdl_as_str(kly_kdl_get_prop(zone, "name"), NULL), "Entrance Hall");
    KLY_EXPECT_EQ_INT(zone->child_count, 6); /* slashdashed node dropped */
    const KlyKdlNode *ent = kly_kdl_child(zone, "entity");
    KLY_EXPECT_EQ_U64(kly_kdl_as_uint(kly_kdl_get_prop(ent, "guid"), 0), 0x1f00);
    const KlyKdlNode *tr = kly_kdl_child(ent, "Transform");
    const KlyKdlNode *pos = kly_kdl_child(tr, "pos");
    KLY_EXPECT_NEAR(kly_kdl_as_float(kly_kdl_get_arg(pos, 1), 0), 1.5, 0);
    KLY_EXPECT_EQ_INT(kly_kdl_get_arg(pos, 2)->type, KLY_KDL_INT);
    KLY_EXPECT(kly_kdl_child(tr, "scale") != NULL);
    const KlyKdlNode *flags = kly_kdl_child(zone, "flags");
    KLY_EXPECT(kly_kdl_as_bool(kly_kdl_get_arg(flags, 0), false));
    KLY_EXPECT_EQ_INT(kly_kdl_get_arg(flags, 2)->type, KLY_KDL_NULL);
    KLY_EXPECT_EQ_U64(kly_kdl_as_uint(kly_kdl_get_prop(flags, "big"), 0), UINT64_MAX);
    KLY_EXPECT_EQ_INT(kly_kdl_as_int(kly_kdl_get_prop(flags, "neg"), 0), -5);
    KLY_EXPECT_STR(kly_kdl_as_str(kly_kdl_get_arg(kly_kdl_child(zone, "raw"), 0), NULL), "C:\\path \"quoted\"");
    const KlyKdlNode *esc = kly_kdl_child(zone, "esc");
    KLY_EXPECT_STR(kly_kdl_as_str(kly_kdl_get_arg(esc, 0), NULL), "tab\tnew\nline \xE2\x98\xBA");
    KLY_EXPECT_EQ_INT(kly_kdl_as_int(kly_kdl_get_prop(esc, "n"), 0), 1000);
    KLY_EXPECT_STR(kly_kdl_child(zone, "typed")->annotation, "u8");
    KLY_EXPECT_EQ_INT(kly_kdl_child(zone, "cont")->arg_count, 2);
    kly_kdl_free(&doc);
}

KLY_TEST(kdl_errors_report_line) {
    const char *bad[] = { "a {\n b\n", "a \"unterminated\n", "a b=\n", "}\n", "a 12x\n", "a {} b\n" };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bad); ++i) {
        KlyKdlDoc doc;
        kly_kdl_init(&doc);
        KLY_EXPECT(!kly_kdl_parse(&doc, kly_str(bad[i])));
        KLY_EXPECT(doc.error[0] != 0);
        KLY_EXPECT(doc.error_line >= 1);
        kly_kdl_free(&doc);
    }
}

/* The parser and writer walk nesting with explicit stacks: a 100k-deep
 * document parses, writes and parses back (it used to stop at 128 levels,
 * and the recursion would have overflowed the stack long before 100k). */
KLY_TEST(kdl_deep_nesting_parses_and_writes_iteratively) {
    enum { DEPTH = 100000 };
    KlyStrBuf src = { 0 };
    for (int i = 0; i < DEPTH; ++i) kly_sb_append_c(&src, i & 1 ? "b 1 {" : "a {");
    kly_sb_append_c(&src, "/-gone { x { y; }; }\nleaf x=2");
    for (int i = 0; i < DEPTH; ++i) kly_sb_append_c(&src, "}");
    kly_sb_append_c(&src, "\nafter\n");
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KLY_REQUIRE(kly_kdl_parse(&doc, kly_str(kly_sb_cstr(&src))));
    KLY_EXPECT_EQ_INT(doc.root.child_count, 2);
    const KlyKdlNode *n = doc.root.first_child;
    uint32_t depth = 0;
    while (n->first_child) {
        KLY_REQUIRE(n->child_count == 1); /* the slashdashed node is gone */
        n = n->first_child;
        depth++;
    }
    KLY_EXPECT_EQ_INT(depth, DEPTH);
    KLY_EXPECT_STR(n->name, "leaf");
    KLY_EXPECT_EQ_INT(kly_kdl_as_int(kly_kdl_get_prop(n, "x"), 0), 2);
    KLY_EXPECT_STR(doc.root.last_child->name, "after");
    KlyStrBuf out = { 0 }, out2 = { 0 };
    kly_kdl_write(&doc.root, &out);
    KlyKdlDoc back;
    kly_kdl_init(&back);
    KLY_REQUIRE(kly_kdl_parse(&back, kly_str(kly_sb_cstr(&out))));
    kly_kdl_write(&back.root, &out2);
    KLY_EXPECT(out.len == out2.len && memcmp(out.data, out2.data, out.len) == 0);
    KLY_EXPECT(out.len < (size_t)DEPTH * 300); /* indentation is capped: linear in the node count */
    /* unbalanced: still an error, not a crash */
    KlyKdlDoc bad;
    kly_kdl_init(&bad);
    src.len = 0;
    for (int i = 0; i < DEPTH; ++i) kly_sb_append_c(&src, "a {");
    KLY_EXPECT(!kly_kdl_parse(&bad, kly_str(kly_sb_cstr(&src))));
    KLY_EXPECT(strstr(bad.error, "expected '}'") != NULL);
    kly_kdl_free(&bad);
    kly_kdl_free(&back);
    kly_kdl_free(&doc);
    kly_sb_free(&out);
    kly_sb_free(&out2);
    kly_sb_free(&src);
}

KLY_TEST(kdl_write_roundtrip_deterministic) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *n = kly_kdl_add(&doc, NULL, "world");
    kly_kdl_arg(&doc, n, kly_kdl_str(&doc, "Main"));
    kly_kdl_prop(&doc, n, "seed", kly_kdl_uint(0xdeadbeefcafef00dull));
    kly_kdl_prop(&doc, n, "cell", kly_kdl_float(128.0));
    kly_kdl_prop(&doc, n, "odd name", kly_kdl_str(&doc, "with \"quotes\"\n"));
    KlyKdlNode *c = kly_kdl_add(&doc, n, "true"); /* reserved word must be quoted */
    kly_kdl_arg(&doc, c, kly_kdl_float(0.1));
    kly_kdl_arg(&doc, c, kly_kdl_float(-INFINITY));
    kly_kdl_arg(&doc, c, kly_kdl_bool(false));
    KlyStrBuf a = { 0 }, b = { 0 };
    kly_kdl_write(&doc.root, &a);
    KlyKdlDoc doc2;
    kly_kdl_init(&doc2);
    KLY_REQUIRE(kly_kdl_parse(&doc2, kly_sb_str(&a)));
    kly_kdl_write(&doc2.root, &b);
    KLY_EXPECT_STR(kly_sb_cstr(&a), kly_sb_cstr(&b));
    const KlyKdlNode *w = kly_kdl_child(&doc2.root, "world");
    KLY_EXPECT_EQ_U64(kly_kdl_as_uint(kly_kdl_get_prop(w, "seed"), 0), 0xdeadbeefcafef00dull);
    KLY_EXPECT_STR(kly_kdl_as_str(kly_kdl_get_prop(w, "odd name"), NULL), "with \"quotes\"\n");
    KLY_EXPECT(strstr(kly_sb_cstr(&a), "cell=128.0") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&a), "\"true\" 0.1 #-inf #false") != NULL);
    kly_sb_free(&a);
    kly_sb_free(&b);
    kly_kdl_free(&doc);
    kly_kdl_free(&doc2);
}

KLY_TEST(format_shortest_roundtrip) {
    char buf[64];
    kly_format_float(0.1f, buf, sizeof buf);
    KLY_EXPECT_STR(buf, "0.1");
    kly_format_double(1.0 / 3.0, buf, sizeof buf);
    KLY_EXPECT(strtod(buf, NULL) == 1.0 / 3.0);
    kly_format_double(5.0, buf, sizeof buf);
    KLY_EXPECT_STR(buf, "5.0");
    kly_format_double(100.0, buf, sizeof buf);
    KLY_EXPECT_STR(buf, "100.0");
    kly_format_float(1250.5f, buf, sizeof buf);
    KLY_EXPECT_STR(buf, "1250.5");
    kly_format_double(-0.0025, buf, sizeof buf);
    KLY_EXPECT_STR(buf, "-0.0025");
    kly_format_float(16777216.0f, buf, sizeof buf);
    KLY_EXPECT_STR(buf, "16777216.0");
    kly_format_double(1e-9, buf, sizeof buf);
    KLY_EXPECT_STR(buf, "1e-09");
    kly_format_double(1e300, buf, sizeof buf);
    KLY_EXPECT(strtod(buf, NULL) == 1e300);
}

/* ---- reflection serialization ---- */

typedef enum { MODE_IDLE, MODE_WALK, MODE_RUN } Mode;

typedef struct Inner { float a; int32_t b; } Inner;
typedef struct Thing {
    KlyVec3 pos;
    float speed;
    Mode mode;
    uint32_t flags;
    char *name;
    Inner inner;
    int32_t grid[3];
    KlyVec(Inner) list;
    KlyVec(uint32_t) ids;
    uint64_t target;
    int32_t scratch;
} Thing;

static KlyTypeRegistry *thing_types(KlyTypeId *out) {
    KlyTypeRegistry *reg = kly_types_create();
    static const KlyEnumConst modes[] = { { "Idle", MODE_IDLE }, { "Walk", MODE_WALK }, { "Run", MODE_RUN } };
    KlyTypeDesc md = { .name = "Mode", .kind = KLY_KIND_ENUM, .constants = modes, .constant_count = 3 };
    kly_types_register(reg, &md);
    static const KlyEnumConst bits[] = { { "Solid", 1 }, { "Lit", 2 }, { "Hidden", 4 } };
    KlyTypeDesc bd = { .name = "Flags", .kind = KLY_KIND_BITMASK, .underlying = KLY_TYPE_U32, .constants = bits, .constant_count = 3 };
    kly_types_register(reg, &bd);
    KlyFieldDesc inf[] = { { .name = "a", .type = KLY_TYPE_F32, .offset = offsetof(Inner, a) },
                           { .name = "b", .type = KLY_TYPE_I32, .offset = offsetof(Inner, b) } };
    KlyTypeDesc id = { .name = "Inner", .kind = KLY_KIND_STRUCT, .size = sizeof(Inner), .align = 4, .fields = inf, .field_count = 2 };
    kly_types_register(reg, &id);
    KlyFieldDesc tf[] = {
        { .name = "pos", .type = KLY_TYPE_VEC3, .offset = offsetof(Thing, pos) },
        { .name = "speed", .type = KLY_TYPE_F32, .offset = offsetof(Thing, speed) },
        { .name = "mode", .type_name = "Mode", .offset = offsetof(Thing, mode) },
        { .name = "flags", .type_name = "Flags", .offset = offsetof(Thing, flags) },
        { .name = "name", .type = KLY_TYPE_STRING, .offset = offsetof(Thing, name) },
        { .name = "inner", .type_name = "Inner", .offset = offsetof(Thing, inner) },
        { .name = "grid", .type = KLY_TYPE_I32, .offset = offsetof(Thing, grid), .count = 3 },
        { .name = "list", .type_name = "KlyVec(Inner)", .offset = offsetof(Thing, list) },
        { .name = "ids", .type_name = "KlyVec(uint32_t)", .offset = offsetof(Thing, ids) },
        { .name = "target", .type = KLY_TYPE_U64, .entity_ref = true, .offset = offsetof(Thing, target) },
        { .name = "scratch", .type = KLY_TYPE_I32, .transient = true, .offset = offsetof(Thing, scratch) },
    };
    KlyTypeDesc td = { .name = "Thing", .kind = KLY_KIND_STRUCT, .size = sizeof(Thing), .align = _Alignof(Thing),
                       .fields = tf, .field_count = KLY_ARRAY_COUNT(tf) };
    *out = kly_types_register(reg, &td);
    return reg;
}

static void fill_thing(Thing *t) {
    t->pos = kly_v3(1.5f, -2.0f, 0.1f);
    t->speed = 3.25f;
    t->mode = MODE_RUN;
    t->flags = 1 | 4;
    t->name = kly_strdup("Jac \"the\" builder");
    t->inner = (Inner){ 0.5f, -7 };
    t->grid[0] = 1; t->grid[1] = 2; t->grid[2] = 3;
    kly_vec_push(&t->list, ((Inner){ 1, 2 }));
    kly_vec_push(&t->list, ((Inner){ 3, 4 }));
    kly_vec_push(&t->ids, 10u);
    kly_vec_push(&t->ids, 20u);
    t->target = 0x500000007ull;
    t->scratch = 99;
}

static uint64_t remap_plus(void *user, uint64_t e) { return e + (uint64_t)(uintptr_t)user; }

KLY_TEST(serial_kdl_roundtrip_all_kinds) {
    KlyTypeId tid;
    KlyTypeRegistry *reg = thing_types(&tid);
    Thing a, b;
    kly_value_init(reg, tid, &a, 1);
    kly_value_init(reg, tid, &b, 1);
    fill_thing(&a);
    KlySerialCtx ctx = kly_serial_ctx(reg);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *n = kly_kdl_add(&doc, NULL, "Thing");
    kly_serial_write_kdl(&ctx, tid, &a, NULL, &doc, n);
    KlyStrBuf text = { 0 };
    kly_kdl_write(&doc.root, &text);
    KLY_EXPECT(strstr(text.data, "mode=\"Run\"") != NULL);
    KLY_EXPECT(strstr(text.data, "flags=\"Solid|Hidden\"") != NULL);
    KLY_EXPECT(strstr(text.data, "pos 1.5 -2.0 0.1") != NULL);
    KLY_EXPECT(strstr(text.data, "scratch") == NULL); /* transient */

    KlyKdlDoc doc2;
    kly_kdl_init(&doc2);
    KLY_REQUIRE(kly_kdl_parse(&doc2, kly_sb_str(&text)));
    KlyStrBuf warnings = { 0 };
    ctx.warnings = &warnings;
    KLY_EXPECT(kly_serial_read_kdl(&ctx, tid, &b, kly_kdl_child(&doc2.root, "Thing")));
    KLY_EXPECT_EQ_INT(warnings.len, 0);
    b.scratch = a.scratch;
    KLY_EXPECT(kly_value_equal(reg, tid, &a, &b));
    kly_sb_free(&warnings);
    kly_sb_free(&text);
    kly_kdl_free(&doc);
    kly_kdl_free(&doc2);
    kly_value_fini(reg, tid, &a, 1);
    kly_value_fini(reg, tid, &b, 1);
    kly_types_destroy(reg);
}

KLY_TEST(serial_kdl_delta_against_baseline) {
    KlyTypeId tid;
    KlyTypeRegistry *reg = thing_types(&tid);
    Thing base, cur, loaded;
    kly_value_init(reg, tid, &base, 1);
    kly_value_init(reg, tid, &cur, 1);
    kly_value_init(reg, tid, &loaded, 1);
    fill_thing(&base);
    kly_value_copy(reg, tid, &cur, &base, 1);
    cur.speed = 9.0f;
    cur.inner.b = 100;
    KlySerialCtx ctx = kly_serial_ctx(reg);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *n = kly_kdl_add(&doc, NULL, "delta");
    KLY_EXPECT_EQ_INT(kly_serial_write_kdl(&ctx, tid, &cur, &base, &doc, n), 2);
    KLY_EXPECT_EQ_INT(n->prop_count, 1);         /* speed */
    KLY_EXPECT_EQ_INT(n->child_count, 1);        /* inner */
    KLY_EXPECT_EQ_INT(n->first_child->prop_count, 1); /* only inner.b */
    kly_value_copy(reg, tid, &loaded, &base, 1);
    KLY_EXPECT(kly_serial_read_kdl(&ctx, tid, &loaded, n));
    KLY_EXPECT(kly_value_equal(reg, tid, &loaded, &cur));
    kly_kdl_free(&doc);
    kly_value_fini(reg, tid, &base, 1);
    kly_value_fini(reg, tid, &cur, 1);
    kly_value_fini(reg, tid, &loaded, 1);
    kly_types_destroy(reg);
}

KLY_TEST(serial_kdl_tolerates_unknown_and_wrong_fields) {
    KlyTypeId tid;
    KlyTypeRegistry *reg = thing_types(&tid);
    Thing t;
    kly_value_init(reg, tid, &t, 1);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KLY_REQUIRE(kly_kdl_parse(&doc, kly_str("Thing speed=2 bogus=1 mode=\"Sprint\" { extra 1 }\n")));
    KlyStrBuf w = { 0 };
    KlySerialCtx ctx = kly_serial_ctx(reg);
    ctx.warnings = &w;
    KLY_EXPECT(kly_serial_read_kdl(&ctx, tid, &t, kly_kdl_child(&doc.root, "Thing")));
    KLY_EXPECT_NEAR(t.speed, 2, 0); /* int converts to float */
    KLY_EXPECT(strstr(w.data, "bogus") && strstr(w.data, "extra") && strstr(w.data, "Sprint"));
    KlyKdlDoc bad;
    kly_kdl_init(&bad);
    KLY_REQUIRE(kly_kdl_parse(&bad, kly_str("Thing speed=\"fast\"\n")));
    KLY_EXPECT(!kly_serial_read_kdl(&ctx, tid, &t, kly_kdl_child(&bad.root, "Thing")));
    kly_sb_free(&w);
    kly_kdl_free(&doc);
    kly_kdl_free(&bad);
    kly_value_fini(reg, tid, &t, 1);
    kly_types_destroy(reg);
}

KLY_TEST(serial_binary_roundtrip_delta_and_remap) {
    KlyTypeId tid;
    KlyTypeRegistry *reg = thing_types(&tid);
    Thing a, b, base;
    kly_value_init(reg, tid, &a, 1);
    kly_value_init(reg, tid, &b, 1);
    kly_value_init(reg, tid, &base, 1);
    fill_thing(&a);
    KlySerialCtx wctx = kly_serial_ctx(reg);
    wctx.remap_entity = remap_plus;
    wctx.remap_user = (void *)(uintptr_t)1;
    KlyBinWriter w = { 0 };
    kly_serial_write_bin(&wctx, tid, &a, NULL, &w);
    KlySerialCtx rctx = wctx;
    rctx.remap_user = (void *)(uintptr_t)-1; /* undo the remap */
    KlyBinReader r = kly_bin_reader(w.bytes.data, w.bytes.len);
    KLY_EXPECT(kly_serial_read_bin(&rctx, tid, &b, &r));
    KLY_EXPECT_EQ_INT(kly_bin_remaining(&r), 0);
    b.scratch = a.scratch;
    KLY_EXPECT(kly_value_equal(reg, tid, &a, &b));
    /* Delta: only changed fields are stored. */
    kly_value_copy(reg, tid, &base, &a, 1);
    a.mode = MODE_WALK;
    KlyBinWriter dw = { 0 };
    KLY_EXPECT_EQ_INT(kly_serial_write_bin(&wctx, tid, &a, &base, &dw), 1);
    KLY_EXPECT(dw.bytes.len < w.bytes.len / 4);
    r = kly_bin_reader(dw.bytes.data, dw.bytes.len);
    KLY_EXPECT(kly_serial_read_bin(&rctx, tid, &base, &r));
    KLY_EXPECT_EQ_INT(base.mode, MODE_WALK);
    /* Truncated data fails cleanly. */
    r = kly_bin_reader(w.bytes.data, w.bytes.len / 2);
    Thing c;
    kly_value_init(reg, tid, &c, 1);
    KLY_EXPECT(!kly_serial_read_bin(&rctx, tid, &c, &r));
    kly_value_fini(reg, tid, &c, 1);
    kly_bin_free(&w);
    kly_bin_free(&dw);
    kly_value_fini(reg, tid, &a, 1);
    kly_value_fini(reg, tid, &b, 1);
    kly_value_fini(reg, tid, &base, 1);
    kly_types_destroy(reg);
}

KLY_TEST(serial_binary_reads_old_layout_by_name) {
    /* Write with a v1 layout, read into a v2 layout with reordered, retyped
     * and missing fields. */
    KlyTypeRegistry *reg = kly_types_create();
    typedef struct V1 { int32_t hp; float speed; char *tag; } V1;
    KlyFieldDesc f1[] = { { .name = "hp", .type = KLY_TYPE_I32, .offset = offsetof(V1, hp) },
                          { .name = "speed", .type = KLY_TYPE_F32, .offset = offsetof(V1, speed) },
                          { .name = "tag", .type = KLY_TYPE_STRING, .offset = offsetof(V1, tag) } };
    KlyTypeDesc d1 = { .name = "Unit", .kind = KLY_KIND_STRUCT, .size = sizeof(V1), .align = 8, .fields = f1, .field_count = 3 };
    KlyTypeId id = kly_types_register(reg, &d1);
    V1 v1 = { 42, 1.5f, kly_strdup("orc") };
    KlySerialCtx ctx = kly_serial_ctx(reg);
    KlyBinWriter w = { 0 };
    kly_serial_write_bin(&ctx, id, &v1, NULL, &w);
    kly_free(v1.tag);
    typedef struct V2 { double speed; float hp; int32_t armor; } V2;
    KlyFieldDesc f2[] = { { .name = "speed", .type = KLY_TYPE_F64, .offset = offsetof(V2, speed) },
                          { .name = "hp", .type = KLY_TYPE_F32, .offset = offsetof(V2, hp) },
                          { .name = "armor", .type = KLY_TYPE_I32, .offset = offsetof(V2, armor) } };
    KlyTypeDesc d2 = { .name = "Unit", .kind = KLY_KIND_STRUCT, .size = sizeof(V2), .align = 8, .fields = f2, .field_count = 3 };
    kly_types_register(reg, &d2);
    V2 v2 = { 0, 0, 5 };
    KlyStrBuf warn = { 0 };
    ctx.warnings = &warn;
    KlyBinReader r = kly_bin_reader(w.bytes.data, w.bytes.len);
    KLY_EXPECT(kly_serial_read_bin(&ctx, id, &v2, &r));
    KLY_EXPECT_NEAR(v2.speed, 1.5, 0);
    KLY_EXPECT_NEAR(v2.hp, 42, 0);
    KLY_EXPECT_EQ_INT(v2.armor, 5);
    KLY_EXPECT(strstr(kly_sb_cstr(&warn), "tag") != NULL);
    kly_sb_free(&warn);
    kly_bin_free(&w);
    kly_types_destroy(reg);
}

KLY_TEST(bin_varints) {
    KlyBinWriter w = { 0 };
    int64_t vals[] = { 0, 1, -1, 63, -64, 64, INT64_MAX, INT64_MIN, 300 };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(vals); ++i) kly_bin_vari(&w, vals[i]);
    kly_bin_varu(&w, UINT64_MAX);
    KlyBinReader r = kly_bin_reader(w.bytes.data, w.bytes.len);
    for (size_t i = 0; i < KLY_ARRAY_COUNT(vals); ++i) KLY_EXPECT_EQ_INT(kly_bin_read_vari(&r), vals[i]);
    KLY_EXPECT_EQ_U64(kly_bin_read_varu(&r), UINT64_MAX);
    KLY_EXPECT(!r.failed);
    kly_bin_read_u8(&r);
    KLY_EXPECT(r.failed);
    kly_bin_free(&w);
}

/* A math value stored with a different math type (vec2 saved, vec3 now)
 * keeps the default and says so. */
KLY_TEST(serial_binary_math_type_mismatch_warns) {
    KlyTypeId tid;
    KlyTypeRegistry *reg = thing_types(&tid);
    KlySerialCtx ctx = kly_serial_ctx(reg);
    KlyStrBuf warn = { 0 };
    ctx.warnings = &warn;
    KlyBinWriter w = { 0 };
    kly_bin_u8(&w, 9); /* struct */
    kly_bin_u32(&w, 1);
    kly_bin_str(&w, "pos");
    kly_bin_u8(&w, 8); /* math */
    kly_bin_u8(&w, KLY_TYPE_VEC2);
    KlyVec2 v2 = { 1, 2 };
    kly_bin_bytes(&w, &v2, sizeof v2);
    Thing t;
    kly_value_init(reg, tid, &t, 1);
    t.pos = kly_v3(7, 8, 9);
    KlyBinReader r = kly_bin_reader(w.bytes.data, w.bytes.len);
    KLY_EXPECT(kly_serial_read_bin(&ctx, tid, &t, &r));
    KLY_EXPECT_NEAR(t.pos.x, 7, 0);
    KLY_EXPECT(strstr(kly_sb_cstr(&warn), "Thing.pos: stored vec2, expected vec3") != NULL);
    kly_value_fini(reg, tid, &t, 1);
    kly_bin_free(&w);
    kly_sb_free(&warn);
    kly_types_destroy(reg);
}

/* Reading an empty list into a vector that never held anything: its data
 * pointer is NULL and must not reach memset/memcpy. */
KLY_TEST(serial_reads_empty_vectors_into_fresh_values) {
    KlyTypeId tid;
    KlyTypeRegistry *reg = thing_types(&tid);
    KlySerialCtx ctx = kly_serial_ctx(reg);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KLY_REQUIRE(kly_kdl_parse(&doc, kly_str("Thing speed=2.0 { list; ids }")));
    Thing t;
    kly_value_init(reg, tid, &t, 1);
    KLY_EXPECT(kly_serial_read_kdl(&ctx, tid, &t, kly_kdl_child(&doc.root, "Thing")));
    KLY_EXPECT_EQ_INT(t.list.len, 0);
    KLY_EXPECT_EQ_INT(t.ids.len, 0);
    Thing c;
    kly_value_init(reg, tid, &c, 1);
    kly_value_copy(reg, tid, &c, &t, 1);
    KlyBinWriter w = { 0 };
    kly_serial_write_bin(&ctx, tid, &t, NULL, &w);
    KlyBinReader r = kly_bin_reader(w.bytes.data, w.bytes.len);
    KLY_EXPECT(kly_serial_read_bin(&ctx, tid, &c, &r));
    KLY_EXPECT_EQ_INT(c.ids.len, 0);
    kly_bin_free(&w);
    kly_value_fini(reg, tid, &c, 1);
    kly_value_fini(reg, tid, &t, 1);
    kly_kdl_free(&doc);
    kly_types_destroy(reg);
}

/* Floating-point data stored into integer fields (hand-edited KDL, a field
 * retyped since a save) saturates instead of overflowing the conversion,
 * which is undefined in C and differs between CPUs. */
KLY_TEST(serial_float_into_integer_saturates) {
    int32_t i32 = 7;
    kly_prim_set_f64(KLY_TYPE_I32, &i32, 1e30);
    KLY_EXPECT_EQ_INT(i32, INT32_MAX);
    kly_prim_set_f64(KLY_TYPE_I32, &i32, -1e30);
    KLY_EXPECT_EQ_INT(i32, INT32_MIN);
    kly_prim_set_f64(KLY_TYPE_I32, &i32, NAN);
    KLY_EXPECT_EQ_INT(i32, 0);
    kly_prim_set_f64(KLY_TYPE_I32, &i32, -2.75);
    KLY_EXPECT_EQ_INT(i32, -2);
    uint8_t u8 = 0;
    kly_prim_set_f64(KLY_TYPE_U8, &u8, 300.5);
    KLY_EXPECT_EQ_INT(u8, 255);
    kly_prim_set_f64(KLY_TYPE_U8, &u8, -4);
    KLY_EXPECT_EQ_INT(u8, 0);
    uint64_t u64 = 0;
    kly_prim_set_f64(KLY_TYPE_U64, &u64, 1e30);
    KLY_EXPECT_EQ_U64(u64, UINT64_MAX);
    kly_prim_set_f64(KLY_TYPE_U64, &u64, 1e19);
    KLY_EXPECT_EQ_U64(u64, 10000000000000000000ull);
    int64_t i64 = 0;
    kly_prim_set_f64(KLY_TYPE_I64, &i64, -INFINITY);
    KLY_EXPECT_EQ_INT(i64, INT64_MIN);
    float f = 1e30f;
    KLY_EXPECT_EQ_INT(kly_prim_get_i64(KLY_TYPE_F32, &f), INT64_MAX);

    KlyKdlValue big = kly_kdl_float(1e30);
    KLY_EXPECT_EQ_INT(kly_kdl_as_int(&big, 0), INT64_MAX);
    KLY_EXPECT_EQ_U64(kly_kdl_as_uint(&big, 0), UINT64_MAX);

    KlyTypeId tid;
    KlyTypeRegistry *reg = thing_types(&tid);
    KlyTypeId inner = kly_types_find(reg, "Inner");
    KlySerialCtx ctx = kly_serial_ctx(reg);
    const char *texts[] = { "Inner b=1e30", "Inner b=-1e300", "Inner b=#nan", "Inner b=#inf" };
    const int32_t want[] = { INT32_MAX, INT32_MIN, 0, INT32_MAX };
    for (int i = 0; i < 4; ++i) {
        KlyKdlDoc doc;
        kly_kdl_init(&doc);
        KLY_REQUIRE(kly_kdl_parse(&doc, kly_str(texts[i])));
        Inner v = { 0, 5 };
        KLY_EXPECT(kly_serial_read_kdl(&ctx, inner, &v, kly_kdl_child(&doc.root, "Inner")));
        KLY_EXPECT_EQ_INT(v.b, want[i]);
        kly_kdl_free(&doc);
    }
    /* Binary: an f64 written where the reader now has an i32. */
    KlyBinWriter w = { 0 };
    kly_bin_u8(&w, 9); /* struct */
    kly_bin_u32(&w, 1);
    kly_bin_str(&w, "b");
    kly_bin_u8(&w, 5); /* f64 */
    kly_bin_f64(&w, -1e200);
    Inner v = { 0, 5 };
    KlyBinReader r = kly_bin_reader(w.bytes.data, w.bytes.len);
    KLY_EXPECT(kly_serial_read_bin(&ctx, inner, &v, &r));
    KLY_EXPECT_EQ_INT(v.b, INT32_MIN);
    kly_bin_free(&w);
    kly_types_destroy(reg);
}

/* Unknown fields are skipped without their type, so their nesting comes from
 * the data: a hostile stream must not be able to recurse without bound. */
KLY_TEST(serial_binary_skip_rejects_hostile_nesting) {
    KlyTypeId tid;
    KlyTypeRegistry *reg = thing_types(&tid);
    KlyTypeId inner = kly_types_find(reg, "Inner");
    KlySerialCtx ctx = kly_serial_ctx(reg);
    KlyBinWriter w = { 0 };
    kly_bin_u8(&w, 9); /* struct */
    kly_bin_u32(&w, 1);
    kly_bin_str(&w, "unknown");
    for (int i = 0; i < 2000000; ++i) {
        kly_bin_u8(&w, 10); /* array of one element... */
        kly_bin_varu(&w, 1);
    }
    kly_bin_u8(&w, 1); /* ...finally a bool */
    kly_bin_u8(&w, 1);
    Inner v = { 0, 5 };
    KlyBinReader r = kly_bin_reader(w.bytes.data, w.bytes.len);
    KLY_EXPECT(!kly_serial_read_bin(&ctx, inner, &v, &r));
    KLY_EXPECT_EQ_INT(v.b, 5);
    /* Reasonable nesting of unknown data still skips. */
    w.bytes.len = 0;
    kly_bin_u8(&w, 9);
    kly_bin_u32(&w, 2);
    kly_bin_str(&w, "unknown");
    for (int i = 0; i < 20; ++i) {
        kly_bin_u8(&w, 10);
        kly_bin_varu(&w, 1);
    }
    kly_bin_u8(&w, 1);
    kly_bin_u8(&w, 1);
    kly_bin_str(&w, "b");
    kly_bin_u8(&w, 2);
    kly_bin_vari(&w, 9);
    r = kly_bin_reader(w.bytes.data, w.bytes.len);
    KLY_EXPECT(kly_serial_read_bin(&ctx, inner, &v, &r));
    KLY_EXPECT_EQ_INT(v.b, 9);
    kly_bin_free(&w);
    kly_types_destroy(reg);
}

/* ---- fuzzing (deterministic seeds, bounded) ---- */

static void mutate(KlyRng *rng, uint8_t *p, uint32_t *len, uint32_t cap) {
    uint32_t edits = 1 + kly_rng_below(rng, 4);
    for (uint32_t e = 0; e < edits && *len; ++e) {
        uint32_t at = kly_rng_below(rng, *len);
        switch (kly_rng_below(rng, 6)) {
        case 0: p[at] ^= (uint8_t)(1u << kly_rng_below(rng, 8)); break;
        case 1: p[at] = (uint8_t)kly_rng_u32(rng); break;
        case 2: *len = at; break; /* truncate */
        case 3: /* duplicate a span */
            if (*len < cap) {
                uint32_t r = 1 + kly_rng_below(rng, 16); /* KLY_MIN evaluates twice */
                uint32_t n = KLY_MIN(cap - *len, r);
                n = KLY_MIN(n, *len - at);
                memmove(p + at + n, p + at, *len - at);
                *len += n;
            }
            break;
        case 4: { /* delete a span */
            uint32_t r = 1 + kly_rng_below(rng, 8);
            uint32_t n = KLY_MIN(*len - at, r);
            memmove(p + at, p + at + n, *len - at - n);
            *len -= n;
            break;
        }
        default: { /* interesting values */
            static const uint8_t vals[] = { 0, 0x7f, 0x80, 0xff, 9, 10, 6, 8 };
            p[at] = vals[kly_rng_below(rng, KLY_ARRAY_COUNT(vals))];
            break;
        }
        }
    }
}

KLY_TEST(fuzz_serial_binary_reader) {
    KlyTypeId tid;
    KlyTypeRegistry *reg = thing_types(&tid);
    Thing a;
    kly_value_init(reg, tid, &a, 1);
    fill_thing(&a);
    KlySerialCtx ctx = kly_serial_ctx(reg);
    KlyStrBuf warn = { 0 };
    ctx.warnings = &warn;
    KlyBinWriter w = { 0 };
    kly_serial_write_bin(&ctx, tid, &a, NULL, &w);
    uint32_t cap = w.bytes.len + 256;
    uint8_t *buf = kly_alloc(cap);
    KlyRng rng = kly_rng_seed(0xf022, 1);
    for (int iter = 0; iter < 20000; ++iter) {
        uint32_t len = w.bytes.len;
        memcpy(buf, w.bytes.data, len);
        mutate(&rng, buf, &len, cap);
        Thing b;
        kly_value_init(reg, tid, &b, 1);
        KlyBinReader r = kly_bin_reader(buf, len);
        kly_serial_read_bin(&ctx, tid, &b, &r);
        /* Whatever was read is a valid value: copy, hash and write it. */
        Thing c;
        kly_value_init(reg, tid, &c, 1);
        kly_value_copy(reg, tid, &c, &b, 1);
        KLY_EXPECT(kly_value_equal(reg, tid, &b, &c));
        kly_value_hash(reg, tid, &b, 0);
        KlyBinWriter w2 = { 0 };
        kly_serial_write_bin(&ctx, tid, &b, NULL, &w2);
        kly_bin_free(&w2);
        kly_value_fini(reg, tid, &c, 1);
        kly_value_fini(reg, tid, &b, 1);
        kly_sb_clear(&warn);
    }
    kly_free(buf);
    kly_sb_free(&warn);
    kly_bin_free(&w);
    kly_value_fini(reg, tid, &a, 1);
    kly_types_destroy(reg);
}

KLY_TEST(fuzz_kdl_parser_and_reader) {
    KlyTypeId tid;
    KlyTypeRegistry *reg = thing_types(&tid);
    Thing a;
    kly_value_init(reg, tid, &a, 1);
    fill_thing(&a);
    KlySerialCtx ctx = kly_serial_ctx(reg);
    KlyStrBuf warn = { 0 };
    ctx.warnings = &warn;
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *n = kly_kdl_add(&doc, NULL, "Thing");
    kly_serial_write_kdl(&ctx, tid, &a, NULL, &doc, n);
    KlyStrBuf text = { 0 };
    kly_kdl_write(&doc.root, &text);
    kly_sb_append_c(&text, "x (t)#\"raw\"# 0x1f -0b1 1_0.5e3 \"\\u{1F600}\\n\" /* c */ k=#null { y; }\n");
    kly_kdl_free(&doc);
    uint32_t cap = (uint32_t)text.len + 256;
    uint8_t *buf = kly_alloc(cap);
    KlyRng rng = kly_rng_seed(0xfd1, 2);
    for (int iter = 0; iter < 20000; ++iter) {
        uint32_t len = (uint32_t)text.len;
        memcpy(buf, text.data, len);
        mutate(&rng, buf, &len, cap);
        KlyKdlDoc d;
        kly_kdl_init(&d);
        if (kly_kdl_parse(&d, (KlyStr){ (const char *)buf, len })) {
            /* Round trip: what we write must parse to the same text again. */
            KlyStrBuf o1 = { 0 }, o2 = { 0 };
            kly_kdl_write(&d.root, &o1);
            KlyKdlDoc d2;
            kly_kdl_init(&d2);
            KLY_EXPECT(kly_kdl_parse(&d2, kly_sb_str(&o1)));
            kly_kdl_write(&d2.root, &o2);
            KLY_EXPECT(o1.len == o2.len && memcmp(kly_sb_cstr(&o1), kly_sb_cstr(&o2), o1.len) == 0);
            kly_kdl_free(&d2);
            kly_sb_free(&o1);
            kly_sb_free(&o2);
            const KlyKdlNode *t = kly_kdl_child(&d.root, "Thing");
            if (t) {
                Thing b;
                kly_value_init(reg, tid, &b, 1);
                kly_serial_read_kdl(&ctx, tid, &b, t);
                kly_value_fini(reg, tid, &b, 1);
            }
        } else {
            KLY_EXPECT(d.error[0] != 0);
        }
        kly_kdl_free(&d);
        kly_sb_clear(&warn);
    }
    kly_free(buf);
    kly_sb_free(&text);
    kly_sb_free(&warn);
    kly_value_fini(reg, tid, &a, 1);
    kly_types_destroy(reg);
}
