/* Klytotech assets — glTF 2.0 importer (cgltf).
 *
 * Each glTF primitive becomes a submesh in one shared vertex/index buffer.
 * Missing normals are generated (area-weighted), missing tangents too when
 * the primitive has UVs (per-triangle accumulation, not MikkTSpace). With
 * `optimize` (default on) meshoptimizer reorders indices for the vertex
 * cache and vertices for fetch locality; both are deterministic.
 *
 * Portal faces: a primitive whose material is named KLY_PORTAL (Blender's
 * "KLY_PORTAL.001" duplicates count) or whose material, primitive or mesh
 * extras contain `"kly_portal": true`. The face must be planar within
 * `portal_tolerance` (metres, default 0.001); otherwise it is reported as
 * an importer warning and left out of PRTL.
 *
 * Nodes are written in depth-first order from the roots, so a node's parent
 * always precedes it. Extras are copied through as JSON text (see
 * kly_assets_json_to_kdl). Embedded images (GLB buffer views, data URIs)
 * are not extracted yet: their texture references stay 0 with a warning. */
#include "assets_internal.h"

#include "kly/fs.h"
#include "kly/log.h"

#include <cgltf.h>
#include <math.h>
#include <meshoptimizer.h>

typedef KlyVec(KlyCookedVertex) VertexVec;
typedef KlyVec(KlyCookedSkin) SkinVec;
typedef KlyVec(uint32_t) U32Vec;

typedef struct ModelBuild {
    const CookInput *in;
    cgltf_data *data;
    CookWriter w;
    VertexVec verts;
    SkinVec skin;
    U32Vec indices;
    KlyVec(KlyCookedSubmesh) submeshes;
    KlyVec(KlyCookedMesh) meshes;
    KlyVec(KlyCookedMaterial) materials;
    KlyVec(KlyCookedNode) nodes;
    KlyVec(KlyCookedPortal) portals;
    bool any_skin;
    bool optimize, gen_tangents;
    float portal_tolerance;
    uint32_t warnings;
} ModelBuild;

static void *gl_alloc(void *user, cgltf_size size) { return kly_alloc(size ? size : 1); }
static void gl_free(void *user, void *ptr) { kly_free(ptr); }

#define WARN(b, ...)                                                    \
    do {                                                                \
        (b)->warnings++;                                                \
        kly_log_warn(__VA_ARGS__);                                      \
    } while (0)

/* ---- extras ---- */

static char *extras_string(const cgltf_data *d, const cgltf_extras *e, const char *key);

/* World-shift geometry morphing (render.h): a mesh whose extras name its
 * pair (`"kly_morph_pair": "<mesh>"`, in either mesh or both) morphs into it
 * during a shift. A pair must match exactly after cooking: as many
 * submeshes, each with the same vertex count and the same index list (the
 * same order), or it is dropped with a warning (disable "optimize" if the
 * optimiser reordered one of them). Returns the MPAR section (pair per
 * mesh, UINT32_MAX = none), or NULL when no mesh is paired. */
static bool meshes_match(const ModelBuild *b, uint32_t m0, uint32_t m1) {
    const KlyCookedMesh *a = &b->meshes.data[m0], *c = &b->meshes.data[m1];
    if (a->submesh_count != c->submesh_count) return false;
    for (uint32_t s = 0; s < a->submesh_count; ++s) {
        const KlyCookedSubmesh *sa = &b->submeshes.data[a->first_submesh + s], *sc = &b->submeshes.data[c->first_submesh + s];
        if (sa->vertex_count != sc->vertex_count || sa->index_count != sc->index_count) return false;
        if (memcmp(&b->indices.data[sa->first_index], &b->indices.data[sc->first_index], sizeof(uint32_t) * sa->index_count) != 0)
            return false;
    }
    return true;
}

