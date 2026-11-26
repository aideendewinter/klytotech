/* Shader-graph material data (see kly/material.h): the compiled-shader
 * payload, .kmat files and parameter blocks. Plain CPU data. */
#include "kly/material.h"

#include "kly/kdl.h"
#include "kly/log.h"
#include "kly/rhi.h"
#include "kly/serial.h"

#include <stdio.h>
#include <stdlib.h>

#define SHADER_PAYLOAD_VERSION 2u /* 2: the static offset program */

uint32_t kly_material_param_words(uint32_t type) {
    switch (type) {
    case KLY_MPARAM_VECTOR:
    case KLY_MPARAM_COLOR: return 4;
    default: return 1;
    }
}

/* ---- compiled shader payload ---- */

static void copy_name(char *dst, size_t cap, KlyStr s) {
    size_t n = s.len < cap - 1 ? s.len : cap - 1;
    memcpy(dst, s.ptr, n);
    dst[n] = 0;
}

void kly_material_shader_write(const KlyMaterialShaderData *d, KlyStrBuf *out) {
    KlyBinWriter w = { 0 };
    kly_bin_u32(&w, 0x4b534844u); /* "DHSK" */
    kly_bin_u32(&w, SHADER_PAYLOAD_VERSION);
    kly_bin_u32(&w, d->model);
    kly_bin_u32(&w, d->flags);
    kly_bin_f32(&w, d->alpha_cutoff);
    for (int i = 0; i < 4; i++) kly_bin_f32(&w, (&d->fallback_color.x)[i]);
    kly_bin_f32(&w, d->fallback_metallic);
    kly_bin_f32(&w, d->fallback_roughness);
    for (int i = 0; i < 3; i++) kly_bin_f32(&w, (&d->fallback_emissive.x)[i]);
    kly_bin_u32(&w, d->param_words);
    kly_bin_u32(&w, d->param_count);
    for (uint32_t i = 0; i < d->param_count; i++) {
        const KlyMaterialParam *p = &d->params[i];
        kly_bin_str(&w, p->name);
        kly_bin_str(&w, p->group);
        kly_bin_u32(&w, p->type);
        kly_bin_u32(&w, p->offset);
        for (int k = 0; k < 4; k++) kly_bin_f32(&w, p->value[k]);
        kly_bin_f32(&w, p->min);
        kly_bin_f32(&w, p->max);
        kly_bin_u64(&w, p->texture);
        kly_bin_u32(&w, p->tex_default);
        kly_bin_u32(&w, p->linear);
        kly_bin_u32(&w, p->order);
    }
    kly_bin_u64(&w, d->source_hash);
    kly_bin_u64(&w, d->spirv ? d->spirv_size : 0);
    if (d->spirv) kly_bin_bytes(&w, d->spirv, d->spirv_size);
    size_t src = d->source ? strlen(d->source) : 0;
    kly_bin_u64(&w, src);
    if (src) kly_bin_bytes(&w, d->source, src);
    kly_bin_u32(&w, d->offset_program ? d->offset_words : 0);
    for (uint32_t i = 0; d->offset_program && i < d->offset_words; i++) kly_bin_u32(&w, d->offset_program[i]);
    kly_sb_append(out, (KlyStr){ (const char *)w.bytes.data, w.bytes.len });
    kly_bin_free(&w);
}

