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
 * Detail: a primitive whose material, primitive or mesh extras contain
 * `"kly_detail": true` (trims, mouldings, fixtures) is drawn but left out
 * of the collision triangles (KLY_SUBMESH_DETAIL), so dressing a kit piece
 * doesn't change how things collide with it. KHR_materials_emissive_strength
 * scales the emissive factor.
 *
 * Nodes are written in depth-first order from the roots, so a node's parent
 * always precedes it. Extras are copied through as JSON text (see
 * kly_assets_json_to_kdl). Embedded images (GLB buffer views, data URIs)
 * are not read here: their texture references stay 0 with a warning (the
 * editor's Import Assets unpacks such a model into a .gltf, a .bin and
 * image files first, and the .blend export writes them so).
 *
 * Second UV sets (TEXCOORD_1) and vertex colours (COLOR_0) are kept in
 * the UVS1 / COLR sections (format version 3), and a material whose extras
 * name a shader-graph material (`"kly_material": "water.kmat"`) records its
 * GUID in MKMT.
 *
 * Animation data (format version 2): skins (joint nodes in NODE order and
 * inverse bind matrices), per-node skin and default morph weights, morph
 * targets per mesh (sparse deltas of position / normal / tangent, remapped
 * with the vertices when optimising), and animations (channels on nodes,
 * key times and values copied as glTF stores them: rotations x y z w,
 * cubic-spline in-tangent / value / out-tangent triples). Consumers (the
 * animation library) turn them into skeletons, meshes and clips. */
#include "assets_internal.h"

#include "kly/fs.h"
#include "kly/log.h"

#include <cgltf.h>
#include <math.h>
#include <meshoptimizer.h>

typedef KlyVec(KlyCookedVertex) VertexVec;
typedef KlyVec(KlyCookedSkin) SkinVec;
typedef KlyVec(uint32_t) U32Vec;

typedef struct MorphD {
    float p[3], n[3], t[3];
} MorphD;

typedef KlyVec(KlyCookedMorphDelta) DeltaVec;

typedef struct UV1 {
    float uv[2];
} UV1;
typedef struct Color4 {
    float c[4];
} Color4;