static uint32_t *morph_pairs(ModelBuild *b) {
    uint32_t n = (uint32_t)b->data->meshes_count, *pairs = NULL;
    for (uint32_t i = 0; i < n && i < b->meshes.len; ++i) {
        char *want = extras_string(b->data, &b->data->meshes[i].extras, "kly_morph_pair");
        if (!want) continue;
        uint32_t j = UINT32_MAX;
        for (uint32_t k = 0; k < n && j == UINT32_MAX; ++k)
            if (k != i && b->data->meshes[k].name && strcmp(b->data->meshes[k].name, want) == 0) j = k;
        const char *name = b->data->meshes[i].name ? b->data->meshes[i].name : "?";
        if (j == UINT32_MAX) {
            WARN(b, "%s: mesh \"%s\" names morph pair \"%s\", which is not in the file", b->in->source_path, name, want);
        } else if (!meshes_match(b, i, j)) {
            WARN(b, "%s: meshes \"%s\" and \"%s\" are not a morph pair (submeshes, vertex counts or vertex order differ)",
                 b->in->source_path, name, want);
        } else {
            if (!pairs) {
                pairs = kly_alloc(sizeof(uint32_t) * b->meshes.len);
                for (uint32_t k = 0; k < b->meshes.len; ++k) pairs[k] = UINT32_MAX;
            }
            if ((pairs[i] == UINT32_MAX || pairs[i] == j) && (pairs[j] == UINT32_MAX || pairs[j] == i)) {
                pairs[i] = j;
                pairs[j] = i;
            } else {
                WARN(b, "%s: mesh \"%s\" is already paired; \"%s\" ignored", b->in->source_path, name, want);
            }
        }
        kly_free(want);
    }
    return pairs;
}

/* Extras JSON text (kly_alloc'd) or NULL. cgltf fills `data` for most
 * objects but only the offsets for meshes, so fall back to copying. */
static char *extras_json(const cgltf_data *d, const cgltf_extras *e) {
    if (e->data) return kly_strdup(e->data);
    cgltf_size size = 0;
    if (e->end_offset <= e->start_offset || cgltf_copy_extras_json(d, e, NULL, &size) != cgltf_result_success)
        return NULL;
    char *s = (char *)kly_alloc(size + 1);
    if (cgltf_copy_extras_json(d, e, s, &size) != cgltf_result_success) {
        kly_free(s);
        return NULL;
    }
    s[size] = 0;
    return s;
}

static bool extras_flag(const cgltf_data *d, const cgltf_extras *e, const char *key) {
    char *json = extras_json(d, e);
    if (!json) return false;
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    doc.arena.block_size = 2048;
    bool on = false;
    if (kly_assets_json_to_kdl(json, &doc, &doc.root)) {
        const KlyKdlNode *n = kly_kdl_child(&doc.root, key);
        on = n && kly_kdl_as_bool(kly_kdl_get_arg(n, 0), false);
    }
    kly_kdl_free(&doc);
    kly_free(json);
    return on;
}

/* A string value of the extras (kly_alloc'd), or NULL. */
static char *extras_string(const cgltf_data *d, const cgltf_extras *e, const char *key) {
    char *json = extras_json(d, e);
    if (!json) return NULL;
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    doc.arena.block_size = 2048;
    char *out = NULL;
    if (kly_assets_json_to_kdl(json, &doc, &doc.root)) {
        const KlyKdlNode *n = kly_kdl_child(&doc.root, key);
        const char *s = n ? kly_kdl_as_str(kly_kdl_get_arg(n, 0), NULL) : NULL;
        if (s && s[0]) out = kly_strdup(s);
    }
    kly_kdl_free(&doc);
    kly_free(json);
    return out;
}

static uint32_t extras_str(ModelBuild *b, const cgltf_extras *e) {
    char *json = extras_json(b->data, e);
    uint32_t off = cw_str(&b->w, json);
    kly_free(json);
    return off;
}

static bool is_portal_material(const cgltf_data *d, const cgltf_material *m) {
    if (!m) return false;
    if (m->name && strncmp(m->name, "KLY_PORTAL", 10) == 0 && (m->name[10] == 0 || m->name[10] == '.'))
        return true;
    return extras_flag(d, &m->extras, "kly_portal");
}

/* ---- texture references ---- */