bool kly_material_shader_read(const void *payload, size_t size, KlyMaterialShaderData *out) {
    memset(out, 0, sizeof *out);
    KlyBinReader r = kly_bin_reader(payload, size);
    if (kly_bin_read_u32(&r) != 0x4b534844u || kly_bin_read_u32(&r) != SHADER_PAYLOAD_VERSION) return false;
    out->model = kly_bin_read_u32(&r);
    out->flags = kly_bin_read_u32(&r);
    out->alpha_cutoff = kly_bin_read_f32(&r);
    for (int i = 0; i < 4; i++) (&out->fallback_color.x)[i] = kly_bin_read_f32(&r);
    out->fallback_metallic = kly_bin_read_f32(&r);
    out->fallback_roughness = kly_bin_read_f32(&r);
    for (int i = 0; i < 3; i++) (&out->fallback_emissive.x)[i] = kly_bin_read_f32(&r);
    out->param_words = kly_bin_read_u32(&r);
    uint32_t n = kly_bin_read_u32(&r);
    if (r.failed || n > 4096 || out->param_words > 65536) {
        memset(out, 0, sizeof *out);
        return false;
    }
    out->params = KLY_NEW_ARRAY(KlyMaterialParam, n ? n : 1);
    out->param_count = n;
    for (uint32_t i = 0; i < n && !r.failed; i++) {
        KlyMaterialParam *p = &out->params[i];
        copy_name(p->name, sizeof p->name, kly_bin_read_str(&r));
        copy_name(p->group, sizeof p->group, kly_bin_read_str(&r));
        p->type = kly_bin_read_u32(&r);
        p->offset = kly_bin_read_u32(&r);
        for (int k = 0; k < 4; k++) p->value[k] = kly_bin_read_f32(&r);
        p->min = kly_bin_read_f32(&r);
        p->max = kly_bin_read_f32(&r);
        p->texture = kly_bin_read_u64(&r);
        p->tex_default = kly_bin_read_u32(&r);
        p->linear = kly_bin_read_u32(&r);
        p->order = kly_bin_read_u32(&r);
        if (p->offset + kly_material_param_words(p->type) > out->param_words) r.failed = true;
    }
    out->source_hash = kly_bin_read_u64(&r);
    uint64_t spv = kly_bin_read_u64(&r);
    if (!r.failed && spv && spv % 4 == 0 && spv <= kly_bin_remaining(&r)) {
        out->spirv = kly_alloc((size_t)spv);
        memcpy(out->spirv, kly_bin_read_bytes(&r, (size_t)spv), (size_t)spv);
        out->spirv_size = (size_t)spv;
    } else if (spv) {
        r.failed = true;
    }
    uint64_t src = kly_bin_read_u64(&r);
    if (!r.failed && src && src <= kly_bin_remaining(&r)) {
        out->source = kly_alloc((size_t)src + 1);
        memcpy(out->source, kly_bin_read_bytes(&r, (size_t)src), (size_t)src);
        out->source[src] = 0;
    } else if (src) {
        r.failed = true;
    }
    uint32_t ow = kly_bin_read_u32(&r);
    if (!r.failed && ow && (uint64_t)ow * 4 <= kly_bin_remaining(&r)) {
        out->offset_program = KLY_NEW_ARRAY(uint32_t, ow);
        for (uint32_t i = 0; i < ow; i++) out->offset_program[i] = kly_bin_read_u32(&r);
        out->offset_words = ow;
    } else if (ow) {
        r.failed = true;
    }
    if (r.failed) {
        kly_material_shader_free(out);
        return false;
    }
    return true;
}

void kly_material_shader_copy(KlyMaterialShaderData *out, const KlyMaterialShaderData *src) {
    *out = *src;
    out->params = KLY_NEW_ARRAY(KlyMaterialParam, src->param_count ? src->param_count : 1);
    if (src->param_count) memcpy(out->params, src->params, sizeof(KlyMaterialParam) * src->param_count);
    if (src->spirv) {
        out->spirv = kly_alloc(src->spirv_size);
        memcpy(out->spirv, src->spirv, src->spirv_size);
    }
    out->source = src->source ? kly_strdup(src->source) : NULL;
    out->offset_program = NULL;
    out->offset_words = 0;
    if (src->offset_program && src->offset_words) {
        out->offset_program = KLY_NEW_ARRAY(uint32_t, src->offset_words);
        memcpy(out->offset_program, src->offset_program, sizeof(uint32_t) * src->offset_words);
        out->offset_words = src->offset_words;
    }
}

void kly_material_shader_free(KlyMaterialShaderData *d) {
    if (!d) return;
    kly_free(d->params);
    kly_free(d->spirv);
    kly_free(d->source);
    kly_free(d->offset_program);
    memset(d, 0, sizeof *d);
}

