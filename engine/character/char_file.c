/* .kchar files: a KlyCharacter as KDL through reflection, so the file,
 * the inspector, save games and hot-reload migration all share one field
 * list (character.h). Writing is deterministic. Reading starts from the
 * defaults, applies what the file has (unknown entries are skipped with a
 * warning), migrates the retired ear point shape (ear_point -> the
 * pointed-ears part), then
 * sanitises: values clamped, choices validated, the age gated and anatomy
 * dropped from bodies below the adult age. */
#include "character_internal.h"
#include "kly/assets.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/serial.h"

#include <stdio.h>

void kly_char_write_kdl(const KlyCharacter *c, KlyStrBuf *out) {
    KlyTypeRegistry *types = kly_types_create();
    KlyTypeId t = kly_char_register_types(types);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *head = kly_kdl_add(&doc, &doc.root, "kchar");
    kly_kdl_prop(&doc, head, "version", kly_kdl_int(KLY_CHAR_FILE_VERSION));
    KlyKdlNode *node = kly_kdl_add(&doc, &doc.root, "character");
    KlySerialCtx ctx = kly_serial_ctx(types);
    kly_serial_write_kdl(&ctx, t, c, NULL, &doc, node);
    kly_kdl_write(&doc.root, out);
    kly_kdl_free(&doc);
    kly_types_destroy(types);
}

/* The retired ear point shape (version 1 files, and version 2 files of
 * earlier releases): a pointed ear becomes the pointed-ears part with the
 * value as its `point` (unless the file names the part already), and the
 * shape is cleared, so only the part points the ear. */
static void migrate_ear_point(KlyCharacter *c) {
    float pt = c->shape.ear_point;
    c->shape.ear_point = 0.0f;
    if (!(pt > 0) || kly_char_find_part(c, "ears_pointed") >= 0) return;
    KlyCharPart p = { .color = KLY_CHAR_PART_COLOR_DEFAULT };
    snprintf(p.id, sizeof p.id, "%s", "ears_pointed");
    p.params[0] = pt > 1.0f ? 1.0f : pt;
    kly_vec_push(&c->parts, p);
}

bool kly_char_read_kdl(KlyCharacter *c, KlyStr text, const KlyCharGates *g, KlyStrBuf *warnings) {
    kly_char_fini(c);
    kly_char_init(c);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (!kly_kdl_parse(&doc, text)) {
        if (warnings) kly_sb_appendf(warnings, "kchar: line %u: %s\n", doc.error_line, doc.error);
        kly_kdl_free(&doc);
        return false;
    }
    const KlyKdlNode *head = kly_kdl_child(&doc.root, "kchar");
    const KlyKdlNode *node = kly_kdl_child(&doc.root, "character");
    if (!head || !node) {
        if (warnings) kly_sb_append_c(warnings, "kchar: missing kchar or character node\n");
        kly_kdl_free(&doc);
        return false;
    }
    int64_t version = kly_kdl_as_int(kly_kdl_get_prop(head, "version"), 0);
    if (version < 1 || version > KLY_CHAR_FILE_VERSION) {
        if (warnings) kly_sb_appendf(warnings, "kchar: unsupported version %lld\n", (long long)version);
        kly_kdl_free(&doc);
        return false;
    }
    KlyTypeRegistry *types = kly_types_create();
    KlyTypeId t = kly_char_register_types(types);
    KlySerialCtx ctx = kly_serial_ctx(types);
    ctx.warnings = warnings;
    bool ok = kly_serial_read_kdl(&ctx, t, c, node);
    kly_types_destroy(types);
    kly_kdl_free(&doc);
    migrate_ear_point(c);
    /* the file's own gates never widen the caller's: only young_ages matters */
    KlyCharGates gates = kly_char_gates_default();
    if (g) gates.young_ages = g->young_ages;
    uint32_t fixes = kly_char_sanitize(c, &gates);
    if (fixes && warnings) kly_sb_appendf(warnings, "kchar: %u value(s) corrected\n", fixes);
    if (!ok) {
        kly_char_fini(c);
        kly_char_init(c);
    }
    return ok;
}

bool kly_char_save(const KlyCharacter *c, const char *path) {
    KlyStrBuf sb = { 0 };
    kly_char_write_kdl(c, &sb);
    bool ok = kly_fs_write(path, sb.data, sb.len);
    kly_sb_free(&sb);
    return ok;
}

bool kly_char_load(KlyCharacter *c, const char *path, const KlyCharGates *g, KlyStrBuf *warnings) {
    size_t size = 0;
    char *text = kly_fs_read(path, &size);
    if (!text) {
        if (warnings) kly_sb_appendf(warnings, "kchar: cannot read %s\n", path);
        return false;
    }
    bool ok = kly_char_read_kdl(c, (KlyStr){ text, size }, g, warnings);
    kly_free(text);
    return ok;
}

/* ---- the .kchar asset importer ---- */

/* Cooks a .kchar into its canonical text: parsed, sanitised (keeping every
 * age: the project's gates apply when a game loads it) and rewritten, so
 * a cooked character always reads back cleanly and byte-identical inputs
 * give byte-identical output. */
static bool cook_kchar(const void *src, size_t size, const KlyKdlNode *settings, KlyStrBuf *payload, char *err, size_t cap) {
    KLY_UNUSED(settings);
    KlyCharacter c;
    kly_char_init(&c);
    KlyStrBuf warn = { 0 };
    KlyCharGates g = kly_char_gates_default();
    g.young_ages = true;
    bool ok = kly_char_read_kdl(&c, (KlyStr){ (const char *)src, size }, &g, &warn);
    if (ok) kly_char_write_kdl(&c, payload);
    else snprintf(err, cap, "%s", warn.len ? kly_sb_cstr(&warn) : "not a .kchar file");
    kly_sb_free(&warn);
    kly_char_fini(&c);
    return ok;
}

int kly_char_register_importer(void) {
    return (int)kly_assets_register_importer(&(KlyAssetImporter){ .extension = "kchar", .type_name = "character", .version = 2,
                                                                  .kind = KLY_COOKED_CHARACTER, .cook = cook_kchar });
}

bool kly_char_read_cooked(KlyCharacter *c, const void *data, size_t size, const KlyCharGates *g, KlyStrBuf *warnings) {
    const void *payload;
    size_t n;
    if (!kly_cooked_data_view(data, size, KLY_COOKED_CHARACTER, &payload, &n)) {
        if (warnings) kly_sb_append_c(warnings, "kchar: not a cooked character\n");
        return false;
    }
    return kly_char_read_kdl(c, (KlyStr){ (const char *)payload, n }, g, warnings);
}