/* Resolves a texture's image to the GUID of the image asset it names. */
static KlyCookedTexRef tex_ref(ModelBuild *b, const cgltf_texture_view *tv, float scale) {
    KlyCookedTexRef r = { 0, (uint32_t)(tv->texcoord > 0 ? tv->texcoord : 0), scale };
    if (!tv->texture) return r;
    const cgltf_image *img = tv->texture->image;
    if (!img) return r;
    if (!img->uri || strncmp(img->uri, "data:", 5) == 0) {
        WARN(b, "model %s: embedded image \"%s\" is not extracted", b->in->source_path,
             img->name ? img->name : "");
        return r;
    }
    /* Path of the image relative to assets/: the glTF's directory plus the
     * URI, with "." and ".." segments resolved. */
    KlyStrBuf full = { 0 };
    char *uri = kly_strdup(img->uri);
    cgltf_decode_uri(uri);
    KlyStr dir = kly_path_dirname(kly_str(b->in->source_path));
    kly_sb_append(&full, dir);
    kly_sb_append_char(&full, '/');
    kly_sb_append_c(&full, uri);
    kly_free(uri);

    size_t root_len = strlen(b->in->assets_dir);
    const char *p = kly_sb_cstr(&full);
    KlyStrBuf rel = { 0 };
    bool inside = strncmp(p, b->in->assets_dir, root_len) == 0 && p[root_len] == '/';
    if (inside) {
        const char *s = p + root_len + 1;
        KlyVec(KlyStr) segs = { 0 };
        while (*s) {
            const char *e = strchr(s, '/');
            size_t n = e ? (size_t)(e - s) : strlen(s);
            if (n == 2 && s[0] == '.' && s[1] == '.') {
                if (segs.len) segs.len--;
                else inside = false;
            } else if (n && !(n == 1 && s[0] == '.')) {
                kly_vec_push(&segs, (KlyStr){ s, n });
            }
            s += n + (e ? 1 : 0);
        }
        for (uint32_t i = 0; i < segs.len; ++i) {
            if (i) kly_sb_append_char(&rel, '/');
            kly_sb_append(&rel, segs.data[i]);
        }
        kly_vec_free(&segs);
    }
    if (inside) r.image_guid = assets_sidecar_guid(b->in->assets_dir, kly_sb_cstr(&rel));
    if (!r.image_guid)
        WARN(b, "model %s: texture \"%s\" is not an asset under assets/", b->in->source_path, img->uri);
    kly_sb_free(&rel);
    kly_sb_free(&full);
    return r;
}

static void build_materials(ModelBuild *b) {
    for (cgltf_size i = 0; i < b->data->materials_count; ++i) {
        const cgltf_material *m = &b->data->materials[i];
        KlyCookedMaterial cm = { 0 };
        cm.name = cw_str(&b->w, m->name);
        cm.alpha_mode = m->alpha_mode == cgltf_alpha_mode_mask    ? KLY_ALPHA_MASK
                        : m->alpha_mode == cgltf_alpha_mode_blend ? KLY_ALPHA_BLEND
                                                                  : KLY_ALPHA_OPAQUE;
        cm.alpha_cutoff = m->alpha_cutoff;
        if (m->double_sided) cm.flags |= KLY_MATERIAL_DOUBLE_SIDED;
        if (m->unlit) cm.flags |= KLY_MATERIAL_UNLIT;
        if (is_portal_material(b->data, m)) cm.flags |= KLY_MATERIAL_PORTAL;
        const cgltf_pbr_metallic_roughness *pbr = &m->pbr_metallic_roughness;
        if (m->has_pbr_metallic_roughness) {
            memcpy(cm.base_color, pbr->base_color_factor, sizeof cm.base_color);
            cm.metallic = pbr->metallic_factor;
            cm.roughness = pbr->roughness_factor;
            cm.base_color_tex = tex_ref(b, &pbr->base_color_texture, 1.0f);
            cm.metallic_roughness_tex = tex_ref(b, &pbr->metallic_roughness_texture, 1.0f);
        } else {
            for (int c = 0; c < 4; ++c) cm.base_color[c] = 1.0f;
            cm.metallic = 1.0f;
            cm.roughness = 1.0f;
        }
        memcpy(cm.emissive, m->emissive_factor, sizeof cm.emissive);
        cm.normal_tex = tex_ref(b, &m->normal_texture, m->normal_texture.scale);
        cm.occlusion_tex = tex_ref(b, &m->occlusion_texture, m->occlusion_texture.scale);
        cm.emissive_tex = tex_ref(b, &m->emissive_texture, 1.0f);
        cm.extras = extras_str(b, &m->extras);
        kly_vec_push(&b->materials, cm);
    }
}