typedef struct ModelBuild {
    const CookInput *in;
    cgltf_data *data;
    CookWriter w;
    VertexVec verts;
    KlyVec(UV1) uv1;       /* parallel to verts once any primitive has TEXCOORD_1 */
    KlyVec(Color4) colors; /* parallel to verts once any primitive has COLOR_0 */
    KlyVec(uint64_t) kmat; /* per material: .kmat GUID from extras */
    bool any_kmat;
    SkinVec skin;
    SkinVec skin2;           /* influences 5-8: parallel to skin once any primitive has them */
    U32Vec indices;
    KlyVec(KlyCookedSubmesh) submeshes;
    KlyVec(KlyCookedMesh) meshes;
    KlyVec(KlyCookedMaterial) materials;
    KlyVec(KlyCookedNode) nodes;
    KlyVec(KlyCookedPortal) portals;
    KlyVec(KlyCookedNodeAnim) node_anim;
    KlyVec(KlyCookedSkinInfo) skins;
    KlyVec(KlyCookedJoint) joints;
    KlyVec(KlyCookedMorph) morphs;
    DeltaVec deltas;
    KlyVec(float) mweights;
    KlyVec(KlyCookedAnim) anims;
    KlyVec(KlyCookedAnimChannel) chans;
    KlyVec(float) akeys;
    int32_t *node_remap;       /* glTF node -> NODE index */
    DeltaVec *mesh_targets;    /* while reading a mesh: deltas per target */
    uint32_t mesh_target_count;
    uint32_t morph_flags;      /* KLY_MORPH_* seen in the current mesh */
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

/* The GUID of the asset a path names: relative to the glTF's directory,
 * or (with a leading '/') to assets/; "." and ".." segments resolved. 0
 * when the file is outside assets/ or has no sidecar. */
static uint64_t asset_at(ModelBuild *b, const char *path) {
    KlyStrBuf full = { 0 };
    if (path[0] == '/') {
        kly_sb_append_c(&full, b->in->assets_dir);
    } else {
        kly_sb_append(&full, kly_path_dirname(kly_str(b->in->source_path)));
        kly_sb_append_char(&full, '/');
    }
    kly_sb_append_c(&full, path);
    uint64_t guid = assets_path_guid(b->in->assets_dir, kly_sb_cstr(&full));
    kly_sb_free(&full);
    return guid;
}

/* Resolves a texture's image to the GUID of the image asset it names. */
static KlyCookedTexRef tex_ref(ModelBuild *b, const cgltf_texture_view *tv, float scale) {
    KlyCookedTexRef r = { 0, (uint32_t)(tv->texcoord > 0 ? tv->texcoord : 0), scale };
    if (!tv->texture) return r;
    const cgltf_image *img = tv->texture->image;
    if (!img) return r;
    if (!img->uri || strncmp(img->uri, "data:", 5) == 0) {
        WARN(b, "model %s: embedded image \"%s\" is not read: import the file with File > Import Assets, which unpacks it", b->in->source_path,
             img->name ? img->name : "");
        return r;
    }
    char *uri = kly_strdup(img->uri);
    cgltf_decode_uri(uri);
    r.image_guid = asset_at(b, uri[0] == '/' ? uri + 1 : uri);
    if (!r.image_guid)
        WARN(b, "model %s: texture \"%s\" is not an asset under assets/", b->in->source_path, img->uri);
    kly_free(uri);
    return r;
}

uint64_t assets_path_guid(const char *assets_dir, const char *abs_path) {
    /* Path of the file relative to assets/, with "." and ".." resolved. */
    KlyStrBuf full = { 0 };
    kly_sb_append_c(&full, abs_path);

    size_t root_len = strlen(assets_dir);
    const char *p = kly_sb_cstr(&full);
    KlyStrBuf rel = { 0 };
    bool inside = strncmp(p, assets_dir, root_len) == 0 && p[root_len] == '/';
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
    uint64_t guid = inside ? assets_sidecar_guid(assets_dir, kly_sb_cstr(&rel)) : 0;
    kly_sb_free(&rel);
    kly_sb_free(&full);
    return guid;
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
        if (m->has_emissive_strength)
            for (int c = 0; c < 3; ++c) cm.emissive[c] *= m->emissive_strength.emissive_strength;
        cm.normal_tex = tex_ref(b, &m->normal_texture, m->normal_texture.scale);
        cm.occlusion_tex = tex_ref(b, &m->occlusion_texture, m->occlusion_texture.scale);
        cm.emissive_tex = tex_ref(b, &m->emissive_texture, 1.0f);
        cm.extras = extras_str(b, &m->extras);
        kly_vec_push(&b->materials, cm);
        /* a shader-graph material named in the extras */
        uint64_t kmat = 0;
        char *path = extras_string(b->data, &m->extras, "kly_material");
        if (path) {
            kmat = asset_at(b, path);
            if (!kmat)
                WARN(b, "model %s: material \"%s\" names \"%s\", which is not an asset under assets/", b->in->source_path,
                     m->name ? m->name : "", path);
            kly_free(path);
        }
        b->any_kmat |= kmat != 0;
        kly_vec_push(&b->kmat, kmat);
    }
}

/* ---- geometry ---- */