const KlyMaterialParam *kly_material_shader_param(const KlyMaterialShaderData *d, const char *name) {
    for (uint32_t i = 0; d && name && i < d->param_count; i++)
        if (strcmp(d->params[i].name, name) == 0) return &d->params[i];
    return NULL;
}

uint64_t kly_material_shader_tag(const KlyMaterialShaderData *d) {
    if (!d || !d->spirv) return 0;
    return kly_hash_combine(kly_hash_bytes(d->spirv, d->spirv_size, 0x6b6d6174ull), d->flags);
}

/* ---- .kmat ---- */

void kly_material_file_init(KlyMaterialFile *m) { memset(m, 0, sizeof *m); }
void kly_material_file_free(KlyMaterialFile *m) {
    kly_vec_free(&m->values);
    memset(m, 0, sizeof *m);
}

static KlyMaterialValue *find_value(KlyMaterialFile *m, const char *name) {
    kly_vec_foreach(KlyMaterialValue, v, &m->values) if (strcmp(v->name, name) == 0) return v;
    return NULL;
}

static KlyMaterialValue *value_slot(KlyMaterialFile *m, const char *name) {
    KlyMaterialValue *v = find_value(m, name);
    if (v) return v;
    /* sorted by name, so files diff cleanly */
    uint32_t at = 0;
    while (at < m->values.len && strcmp(m->values.data[at].name, name) < 0) at++;
    KlyMaterialValue nv = { 0 };
    snprintf(nv.name, sizeof nv.name, "%s", name);
    kly_vec_insert_at(&m->values, at, nv);
    return &m->values.data[at];
}

void kly_material_file_set(KlyMaterialFile *m, const char *name, const float *v, uint32_t count) {
    if (!name || !name[0]) return;
    KlyMaterialValue *s = value_slot(m, name);
    s->is_texture = false;
    s->texture = 0;
    s->count = KLY_CLAMP(count, 1u, 4u);
    for (uint32_t i = 0; i < 4; i++) s->value[i] = i < s->count ? v[i] : 0.0f;
}

void kly_material_file_set_texture(KlyMaterialFile *m, const char *name, uint64_t image) {
    if (!name || !name[0]) return;
    KlyMaterialValue *s = value_slot(m, name);
    memset(s->value, 0, sizeof s->value);
    s->count = 0;
    s->is_texture = true;
    s->texture = image;
}

bool kly_material_file_remove(KlyMaterialFile *m, const char *name) {
    for (uint32_t i = 0; i < m->values.len; i++)
        if (strcmp(m->values.data[i].name, name) == 0) {
            kly_vec_remove_at(&m->values, i);
            return true;
        }
    return false;
}

const KlyMaterialValue *kly_material_file_get(const KlyMaterialFile *m, const char *name) {
    return m && name ? find_value((KlyMaterialFile *)m, name) : NULL;
}

/* The shortest decimal that reads back as the same float, as a double, so
 * files say 0.025 rather than 0.02500000037252903. */
static double tidy(float f) {
    char buf[48];
    for (int prec = 1; prec <= 9; prec++) {
        snprintf(buf, sizeof buf, "%.*g", prec, (double)f);
        if (strtof(buf, NULL) == f) break;
    }
    return strtod(buf, NULL);
}

void kly_material_file_write(const KlyMaterialFile *m, KlyStrBuf *out) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *root = kly_kdl_add(&doc, NULL, "material");
    kly_kdl_prop(&doc, root, "version", kly_kdl_int(1));
    kly_kdl_prop(&doc, root, "shader", kly_kdl_uint(m->shader));
    kly_vec_foreach(const KlyMaterialValue, v, &m->values) {
        KlyKdlNode *n = kly_kdl_add(&doc, root, v->is_texture ? "texture" : "param");
        kly_kdl_arg(&doc, n, kly_kdl_str(&doc, v->name));
        if (v->is_texture) {
            kly_kdl_arg(&doc, n, kly_kdl_uint(v->texture));
        } else {
            for (uint32_t i = 0; i < v->count; i++) kly_kdl_arg(&doc, n, kly_kdl_float(tidy(v->value[i])));
        }
    }
    kly_kdl_write(&doc.root, out);
    kly_kdl_free(&doc);
}