/* ---- geometry ---- */

static const cgltf_accessor *find_attr(const cgltf_primitive *p, cgltf_attribute_type type) {
    for (cgltf_size i = 0; i < p->attributes_count; ++i)
        if (p->attributes[i].type == type && p->attributes[i].index == 0) return p->attributes[i].data;
    return NULL;
}

static KlyVec3 v3p(const float *f) { return kly_v3(f[0], f[1], f[2]); }

static void generate_normals(KlyCookedVertex *v, uint32_t vc, const uint32_t *idx, uint32_t ic) {
    for (uint32_t i = 0; i < vc; ++i) memset(v[i].normal, 0, sizeof v[i].normal);
    for (uint32_t t = 0; t + 2 < ic; t += 3) {
        KlyVec3 a = v3p(v[idx[t]].position), b = v3p(v[idx[t + 1]].position), c = v3p(v[idx[t + 2]].position);
        KlyVec3 n = kly_v3_cross(kly_v3_sub(b, a), kly_v3_sub(c, a)); /* length = 2 * area */
        for (int k = 0; k < 3; ++k) {
            float *dst = v[idx[t + k]].normal;
            dst[0] += n.x, dst[1] += n.y, dst[2] += n.z;
        }
    }
    for (uint32_t i = 0; i < vc; ++i) {
        KlyVec3 n = v3p(v[i].normal);
        float l = kly_v3_len(n);
        n = l > 1e-20f ? kly_v3_scale(n, 1.0f / l) : kly_v3(0, 1, 0);
        v[i].normal[0] = n.x, v[i].normal[1] = n.y, v[i].normal[2] = n.z;
    }
}

static KlyVec3 any_perpendicular(KlyVec3 n) {
    KlyVec3 a = fabsf(n.x) < 0.9f ? kly_v3(1, 0, 0) : kly_v3(0, 1, 0);
    return kly_v3_norm(kly_v3_sub(a, kly_v3_scale(n, kly_v3_dot(a, n))));
}

static void generate_tangents(KlyCookedVertex *v, uint32_t vc, const uint32_t *idx, uint32_t ic) {
    KlyVec3 *acc = (KlyVec3 *)kly_calloc(vc * 2, sizeof(KlyVec3));
    KlyVec3 *sd = acc, *td = acc + vc;
    for (uint32_t t = 0; t + 2 < ic; t += 3) {
        const KlyCookedVertex *a = &v[idx[t]], *b = &v[idx[t + 1]], *c = &v[idx[t + 2]];
        KlyVec3 e1 = kly_v3_sub(v3p(b->position), v3p(a->position));
        KlyVec3 e2 = kly_v3_sub(v3p(c->position), v3p(a->position));
        float du1 = b->uv[0] - a->uv[0], dv1 = b->uv[1] - a->uv[1];
        float du2 = c->uv[0] - a->uv[0], dv2 = c->uv[1] - a->uv[1];
        float det = du1 * dv2 - du2 * dv1;
        if (fabsf(det) < 1e-20f) continue;
        float r = 1.0f / det;
        KlyVec3 s = kly_v3_scale(kly_v3_sub(kly_v3_scale(e1, dv2), kly_v3_scale(e2, dv1)), r);
        KlyVec3 tt = kly_v3_scale(kly_v3_sub(kly_v3_scale(e2, du1), kly_v3_scale(e1, du2)), r);
        for (int k = 0; k < 3; ++k) {
            sd[idx[t + k]] = kly_v3_add(sd[idx[t + k]], s);
            td[idx[t + k]] = kly_v3_add(td[idx[t + k]], tt);
        }
    }
    for (uint32_t i = 0; i < vc; ++i) {
        KlyVec3 n = v3p(v[i].normal);
        KlyVec3 t = kly_v3_sub(sd[i], kly_v3_scale(n, kly_v3_dot(n, sd[i])));
        float l = kly_v3_len(t);
        t = l > 1e-20f ? kly_v3_scale(t, 1.0f / l) : any_perpendicular(n);
        float w = kly_v3_dot(kly_v3_cross(n, t), td[i]) < 0.0f ? -1.0f : 1.0f;
        v[i].tangent[0] = t.x, v[i].tangent[1] = t.y, v[i].tangent[2] = t.z, v[i].tangent[3] = w;
    }
    kly_free(acc);
}