static const cgltf_accessor *find_attr_n(const cgltf_primitive *p, cgltf_attribute_type type, cgltf_int index) {
    for (cgltf_size i = 0; i < p->attributes_count; ++i)
        if (p->attributes[i].type == type && p->attributes[i].index == index) return p->attributes[i].data;
    return NULL;
}
static const cgltf_accessor *find_attr(const cgltf_primitive *p, cgltf_attribute_type type) { return find_attr_n(p, type, 0); }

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
    const cgltf_accessor *uv1 = find_attr_n(p, cgltf_attribute_type_texcoord, 1);
    const cgltf_accessor *col = find_attr(p, cgltf_attribute_type_color);
    if (uv1 && uv1->count != pos->count) uv1 = NULL;
    if (col && col->count != pos->count) col = NULL;
    const cgltf_accessor *jnt = find_attr(p, cgltf_attribute_type_joints);
    const cgltf_accessor *wgt = find_attr(p, cgltf_attribute_type_weights);
    bool skinned = jnt && wgt && jnt->count == pos->count && wgt->count == pos->count;
    const cgltf_accessor *jnt1 = find_attr_n(p, cgltf_attribute_type_joints, 1);
    const cgltf_accessor *wgt1 = find_attr_n(p, cgltf_attribute_type_weights, 1);
    bool skinned8 = skinned && jnt1 && wgt1 && jnt1->count == pos->count && wgt1->count == pos->count;
    uint32_t vc = (uint32_t)pos->count;

    KlyCookedVertex *v = KLY_NEW_ARRAY(KlyCookedVertex, vc);
    KlyCookedSkin *sk = skinned ? KLY_NEW_ARRAY(KlyCookedSkin, vc) : NULL;
    KlyCookedSkin *sk2 = skinned8 ? KLY_NEW_ARRAY(KlyCookedSkin, vc) : NULL;
    UV1 *u1 = uv1 ? KLY_NEW_ARRAY(UV1, vc) : NULL;
    Color4 *cl = col ? KLY_NEW_ARRAY(Color4, vc) : NULL;
    for (uint32_t i = 0; i < vc; ++i) {
        cgltf_accessor_read_float(pos, i, v[i].position, 3);
        if (nrm && i < nrm->count) cgltf_accessor_read_float(nrm, i, v[i].normal, 3);
        if (tan && i < tan->count) cgltf_accessor_read_float(tan, i, v[i].tangent, 4);
        if (uv && i < uv->count) cgltf_accessor_read_float(uv, i, v[i].uv, 2);
        if (u1) cgltf_accessor_read_float(uv1, i, u1[i].uv, 2);
        if (cl) {
            /* COLOR_0 is vec3 or vec4 (float or normalized integers); alpha defaults to 1 */
            float c[4] = { 1, 1, 1, 1 };
            cgltf_accessor_read_float(col, i, c, cgltf_num_components(col->type) >= 4 ? 4 : 3);
            for (int k = 0; k < 4; k++) cl[i].c[k] = isfinite(c[k]) ? c[k] : 1.0f;
        }
        if (sk) {
            cgltf_uint j[4] = { 0 };
            cgltf_accessor_read_uint(jnt, i, j, 4);
            for (int k = 0; k < 4; ++k) sk[i].joints[k] = (uint16_t)(j[k] > 65535 ? 65535 : j[k]);
            cgltf_accessor_read_float(wgt, i, sk[i].weights, 4);
        }
        if (sk2) {
            cgltf_uint j[4] = { 0 };
            cgltf_accessor_read_uint(jnt1, i, j, 4);
            for (int k = 0; k < 4; ++k) sk2[i].joints[k] = (uint16_t)(j[k] > 65535 ? 65535 : j[k]);
            cgltf_accessor_read_float(wgt1, i, sk2[i].weights, 4);
        }
    }

    /* morph targets: dense per primitive, remapped with the vertices below */
    uint32_t tc = (uint32_t)KLY_MIN(p->targets_count, (cgltf_size)b->mesh_target_count);
    MorphD *md = tc ? KLY_NEW_ARRAY(MorphD, (size_t)vc * tc) : NULL;
    for (uint32_t t = 0; t < tc; t++) {
        const cgltf_morph_target *mt = &p->targets[t];
        for (cgltf_size a = 0; a < mt->attributes_count; a++) {
            const cgltf_attribute *at = &mt->attributes[a];
            if (at->index != 0 || !at->data || at->data->count != vc) continue;
            int which = at->type == cgltf_attribute_type_position ? 0 : at->type == cgltf_attribute_type_normal ? 1
                        : at->type == cgltf_attribute_type_tangent ? 2 : -1;
            if (which < 0) continue;
            if (which == 1) b->morph_flags |= KLY_MORPH_HAS_NORMALS;
            if (which == 2) b->morph_flags |= KLY_MORPH_HAS_TANGENTS;
            for (uint32_t i = 0; i < vc; i++) {
                MorphD *d = &md[(size_t)t * vc + i];
                cgltf_accessor_read_float(at->data, i, which == 0 ? d->p : which == 1 ? d->n : d->t, 3);
            }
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
        kly_free(sk2);
        kly_free(u1);
        kly_free(cl);
        kly_free(idx);
        kly_free(md);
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
    if (u1) flags |= KLY_SUBMESH_HAS_UV1;
    if (cl) flags |= KLY_SUBMESH_HAS_COLOR;

    if (b->optimize) {
        meshopt_optimizeVertexCache(idx, idx, ic, vc);
        uint32_t *remap = (uint32_t *)kly_alloc(sizeof(uint32_t) * vc);
        size_t unique = meshopt_optimizeVertexFetchRemap(remap, idx, ic, vc);
        meshopt_remapIndexBuffer(idx, idx, ic, remap);
        meshopt_remapVertexBuffer(v, v, vc, sizeof *v, remap);
        if (sk) meshopt_remapVertexBuffer(sk, sk, vc, sizeof *sk, remap);
        if (sk2) meshopt_remapVertexBuffer(sk2, sk2, vc, sizeof *sk2, remap);
        if (u1) meshopt_remapVertexBuffer(u1, u1, vc, sizeof *u1, remap);
        if (cl) meshopt_remapVertexBuffer(cl, cl, vc, sizeof *cl, remap);
        for (uint32_t t = 0; t < tc; t++)
            meshopt_remapVertexBuffer(md + (size_t)t * vc, md + (size_t)t * vc, vc, sizeof *md, remap);
        kly_free(remap);
        vc = (uint32_t)unique;
    }

    bool portal = is_portal_material(b->data, p->material) || extras_flag(b->data, &p->extras, "kly_portal") ||
                  extras_flag(b->data, &mesh->extras, "kly_portal");
    if (portal) flags |= KLY_SUBMESH_PORTAL;
    if ((p->material && extras_flag(b->data, &p->material->extras, "kly_detail")) ||
        extras_flag(b->data, &p->extras, "kly_detail") || extras_flag(b->data, &mesh->extras, "kly_detail"))
        flags |= KLY_SUBMESH_DETAIL;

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
    /* second UV set and colours: parallel to the vertices from the first
     * primitive that has them (earlier ones backfilled with UV set 0 / white) */
    uint32_t before = b->verts.len;
    for (uint32_t i = 0; i < vc; ++i) kly_vec_push(&b->verts, v[i]);
    if (u1 && !b->uv1.len)
        for (uint32_t i = 0; i < before; ++i) kly_vec_push(&b->uv1, ((UV1){ { b->verts.data[i].uv[0], b->verts.data[i].uv[1] } }));
    if (cl && !b->colors.len)
        for (uint32_t i = 0; i < before; ++i) kly_vec_push(&b->colors, ((Color4){ { 1, 1, 1, 1 } }));
    if (b->uv1.len)
        for (uint32_t i = 0; i < vc; ++i) kly_vec_push(&b->uv1, u1 ? u1[i] : (UV1){ { v[i].uv[0], v[i].uv[1] } });
    if (b->colors.len)
        for (uint32_t i = 0; i < vc; ++i) kly_vec_push(&b->colors, cl ? cl[i] : (Color4){ { 1, 1, 1, 1 } });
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
    /* influences 5-8: from the first primitive that has them, earlier
     * vertices backfilled with zero weights */
    if (sk2 && !b->skin2.len) kly_vec_resize(&b->skin2, b->verts.len - vc);
    if (sk2 || b->skin2.len) {
        for (uint32_t i = 0; i < vc; ++i) {
            KlyCookedSkin z = { { 0 }, { 0 } };
            kly_vec_push(&b->skin2, sk2 ? sk2[i] : z);
        }
    }
    for (uint32_t i = 0; i < ic; ++i) kly_vec_push(&b->indices, idx[i]);
    /* sparse deltas, absolute vertex index (vc is the remapped count) */
    uint32_t vbase = b->verts.len - vc;
    for (uint32_t t = 0; t < tc; t++) {
        for (uint32_t i = 0; i < vc; i++) {
            const MorphD *d = &md[(size_t)t * vc + i];
            bool any = false;
            for (int k = 0; k < 3; k++) any |= d->p[k] != 0.0f || d->n[k] != 0.0f || d->t[k] != 0.0f;
            if (!any) continue;
            KlyCookedMorphDelta cd;
            cd.vertex = vbase + i;
            memcpy(cd.position, d->p, sizeof cd.position);
            memcpy(cd.normal, d->n, sizeof cd.normal);
            memcpy(cd.tangent, d->t, sizeof cd.tangent);
            kly_vec_push(&b->mesh_targets[t], cd);
        }
    }
    kly_free(v);
    kly_free(sk);
    kly_free(sk2);
    kly_free(u1);
    kly_free(cl);
    kly_free(idx);
    kly_free(md);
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
    b->node_remap = remap;
}

/* ---- skins, node weights, animations ---- */

static int32_t node_ref(const ModelBuild *b, const cgltf_node *n) {
    return n ? b->node_remap[cgltf_node_index(b->data, n)] : -1;
}

static void build_skins(ModelBuild *b) {
    const cgltf_data *d = b->data;
    for (cgltf_size si = 0; si < d->skins_count; si++) {
        const cgltf_skin *s = &d->skins[si];
        KlyCookedSkinInfo info = { cw_str(&b->w, s->name), b->joints.len, 0, node_ref(b, s->skeleton) };
        for (cgltf_size j = 0; j < s->joints_count; j++) {
            int32_t node = node_ref(b, s->joints[j]);
            if (node < 0) {
                WARN(b, "model %s: skin %u joint %u is not in the node tree", b->in->source_path, (unsigned)si, (unsigned)j);
                node = 0;
            }
            KlyCookedJoint cj;
            cj.node = (uint32_t)node;
            cj.skin = (uint32_t)si;
            static const float id[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
            memcpy(cj.inverse_bind, id, sizeof id);
            if (s->inverse_bind_matrices && j < s->inverse_bind_matrices->count)
                cgltf_accessor_read_float(s->inverse_bind_matrices, j, cj.inverse_bind, 16);
            kly_vec_push(&b->joints, cj);
        }
        info.joint_count = b->joints.len - info.first_joint;
        kly_vec_push(&b->skins, info);
    }
    /* per node, in NODE order */
    bool any = d->skins_count > 0;
    for (cgltf_size i = 0; i < d->nodes_count && !any; i++)
        any = d->nodes[i].weights_count || (d->nodes[i].mesh && d->nodes[i].mesh->weights_count);
    if (!any) return;
    kly_vec_resize(&b->node_anim, b->nodes.len);
    for (cgltf_size i = 0; i < d->nodes_count; i++) {
        const cgltf_node *n = &d->nodes[i];
        int32_t ni = b->node_remap[i];
        if (ni < 0) continue;
        KlyCookedNodeAnim na = { n->skin ? (int32_t)cgltf_skin_index(d, n->skin) : -1, b->mweights.len, 0, 0 };
        const cgltf_float *w = n->weights_count ? n->weights : n->mesh ? n->mesh->weights : NULL;
        cgltf_size wc = n->weights_count ? n->weights_count : n->mesh ? n->mesh->weights_count : 0;
        for (cgltf_size k = 0; w && k < wc; k++) kly_vec_push(&b->mweights, w[k]);
        na.weight_count = b->mweights.len - na.first_weight;
        b->node_anim.data[ni] = na;
    }
}

static void build_animations(ModelBuild *b) {
    const cgltf_data *d = b->data;
    for (cgltf_size ai = 0; ai < d->animations_count; ai++) {
        const cgltf_animation *a = &d->animations[ai];
        KlyCookedAnim ca = { cw_str(&b->w, a->name), b->chans.len, 0, 0.0f };
        for (cgltf_size ci = 0; ci < a->channels_count; ci++) {
            const cgltf_animation_channel *c = &a->channels[ci];
            const cgltf_animation_sampler *s = c->sampler;
            int32_t node = node_ref(b, c->target_node);
            if (!s || !s->input || !s->output || node < 0 || c->target_path == cgltf_animation_path_type_invalid ||
                c->target_path >= cgltf_animation_path_type_max_enum || s->input->count == 0) {
                WARN(b, "model %s: animation %u channel %u is unusable (skipped)", b->in->source_path, (unsigned)ai,
                     (unsigned)ci);
                continue;
            }
            uint32_t keys = (uint32_t)s->input->count;
            uint32_t interp = s->interpolation == cgltf_interpolation_type_step           ? KLY_ANIM_INTERP_STEP
                              : s->interpolation == cgltf_interpolation_type_cubic_spline ? KLY_ANIM_INTERP_CUBIC
                                                                                          : KLY_ANIM_INTERP_LINEAR;
            uint32_t mult = interp == KLY_ANIM_INTERP_CUBIC ? 3u : 1u;
            uint32_t path = c->target_path == cgltf_animation_path_type_translation ? KLY_ANIM_PATH_TRANSLATION
                            : c->target_path == cgltf_animation_path_type_rotation  ? KLY_ANIM_PATH_ROTATION
                            : c->target_path == cgltf_animation_path_type_scale     ? KLY_ANIM_PATH_SCALE
                                                                                    : KLY_ANIM_PATH_WEIGHTS;
            uint32_t comps = path == KLY_ANIM_PATH_ROTATION ? 4u : 3u;
            if (path == KLY_ANIM_PATH_WEIGHTS) {
                comps = (uint32_t)(s->output->count / ((cgltf_size)keys * mult));
                if (comps == 0 || (cgltf_size)comps * keys * mult != s->output->count || comps > 1024) {
                    WARN(b, "model %s: animation %u weights channel has a bad size (skipped)", b->in->source_path, (unsigned)ai);
                    continue;
                }
            } else if (s->output->count != (cgltf_size)keys * mult) {
                WARN(b, "model %s: animation %u channel %u has a bad output size (skipped)", b->in->source_path,
                     (unsigned)ai, (unsigned)ci);
                continue;
            }
            KlyCookedAnimChannel ch = { (uint32_t)node, path, interp, comps, keys, b->akeys.len, 0, 0 };
            float prev = -INFINITY;
            bool bad = false;
            for (uint32_t k = 0; k < keys; k++) {
                float t = 0;
                cgltf_accessor_read_float(s->input, k, &t, 1);
                if (!(t >= prev) || !isfinite(t)) bad = true;
                prev = t;
                kly_vec_push(&b->akeys, t);
                if (t > ca.duration) ca.duration = t;
            }
            if (bad) {
                WARN(b, "model %s: animation %u channel %u key times are not increasing (skipped)", b->in->source_path,
                     (unsigned)ai, (unsigned)ci);
                b->akeys.len = ch.times;
                continue;
            }
            ch.values = b->akeys.len;
            uint32_t elems = keys * mult * (path == KLY_ANIM_PATH_WEIGHTS ? comps : 1u);
            uint32_t per = path == KLY_ANIM_PATH_WEIGHTS ? 1u : comps;
            for (uint32_t e = 0; e < elems; e++) {
                float v[4] = { 0, 0, 0, 0 };
                cgltf_accessor_read_float(s->output, e, v, per);
                for (uint32_t k = 0; k < per; k++) kly_vec_push(&b->akeys, isfinite(v[k]) ? v[k] : 0.0f);
            }
            kly_vec_push(&b->chans, ch);
        }
        ca.channel_count = b->chans.len - ca.first_channel;
        if (!isfinite(ca.duration) || ca.duration < 0) ca.duration = 0;
        kly_vec_push(&b->anims, ca);
    }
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
        b.mesh_target_count = m->primitives_count ? (uint32_t)KLY_MIN(m->primitives[0].targets_count, (cgltf_size)1024) : 0;
        b.mesh_targets = b.mesh_target_count ? KLY_NEW_ARRAY(DeltaVec, b.mesh_target_count) : NULL;
        b.morph_flags = 0;
        for (cgltf_size pi = 0; pi < m->primitives_count; ++pi)
            read_primitive(&b, (uint32_t)mi, m, &m->primitives[pi]);
        cm.submesh_count = b.submeshes.len - cm.first_submesh;
        kly_vec_push(&b.meshes, cm);
        for (uint32_t t = 0; t < b.mesh_target_count; t++) {
            const char *tn = t < m->target_names_count ? m->target_names[t] : NULL;
            KlyCookedMorph mo = { (uint32_t)mi, cw_str(&b.w, tn), b.deltas.len, b.mesh_targets[t].len,
                                  t < m->weights_count ? m->weights[t] : 0.0f, b.morph_flags };
            kly_vec_push(&b.morphs, mo);
            for (uint32_t k = 0; k < b.mesh_targets[t].len; k++) kly_vec_push(&b.deltas, b.mesh_targets[t].data[k]);
            kly_vec_free(&b.mesh_targets[t]);
        }
        kly_free(b.mesh_targets);
        b.mesh_targets = NULL;
    }
    build_nodes(&b);
    build_skins(&b);
    build_animations(&b);
    uint32_t *pairs = morph_pairs(&b);
    kly_free(b.node_remap);
    cgltf_free(b.data);

    cw_section(&b.w, KLY_FOURCC('V', 'E', 'R', 'T'), b.verts.len, b.verts.data, sizeof(KlyCookedVertex) * b.verts.len);
    if (b.any_skin)
        cw_section(&b.w, KLY_FOURCC('S', 'K', 'I', 'N'), b.skin.len, b.skin.data, sizeof(KlyCookedSkin) * b.skin.len);
    if (b.any_skin && b.skin2.len)
        cw_section(&b.w, KLY_FOURCC('S', 'K', 'N', '2'), b.skin2.len, b.skin2.data, sizeof(KlyCookedSkin) * b.skin2.len);
    cw_section(&b.w, KLY_FOURCC('I', 'N', 'D', 'X'), b.indices.len, b.indices.data, sizeof(uint32_t) * b.indices.len);
    cw_section(&b.w, KLY_FOURCC('S', 'U', 'B', 'M'), b.submeshes.len, b.submeshes.data,
               sizeof(KlyCookedSubmesh) * b.submeshes.len);
    cw_section(&b.w, KLY_FOURCC('M', 'E', 'S', 'H'), b.meshes.len, b.meshes.data, sizeof(KlyCookedMesh) * b.meshes.len);
    cw_section(&b.w, KLY_FOURCC('M', 'A', 'T', 'L'), b.materials.len, b.materials.data,
               sizeof(KlyCookedMaterial) * b.materials.len);
    cw_section(&b.w, KLY_FOURCC('N', 'O', 'D', 'E'), b.nodes.len, b.nodes.data, sizeof(KlyCookedNode) * b.nodes.len);
    cw_section(&b.w, KLY_FOURCC('P', 'R', 'T', 'L'), b.portals.len, b.portals.data,
               sizeof(KlyCookedPortal) * b.portals.len);
#define OPT_SECTION(a, b2, c, d, vec)                                                                        \
    if ((vec).len) cw_section(&b.w, KLY_FOURCC(a, b2, c, d), (vec).len, (vec).data, sizeof(*(vec).data) * (vec).len)
    OPT_SECTION('N', 'A', 'N', 'M', b.node_anim);
    OPT_SECTION('S', 'K', 'N', 'S', b.skins);
    OPT_SECTION('J', 'N', 'T', 'S', b.joints);
    OPT_SECTION('M', 'T', 'G', 'T', b.morphs);
    OPT_SECTION('M', 'D', 'L', 'T', b.deltas);
    OPT_SECTION('M', 'W', 'T', 'S', b.mweights);
    OPT_SECTION('A', 'N', 'I', 'M', b.anims);
    OPT_SECTION('A', 'C', 'H', 'N', b.chans);
    OPT_SECTION('A', 'K', 'E', 'Y', b.akeys);
#undef OPT_SECTION
    if (pairs) cw_section(&b.w, KLY_FOURCC('M', 'P', 'A', 'R'), b.meshes.len, pairs, sizeof(uint32_t) * b.meshes.len);
    if (b.uv1.len) cw_section(&b.w, KLY_FOURCC('U', 'V', 'S', '1'), b.uv1.len, b.uv1.data, sizeof(UV1) * b.uv1.len);
    if (b.colors.len) cw_section(&b.w, KLY_FOURCC('C', 'O', 'L', 'R'), b.colors.len, b.colors.data, sizeof(Color4) * b.colors.len);
    if (b.any_kmat) cw_section(&b.w, KLY_FOURCC('M', 'K', 'M', 'T'), b.kmat.len, b.kmat.data, sizeof(uint64_t) * b.kmat.len);
    kly_free(pairs);
    cw_finish(&b.w, out);
    out->warnings = b.warnings;

    cw_free(&b.w);
    kly_vec_free(&b.verts);
    kly_vec_free(&b.uv1);
    kly_vec_free(&b.colors);
    kly_vec_free(&b.kmat);
    kly_vec_free(&b.skin);
    kly_vec_free(&b.skin2);
    kly_vec_free(&b.indices);
    kly_vec_free(&b.submeshes);
    kly_vec_free(&b.meshes);
    kly_vec_free(&b.materials);
    kly_vec_free(&b.nodes);
    kly_vec_free(&b.portals);
    kly_vec_free(&b.node_anim);
    kly_vec_free(&b.skins);
    kly_vec_free(&b.joints);
    kly_vec_free(&b.morphs);
    kly_vec_free(&b.deltas);
    kly_vec_free(&b.mweights);
    kly_vec_free(&b.anims);
    kly_vec_free(&b.chans);
    kly_vec_free(&b.akeys);
    return true;
}