bool kly_material_file_read(KlyMaterialFile *m, KlyStr text, KlyStrBuf *errors) {
    kly_material_file_init(m);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    bool ok = kly_kdl_parse(&doc, text);
    const KlyKdlNode *root = ok ? kly_kdl_child(&doc.root, "material") : NULL;
    if (!ok) {
        if (errors) kly_sb_appendf(errors, "kmat: line %u: %s\n", doc.error_line, doc.error);
    } else if (!root) {
        if (errors) kly_sb_append_c(errors, "kmat: no material node\n");
        ok = false;
    } else {
        m->shader = kly_kdl_as_uint(kly_kdl_get_prop(root, "shader"), 0);
        for (const KlyKdlNode *n = root->first_child; n; n = n->next) {
            bool tex = strcmp(n->name, "texture") == 0;
            if (!tex && strcmp(n->name, "param") != 0) continue;
            const char *name = kly_kdl_as_str(kly_kdl_get_arg(n, 0), NULL);
            if (!name || !name[0]) {
                if (errors) kly_sb_appendf(errors, "kmat: line %u: %s without a name\n", n->line, n->name);
                continue;
            }
            if (tex) {
                kly_material_file_set_texture(m, name, kly_kdl_as_uint(kly_kdl_get_arg(n, 1), 0));
                continue;
            }
            float v[4] = { 0 };
            uint32_t c = 0;
            for (uint32_t i = 1; i < n->arg_count && c < 4; i++) {
                const KlyKdlValue *a = kly_kdl_get_arg(n, i);
                if (a->type == KLY_KDL_BOOL) v[c++] = a->b ? 1.0f : 0.0f;
                else if (kly_kdl_is_number(a)) v[c++] = (float)kly_kdl_as_float(a, 0);
            }
            if (c) kly_material_file_set(m, name, v, c);
        }
    }
    kly_kdl_free(&doc);
    return ok;
}

/* ---- parameter blocks ---- */

static void param_effective(const KlyMaterialParam *p, const KlyMaterialFile *mat, float out[4], uint64_t *texture) {
    memcpy(out, p->value, sizeof p->value);
    *texture = p->texture;
    const KlyMaterialValue *v = mat ? kly_material_file_get(mat, p->name) : NULL;
    if (!v) return;
    if (p->type == KLY_MPARAM_TEXTURE) {
        if (v->is_texture && v->texture) *texture = v->texture;
        return;
    }
    if (v->is_texture) return;
    for (uint32_t i = 0; i < v->count && i < 4; i++) out[i] = v->value[i];
    if (v->count == 1 && (p->type == KLY_MPARAM_VECTOR || p->type == KLY_MPARAM_COLOR))
        out[1] = out[2] = out[0]; /* a single number for a colour sets its rgb */
}

bool kly_material_param_value(const KlyMaterialShaderData *sh, const KlyMaterialFile *mat, const char *name, float out[4],
                              uint64_t *texture) {
    const KlyMaterialParam *p = kly_material_shader_param(sh, name);
    uint64_t t = 0;
    if (!p) return false;
    param_effective(p, mat, out, &t);
    if (texture) *texture = t;
    return true;
}

void kly_material_params_pack(const KlyMaterialShaderData *sh, const KlyMaterialFile *mat, KlyMaterialTextureFn tex,
                              void *user, uint32_t *words) {
    memset(words, 0, sizeof(uint32_t) * sh->param_words);
    for (uint32_t i = 0; i < sh->param_count; i++) {
        const KlyMaterialParam *p = &sh->params[i];
        float v[4];
        uint64_t t;
        param_effective(p, mat, v, &t);
        uint32_t n = kly_material_param_words(p->type);
        if (p->offset + n > sh->param_words) continue;
        if (p->type == KLY_MPARAM_TEXTURE) {
            words[p->offset] = tex && t ? tex(user, t, p->linear != 0) : KLY_BINDLESS_NONE;
            continue;
        }
        if (p->type == KLY_MPARAM_BOOL) v[0] = v[0] != 0.0f ? 1.0f : 0.0f;
        memcpy(&words[p->offset], v, sizeof(float) * n);
    }
}