static void read_primitive(ModelBuild *b, uint32_t mesh_index, const cgltf_mesh *mesh, const cgltf_primitive *p) {
    if (p->type != cgltf_primitive_type_triangles) {
        WARN(b, "model %s: mesh %u has a non-triangle primitive (skipped)", b->in->source_path, mesh_index);
        return;
    }
    const cgltf_accessor *pos = find_attr(p, cgltf_attribute_type_position);
    if (!pos || pos->count == 0) {
        WARN(b, "model %s: primitive without positions (skipped)", b->in->source_path);
        return;
    }
    const cgltf_accessor *nrm = find_attr(p, cgltf_attribute_type_normal);
    const cgltf_accessor *tan = find_attr(p, cgltf_attribute_type_tangent);
    const cgltf_accessor *uv = find_attr(p, cgltf_attribute_type_texcoord);
    const cgltf_accessor *jnt = find_attr(p, cgltf_attribute_type_joints);
    const cgltf_accessor *wgt = find_attr(p, cgltf_attribute_type_weights);
    bool skinned = jnt && wgt && jnt->count == pos->count && wgt->count == pos->count;
    uint32_t vc = (uint32_t)pos->count;

    KlyCookedVertex *v = KLY_NEW_ARRAY(KlyCookedVertex, vc);
    KlyCookedSkin *sk = skinned ? KLY_NEW_ARRAY(KlyCookedSkin, vc) : NULL;
    for (uint32_t i = 0; i < vc; ++i) {
        cgltf_accessor_read_float(pos, i, v[i].position, 3);
        if (nrm && i < nrm->count) cgltf_accessor_read_float(nrm, i, v[i].normal, 3);
        if (tan && i < tan->count) cgltf_accessor_read_float(tan, i, v[i].tangent, 4);
        if (uv && i < uv->count) cgltf_accessor_read_float(uv, i, v[i].uv, 2);
        if (sk) {
            cgltf_uint j[4] = { 0 };
            cgltf_accessor_read_uint(jnt, i, j, 4);
            for (int k = 0; k < 4; ++k) sk[i].joints[k] = (uint16_t)(j[k] > 65535 ? 65535 : j[k]);
            cgltf_accessor_read_float(wgt, i, sk[i].weights, 4);
        }
    }

    uint32_t ic = p->indices ? (uint32_t)p->indices->count : vc;
    uint32_t *idx = (uint32_t *)kly_alloc(sizeof(uint32_t) * (ic ? ic : 1));
    bool bad = ic % 3 != 0;
    for (uint32_t i = 0; i < ic && !bad; ++i) {
        idx[i] = p->indices ? (uint32_t)cgltf_accessor_read_index(p->indices, i) : i;
        bad = idx[i] >= vc;
    }
    if (bad || ic == 0) {
        WARN(b, "model %s: mesh %u has invalid indices (skipped)", b->in->source_path, mesh_index);
        kly_free(v);
        kly_free(sk);
        kly_free(idx);
        return;
    }

    uint32_t flags = 0;
    if (!nrm) generate_normals(v, vc, idx, ic);
    if (uv) flags |= KLY_SUBMESH_HAS_UV;
    if (tan) flags |= KLY_SUBMESH_HAS_TANGENTS;
    else if (uv && b->gen_tangents) generate_tangents(v, vc, idx, ic);
    else
        for (uint32_t i = 0; i < vc; ++i) {
            KlyVec3 t = any_perpendicular(v3p(v[i].normal));
            v[i].tangent[0] = t.x, v[i].tangent[1] = t.y, v[i].tangent[2] = t.z, v[i].tangent[3] = 1.0f;
        }
    if (skinned) flags |= KLY_SUBMESH_SKINNED;

    if (b->optimize) {
        meshopt_optimizeVertexCache(idx, idx, ic, vc);
        uint32_t *remap = (uint32_t *)kly_alloc(sizeof(uint32_t) * vc);
        size_t unique = meshopt_optimizeVertexFetchRemap(remap, idx, ic, vc);
        meshopt_remapIndexBuffer(idx, idx, ic, remap);
        meshopt_remapVertexBuffer(v, v, vc, sizeof *v, remap);
        if (sk) meshopt_remapVertexBuffer(sk, sk, vc, sizeof *sk, remap);
        kly_free(remap);
        vc = (uint32_t)unique;
    }

    bool portal = is_portal_material(b->data, p->material) || extras_flag(b->data, &p->extras, "kly_portal") ||
                  extras_flag(b->data, &mesh->extras, "kly_portal");
    if (portal) flags |= KLY_SUBMESH_PORTAL;

    KlyCookedSubmesh sm = { b->indices.len, ic, b->verts.len, vc,
                            p->material ? (int32_t)cgltf_material_index(b->data, p->material) : -1,
                            flags, { INFINITY, INFINITY, INFINITY }, { -INFINITY, -INFINITY, -INFINITY } };
    for (uint32_t i = 0; i < vc; ++i)
        for (int k = 0; k < 3; ++k) {
            sm.aabb_min[k] = fminf(sm.aabb_min[k], v[i].position[k]);
            sm.aabb_max[k] = fmaxf(sm.aabb_max[k], v[i].position[k]);
        }

    if (portal) {
        KlyVec3 *pts = (KlyVec3 *)kly_alloc(sizeof(KlyVec3) * vc);
        for (uint32_t i = 0; i < vc; ++i) pts[i] = v3p(v[i].position);
        PortalFit fit;
        if (!portal_fit(pts, idx, ic, b->portal_tolerance, &fit)) {
            WARN(b, "model %s: portal face in mesh %u is degenerate", b->in->source_path, mesh_index);
        } else if (!fit.planar) {
            WARN(b, "model %s: portal face in mesh %u is not planar (deviation %g > %g)",
                 b->in->source_path, mesh_index, (double)fit.max_deviation, (double)b->portal_tolerance);
        } else {
            KlyCookedPortal cp = { mesh_index, b->submeshes.len, ic / 3, fit.max_deviation,
                                   { fit.normal.x, fit.normal.y, fit.normal.z, fit.d },
                                   { fit.center.x, fit.center.y, fit.center.z },
                                   { fit.right.x, fit.right.y, fit.right.z },
                                   { fit.up.x, fit.up.y, fit.up.z },
                                   { fit.half_extents[0], fit.half_extents[1] }, 0 };
            kly_vec_push(&b->portals, cp);
        }
        kly_free(pts);
    }

    kly_vec_push(&b->submeshes, sm);
    for (uint32_t i = 0; i < vc; ++i) kly_vec_push(&b->verts, v[i]);
    if (sk && !b->any_skin) {
        /* First skinned primitive: backfill zero weights for earlier ones. */
        kly_vec_resize(&b->skin, b->verts.len - vc);
        b->any_skin = true;
    }
    if (b->any_skin) {
        for (uint32_t i = 0; i < vc; ++i) {
            KlyCookedSkin z = { { 0 }, { 0 } };
            kly_vec_push(&b->skin, sk ? sk[i] : z);
        }
    }
    for (uint32_t i = 0; i < ic; ++i) kly_vec_push(&b->indices, idx[i]);
    kly_free(v);
    kly_free(sk);
    kly_free(idx);
}

