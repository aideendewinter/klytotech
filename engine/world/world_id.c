/* Location IDs, fully-qualified IDs and zone keys. The text forms and the
 * key hash are persistent identifiers: they must never change. */
#include "world_internal.h"

#include <stdio.h>

void kly_zone_id_format(KlyIVec3 a, char *buf, size_t cap) {
    snprintf(buf, cap, "x%+05d.y%+05d.z%+05d", (int)a.x, (int)a.y, (int)a.z);
}

/* One "<axis><sign><digits>" component in canonical form. */
static bool parse_component(const char **pp, const char *end, char axis, int32_t *out) {
    const char *p = *pp;
    if (p >= end || *p++ != axis) return false;
    if (p >= end || (*p != '+' && *p != '-')) return false;
    bool neg = *p++ == '-';
    const char *digits = p;
    int64_t v = 0;
    while (p < end && *p >= '0' && *p <= '9') {
        v = v * 10 + (*p - '0');
        if (v > (int64_t)INT32_MAX + 1) return false;
        p++;
    }
    size_t n = (size_t)(p - digits);
    if (n < 4) return false;
    if (n > 4 && digits[0] == '0') return false;   /* wider only when needed */
    if (neg && v == 0) return false;               /* zero is always "+0000" */
    if (neg) v = -v;
    if (v > INT32_MAX || v < INT32_MIN) return false;
    *out = (int32_t)v;
    *pp = p;
    return true;
}

bool kly_zone_id_parse(KlyStr s, KlyIVec3 *out) {
    const char *p = s.ptr, *end = s.ptr + s.len;
    KlyIVec3 r;
    if (!s.ptr || !parse_component(&p, end, 'x', &r.x)) return false;
    if (p >= end || *p++ != '.') return false;
    if (!parse_component(&p, end, 'y', &r.y)) return false;
    if (p >= end || *p++ != '.') return false;
    if (!parse_component(&p, end, 'z', &r.z)) return false;
    if (p != end) return false;
    if (out) *out = r;
    return true;
}

bool kly_world_key_valid(KlyStr k) {
    if (!k.ptr || k.len == 0 || k.len > KLY_WORLD_KEY_MAX) return false;
    char c0 = k.ptr[0];
    if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z'))) return false;
    for (size_t i = 1; i < k.len; ++i) {
        char c = k.ptr[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                  c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

void kly_zone_fqid_format(const char *world_key, KlyIVec3 anchor, char *buf, size_t cap) {
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(anchor, id, sizeof id);
    snprintf(buf, cap, "w:%s/%s", world_key, id);
}

bool kly_zone_fqid_parse(KlyStr s, KlyStr *world_key, KlyIVec3 *anchor) {
    if (!s.ptr || s.len < 3 || s.ptr[0] != 'w' || s.ptr[1] != ':') return false;
    const char *slash = memchr(s.ptr + 2, '/', s.len - 2);
    if (!slash) return false;
    KlyStr key = { s.ptr + 2, (size_t)(slash - (s.ptr + 2)) };
    if (!kly_world_key_valid(key)) return false;
    KlyStr id = { slash + 1, s.len - (size_t)(slash + 1 - s.ptr) };
    if (!kly_zone_id_parse(id, anchor)) return false;
    if (world_key) *world_key = key;
    return true;
}

KlyZoneKey kly_zone_key(const char *world_key, KlyIVec3 anchor) {
    char buf[KLY_ZONE_FQID_MAX];
    kly_zone_fqid_format(world_key, anchor, buf, sizeof buf);
    return kly_hash_cstr(buf);
}

KlyZoneKey kly_zone_key_parse(KlyStr fqid) {
    if (!kly_zone_fqid_parse(fqid, NULL, NULL)) return 0;
    return kly_hash_str(fqid);
}

uint64_t kly_world_guid(const char *world_key) {
    char buf[KLY_WORLD_KEY_MAX + 8];
    snprintf(buf, sizeof buf, "w:%s", world_key);
    return kly_hash_cstr(buf);
}