/* ---- nodes ---- */

static void emit_node(ModelBuild *b, const cgltf_node *n, int32_t parent, int32_t *remap, uint32_t depth) {
    cgltf_size gi = cgltf_node_index(b->data, n);
    if (remap[gi] >= 0 || depth > 256) return; /* cycles are invalid glTF; be safe */
    KlyCookedNode cn = { 0 };
    cn.name = cw_str(&b->w, n->name);
    cn.parent = parent;
    cn.mesh = n->mesh ? (int32_t)cgltf_mesh_index(b->data, n->mesh) : -1;
    cn.extras = extras_str(b, &n->extras);
    cgltf_node_transform_local(n, cn.local);
    remap[gi] = (int32_t)b->nodes.len;
    kly_vec_push(&b->nodes, cn);
    int32_t self = remap[gi];
    for (cgltf_size c = 0; c < n->children_count; ++c) emit_node(b, n->children[c], self, remap, depth + 1);
}

static void build_nodes(ModelBuild *b) {
    cgltf_size n = b->data->nodes_count;
    int32_t *remap = (int32_t *)kly_alloc(sizeof(int32_t) * (n ? n : 1));
    for (cgltf_size i = 0; i < n; ++i) remap[i] = -1;
    for (cgltf_size i = 0; i < n; ++i)
        if (!b->data->nodes[i].parent) emit_node(b, &b->data->nodes[i], -1, remap, 0);
    kly_free(remap);
}

/* ---- dependencies ---- */

uint64_t model_dependency_hash(const char *path, const void *data, size_t size, uint64_t h) {
    cgltf_options opt = { 0 };
    opt.memory.alloc_func = gl_alloc;
    opt.memory.free_func = gl_free;
    cgltf_data *d = NULL;
    if (cgltf_parse(&opt, data, size, &d) != cgltf_result_success) return h;
    KlyStr dir = kly_path_dirname(kly_str(path));
    for (cgltf_size i = 0; i < d->buffers_count; ++i) {
        const char *uri = d->buffers[i].uri;
        if (!uri || strncmp(uri, "data:", 5) == 0) continue;
        KlyStrBuf p = { 0 };
        char *dec = kly_strdup(uri);
        cgltf_decode_uri(dec);
        kly_sb_append(&p, dir);
        kly_sb_append_char(&p, '/');
        kly_sb_append_c(&p, dec);
        kly_free(dec);
        size_t n;
        char *bytes = kly_fs_read(kly_sb_cstr(&p), &n);
        h = kly_hash_combine(h, bytes ? kly_hash_bytes(bytes, n, i) : 0);
        kly_free(bytes);
        kly_sb_free(&p);
    }
    cgltf_free(d);
    return h;
}

/* A URI that names a file next to the glTF (not data:, not a scheme or an
 * absolute path). */
static bool relative_uri(const char *uri) {
    if (!uri || !uri[0] || uri[0] == '/' || uri[0] == '\\') return false;
    for (const char *c = uri; *c && *c != '/'; ++c)
        if (*c == ':') return false; /* data:, http:, file:, C: */
    return true;
}

static void add_reference(KlyPathList *out, uint32_t first, const char *uri) {
    if (!relative_uri(uri)) return;
    char *dec = kly_strdup(uri);
    cgltf_decode_uri(dec);
    for (uint32_t i = first; i < out->len; ++i)
        if (strcmp(out->data[i], dec) == 0) {
            kly_free(dec);
            return;
        }
    kly_vec_push(out, dec);
}

uint32_t kly_assets_model_references(const char *path, KlyPathList *out) {
    KlyStr ext = kly_path_extension(kly_str(path));
    if (!kly_str_eq_c(ext, "gltf")) return 0; /* a .glb carries its buffers */
    size_t size;
    char *data = kly_fs_read(path, &size);
    if (!data) return 0;
    cgltf_options opt = { 0 };
    opt.memory.alloc_func = gl_alloc;
    opt.memory.free_func = gl_free;
    cgltf_data *d = NULL;
    uint32_t first = out->len;
    if (cgltf_parse(&opt, data, size, &d) == cgltf_result_success) {
        for (cgltf_size i = 0; i < d->buffers_count; ++i) add_reference(out, first, d->buffers[i].uri);
        for (cgltf_size i = 0; i < d->images_count; ++i) add_reference(out, first, d->images[i].uri);
        cgltf_free(d);
    }
    kly_free(data);
    return out->len - first;
}

/* ---- entry ---- */

bool cook_model(const CookInput *in, CookOutput *out) {
    ModelBuild b = { 0 };
    b.in = in;
    b.optimize = setting_bool(in->settings, "optimize", true);
    b.gen_tangents = setting_bool(in->settings, "generate_tangents", true);
    b.portal_tolerance = (float)setting_float(in->settings, "portal_tolerance", 0.001);

    cgltf_options opt = { 0 };
    opt.memory.alloc_func = gl_alloc;
    opt.memory.free_func = gl_free;
    cgltf_result r = cgltf_parse_file(&opt, in->source_path, &b.data);
    if (r == cgltf_result_success) r = cgltf_load_buffers(&opt, b.data, in->source_path);
    if (r == cgltf_result_success) r = cgltf_validate(b.data);
    if (r != cgltf_result_success) {
        static const char *const why[] = { "ok", "data too short", "unknown format", "invalid JSON", "invalid glTF",
                                           "invalid options", "file not found", "I/O error", "out of memory",
                                           "legacy glTF" };
        COOK_ERROR(out, "model %s: glTF load failed (%s)", in->source_path,
                   (unsigned)r < KLY_ARRAY_COUNT(why) ? why[r] : "cgltf error");
        if (b.data) cgltf_free(b.data);
        return false;
    }

    cw_init(&b.w, KLY_COOKED_MODEL, in->guid, in->key);
    build_materials(&b);
    for (cgltf_size mi = 0; mi < b.data->meshes_count; ++mi) {
        const cgltf_mesh *m = &b.data->meshes[mi];
        KlyCookedMesh cm = { cw_str(&b.w, m->name), b.submeshes.len, 0, extras_str(&b, &m->extras) };
        for (cgltf_size pi = 0; pi < m->primitives_count; ++pi)
            read_primitive(&b, (uint32_t)mi, m, &m->primitives[pi]);
        cm.submesh_count = b.submeshes.len - cm.first_submesh;
        kly_vec_push(&b.meshes, cm);
    }
    build_nodes(&b);
    uint32_t *pairs = morph_pairs(&b);
    cgltf_free(b.data);

    cw_section(&b.w, KLY_FOURCC('V', 'E', 'R', 'T'), b.verts.len, b.verts.data, sizeof(KlyCookedVertex) * b.verts.len);
    if (b.any_skin)
        cw_section(&b.w, KLY_FOURCC('S', 'K', 'I', 'N'), b.skin.len, b.skin.data, sizeof(KlyCookedSkin) * b.skin.len);
    cw_section(&b.w, KLY_FOURCC('I', 'N', 'D', 'X'), b.indices.len, b.indices.data, sizeof(uint32_t) * b.indices.len);
    cw_section(&b.w, KLY_FOURCC('S', 'U', 'B', 'M'), b.submeshes.len, b.submeshes.data,
               sizeof(KlyCookedSubmesh) * b.submeshes.len);
    cw_section(&b.w, KLY_FOURCC('M', 'E', 'S', 'H'), b.meshes.len, b.meshes.data, sizeof(KlyCookedMesh) * b.meshes.len);
    cw_section(&b.w, KLY_FOURCC('M', 'A', 'T', 'L'), b.materials.len, b.materials.data,
               sizeof(KlyCookedMaterial) * b.materials.len);
    cw_section(&b.w, KLY_FOURCC('N', 'O', 'D', 'E'), b.nodes.len, b.nodes.data, sizeof(KlyCookedNode) * b.nodes.len);
    cw_section(&b.w, KLY_FOURCC('P', 'R', 'T', 'L'), b.portals.len, b.portals.data,
               sizeof(KlyCookedPortal) * b.portals.len);
    if (pairs) cw_section(&b.w, KLY_FOURCC('M', 'P', 'A', 'R'), b.meshes.len, pairs, sizeof(uint32_t) * b.meshes.len);
    kly_free(pairs);
    cw_finish(&b.w, out);
    out->warnings = b.warnings;

    cw_free(&b.w);
    kly_vec_free(&b.verts);
    kly_vec_free(&b.skin);
    kly_vec_free(&b.indices);
    kly_vec_free(&b.submeshes);
    kly_vec_free(&b.meshes);
    kly_vec_free(&b.materials);
    kly_vec_free(&b.nodes);
    kly_vec_free(&b.portals);
    return true;
}
