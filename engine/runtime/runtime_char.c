/* Characters in the runtime (kly/character.h, kly/char_anim.h).
 *
 * Every entity with a KlyCharacter gets a baker. At the end of each tick
 * the runtime compares each character (sanitised under the gates) with
 * what was last baked; a change starts a bake on the job system (the
 * baker is incremental, so a slider edit only redoes what it touched).
 * At the start of the next tick, before the ECS runs, the runtime waits
 * for those bakes and applies them: the skeleton and the deformable mesh
 * go into the animation library under ids derived from the entity, and the
 * entity gets (or keeps) its KlyAnimRig and KlySkinnedMesh, so it animates
 * with clips and graphs and draws through the GPU skinning path. Results
 * land exactly one tick after the change whatever the thread timing, so a
 * session replays the same. A change of live shape weights only sets the
 * mesh's morph weights (no new mesh); each tick the hair's secondary motion
 * takes the live weights the rig plays, which move its styled shape and
 * colliders with the body (kly_char_secondary_set_morph_weights).
 *
 * Gates: the project's content flags (project.kproj `content`: nudity,
 * young ages, and underwear as the cover of bodies without anatomy) and
 * the player's "content.nudity" setting (registered only when the project
 * allows nudity) decide what bakes show; a change of either re-bakes.
 *
 * KlyCharacterAsset: an entity naming a .kchar asset gets its KlyCharacter
 * from the cooked file when it has none, and again after a re-cook while
 * its description is still the loaded one.
 *
 * Base: the character base files (built from the MakeHuman assets by
 * klyto-charbase) are found in the project's cooked folder
 * (.klyto/cooked/character/humanoid.kcbase and its anatomy and young
 * files), else $KLY_CHAR_BASE_DIR, else the editor install's
 * share/klytotech/character, and cooked into the project when the runtime
 * cooks assets, so a shipped game reads its own. The parts and wear
 * library is the parts/ and wear/ folders beside them (cooked with them),
 * opened once for the base's core hash and given to every baker, so worn
 * items draw in a game as in the editor. The core file loads on a
 * background job and no tick waits for it: until it is in each character
 * shows a stand-in (kly_char_proxy_update: a capsule per bone on the same
 * skeleton, so it animates), replaced by the real bake once the base
 * arrives. Without a job system it loads in place. Without a base the
 * stand-ins stay (one error is logged). The anatomy and young files load
 * only once a character needs them. The switch is part of the
 * simulation (bakes move bones): a session being recorded notes the tick
 * the base became visible, and a replay keeps the stand-ins until exactly
 * that tick (waiting for its own load then, or loading in place), so
 * sessions replay tick for tick however long the load takes.
 *
 * Interactive bakes. With a job system the bakers run their parallel
 * stages on the runtime's workers and bake interactively
 * (KlyCharBakeOptions.interactive): an in-game creator's slider re-bakes
 * in a fraction of a full bake, and lands, like any bake, at the next
 * tick start (a character's first bake is a full one). What an
 * interactive bake leaves out (the morph targets' deltas: expressions,
 * their correctives and live shapes keep the last bake's, or have none
 * while the vertex layout changed; the garment corrective; the fit of
 * bend correctives whose inputs changed) is refined in the background
 * once a tick ends without a new edit of the character
 * (kly_char_baker_refine, a low priority job); the refined morphs land
 * at the first tick start after it finished, and the mesh is re-baked in
 * place (kly_anim_mesh_assign: no new library entry, so no rig rebinds).
 * Only presentation depends on when that is: the refinement changes
 * nothing but the mesh's morph deltas (and the garment corrective), while
 * the skeleton, colliders, strand rig and the morphs' names, weights and
 * drivers with the live shapes' rig and collider deltas (all the
 * simulation reads) are the interactive bake's own bytes, which are the
 * full bake's. So ticks are
 * the same on any number of workers and in replays whether or not (and
 * whenever) a refinement has landed; kly_runtime_char_bake's morph deltas
 * are presentation data. Without a job system bakes are full ones.
 *
 * Saves store KlyCharacter (parameters), never meshes: after a load the
 * characters bake again (at once, like a loading screen). The hair's
 * simulation state is simulation state: the "CHRS" chunk keeps it per
 * character (by GUID, with the bake it ran on), and a load puts it back
 * on the re-baked character. A new bake of a character (a slider, a live
 * shape weight) takes the hair's state over from the previous one,
 * re-seated on the new strand lengths, rather than resetting it. */
#include "kly/anim_pose.h"
#include "kly/char_anim.h"
#include "kly/char_creator.h"
#include "kly/fs.h"
#include "kly/render.h"
#include "kly/save.h"
#include "kly/serial.h"

#include "runtime_internal.h"
#include "runtime_water.h"
#include "kly/module.h"

#include <math.h>
#include <stdatomic.h>


typedef struct RtCharSlot {
    KlyEntity e;
    uint64_t key;              /* GUID (or entity) the library ids derive from */
    KlyCharBaker *baker;
    KlyCharacter want;         /* the description the job bakes */
    KlyCharBakeOptions opt;
    uint64_t want_hash;        /* of want + options; 0 = never requested */
    uint64_t applied_hash;
    uint32_t dirty;            /* job output */
    KlyAnimMesh *mesh;         /* job output (moved into the library when applied) */
    KlySkeleton *skel;
    bool busy, ready, seen;
    /* the background refinement of an interactive bake: running in the
     * baker, then its mesh made on a job (rmesh), then re-baked in place */
    uint8_t refine;            /* RT_REFINE_* */
    KlyAnimMesh *rmesh;
    KlyJobCounter rcounter;    /* the refined mesh's job */
    uint8_t rest;              /* KlyCharRest of the skeleton and mesh last built */
    KlyCharProxy *proxy;       /* the stand-in while the base loads */
    const KlyCharBake *proxy_bake; /* set while the stand-in is what is (to be) applied */
    uint64_t tex_guid[KLY_CHAR_MAX_TEXTURES];
    uint32_t tex_count;
    uint64_t slots_hash;       /* KlyCharacterMaterials applied last */
    KlyCharSecondary *sec;     /* legs and hair on the applied bake */
    float press[KLY_CHAR_LEGS_PRESS_COUNT]; /* the regional legsPress weights last set */
    float bend[KLY_CHAR_JOINT_BEND_COUNT];  /* the jointBend weights last set */
    uint64_t sec_hash;         /* applied_hash it was built for */
    /* the live shapes that move the hair and colliders: the bake's weights,
     * and per morph its name and slot in the rig (-1 = none), refound when
     * the rig changes */
    float *live_w;
    uint32_t live_n;           /* bake morphs */
    KlyVec(uint32_t) live_morph;
    KlyVec(char *) live_name;
    KlyVec(int32_t) live_slot;
    const KlyRig *live_rig;
    uint32_t live_rig_morphs;
} RtCharSlot;

typedef struct RtCharState {
    uint64_t guid, bake_hash;
    KlyVec(uint8_t) bytes;
} RtCharState;

enum { RT_REFINE_NONE, RT_REFINE_RUNNING, RT_REFINE_MESH };

struct RtChar {
    KlyRuntime *rt;
    KlyCharBase *base;
    bool base_failed, anatomy_tried, young_tried;
    char dir[1024];            /* the folder the base files are read from */
    /* the parts and wear beside the base files (dir/parts, dir/wear),
     * opened with the first bake */
    KlyCharLibrary *lib;
    /* the core file's background load */
    bool loading;
    KlyCharBase *loaded_base;
    KlyJobCounter gen_counter;
    KlyQuery *q_char, *q_asset;
    KlyVec(RtCharSlot *) slots; /* sorted by entity */
    KlyJobCounter counter;
    uint32_t bakes, uploads, refined, in_place, creases;
    KlyMap recooked;           /* character assets re-cooked since the last tick (hot reload) */
    /* hair state from a loaded save, until its character's secondary exists */
    KlyVec(RtCharState) loaded;
    /* the in-game creator's preview (rt_char_preview): its entity, the
     * animation player it had, the pose and expression shown (-1: none
     * yet), and whether the expression still has to reach its rig */
    uint64_t pv_guid;
    bool pv_had_player, pv_expr_dirty;
    KlyAnimPlayer pv_player;
    int32_t pv_pose, pv_expr;
};

static uint64_t lib_id(const RtCharSlot *s, const char *what) { return kly_hash_combine(s->key, kly_hash_cstr(what)) | 1u; }

/* ---- the base ---- */

/* The project's cooked character folder. */
static void cooked_char_dir(const KlyRuntime *rt, KlyStrBuf *dir) {
    KlyStrBuf cooked = { 0 };
    rt_cooked_dir(rt, &cooked);
    kly_path_join(dir, kly_sb_cstr(&cooked), "character");
    kly_sb_free(&cooked);
}

/* Where the base files are: the cooked folder, else $KLY_CHAR_BASE_DIR,
 * else the editor install's share/klytotech/character (into c->dir). */
static bool find_base(const KlyRuntime *rt, RtChar *c) {
    KlyStrBuf dir = { 0 }, core = { 0 };
    cooked_char_dir(rt, &dir);
    kly_path_join(&core, kly_sb_cstr(&dir), kly_char_base_file_names[0]);
    bool ok = kly_fs_exists(kly_sb_cstr(&core));
    if (ok) snprintf(c->dir, sizeof c->dir, "%s", kly_sb_cstr(&dir));
    kly_sb_free(&dir);
    kly_sb_free(&core);
    if (ok) return true;
    char inst[1024];
    const char *install = kly_module_install_path("share/klytotech/character", true, inst, sizeof inst) ? inst : NULL;
    return kly_char_base_find(NULL, install, c->dir, sizeof c->dir);
}

/* The parts and wear folders beside the base files, copied with them
 * (each folder's files in kly_fs_list order). */
static bool cook_library(const char *from_dir, const char *to_dir) {
    static const char *const subs[2] = { "parts", "wear" };
    bool ok = true;
    for (int k = 0; k < 2 && ok; ++k) {
        KlyStrBuf from = { 0 }, to = { 0 };
        kly_path_join(&from, from_dir, subs[k]);
        kly_path_join(&to, to_dir, subs[k]);
        KlyPathList files = { 0 };
        if (kly_fs_is_dir(kly_sb_cstr(&from)) && kly_fs_list(kly_sb_cstr(&from), &files)) {
            kly_fs_mkdirs(kly_sb_cstr(&to));
            for (uint32_t i = 0; i < files.len && ok; ++i) {
                KlyStrBuf f = { 0 }, t = { 0 };
                kly_path_join(&f, kly_sb_cstr(&from), files.data[i]);
                kly_path_join(&t, kly_sb_cstr(&to), files.data[i]);
                size_t n = 0;
                char *data = kly_fs_is_dir(kly_sb_cstr(&f)) ? NULL : kly_fs_read(kly_sb_cstr(&f), &n);
                if (data) ok = kly_fs_write(kly_sb_cstr(&t), data, n);
                if (!ok) kly_log_error("runtime: cannot cook the character file %s", kly_sb_cstr(&f));
                kly_free(data);
                kly_sb_free(&f);
                kly_sb_free(&t);
            }
        }
        kly_fs_list_free(&files);
        kly_sb_free(&from);
        kly_sb_free(&to);
    }
    return ok;
}

/* Copies the base files into the project's cooked folder (what games
 * ship) from where they were found. */
static bool cook_base(KlyRuntime *rt, const RtChar *c) {
    if (!rt->project_path || !c->dir[0]) return false;
    KlyStrBuf dir = { 0 };
    cooked_char_dir(rt, &dir);
    bool ok = true;
    if (strcmp(kly_sb_cstr(&dir), c->dir) != 0) {
        kly_fs_mkdirs(kly_sb_cstr(&dir));
        for (int i = 0; i < 3 && ok; ++i) {
            KlyStrBuf from = { 0 }, to = { 0 };
            kly_path_join(&from, c->dir, kly_char_base_file_names[i]);
            kly_path_join(&to, kly_sb_cstr(&dir), kly_char_base_file_names[i]);
            size_t n = 0;
            char *data = kly_fs_read(kly_sb_cstr(&from), &n);
            ok = data && kly_fs_write(kly_sb_cstr(&to), data, n);
            if (!ok) kly_log_error("runtime: cannot cook the character base file %s", kly_sb_cstr(&from));
            kly_free(data);
            kly_sb_free(&from);
            kly_sb_free(&to);
        }
        ok = ok && cook_library(c->dir, kly_sb_cstr(&dir));
    }
    kly_sb_free(&dir);
    return ok;
}

/* The library of the project's own parts and wear (compiled by the
 * editor into the cooked character folder's project/) and those beside
 * the base files (built for this core base), opened once on the tick's
 * thread; the bakers only read it. Listed in id order, so every machine
 * resolves the same items. */
static const KlyCharLibrary *char_library(RtChar *c) {
    if (!c->lib && c->base && c->dir[0]) {
        KlyStrBuf own = { 0 };
        cooked_char_dir(c->rt, &own);
        kly_sb_append_c(&own, "/" KLY_CHAR_PROJECT_ITEMS_DIR);
        const char *dirs[2] = { kly_sb_cstr(&own), c->dir };
        c->lib = kly_char_library_open(dirs, 2, kly_char_base_hash(c->base));
        kly_sb_free(&own);
    }
    return c->lib;
}

/* One of the base's files (0 core, 1 anatomy, 2 young) from c->dir. */
static char *read_base_file(const RtChar *c, int which, size_t *n, KlyStrBuf *path) {
    kly_path_join(path, c->dir, kly_char_base_file_names[which]);
    return kly_fs_read(kly_sb_cstr(path), n);
}

static void load_job(void *arg) {
    RtChar *c = arg;
    KlyStrBuf p = { 0 };
    size_t n = 0;
    char *data = read_base_file(c, 0, &n, &p);
    c->loaded_base = data ? kly_char_base_load(data, n) : NULL;
    kly_free(data);
    kly_sb_free(&p);
}

static void base_missing(RtChar *c) {
    c->base_failed = true;
    if (c->dir[0]) kly_log_error("runtime: character base in %s unreadable; characters stay stand-ins", c->dir);
    else
        kly_log_error("runtime: no character base (.klyto/cooked/character, $KLY_CHAR_BASE_DIR or the install's "
                      "share/klytotech/character); characters stay stand-ins");
}

/* The base once it is there: its core file loaded on a job (NULL
 * meanwhile: `pending` says it is coming), or in place without a job
 * system or when `wait` is set. NULL and not pending: there is none. */
static KlyCharBase *load_base_ex(KlyRuntime *rt, RtChar *c, bool wait, bool *pending);

static KlyCharBase *load_base(KlyRuntime *rt, RtChar *c) { return load_base_ex(rt, c, true, NULL); }

static KlyCharBase *load_base_ex(KlyRuntime *rt, RtChar *c, bool wait, bool *pending) {
    if (pending) *pending = false;
    if (c->loading) {
        if (!wait && atomic_load(&c->gen_counter.pending) > 0) {
            if (pending) *pending = true;
            return NULL;
        }
        if (rt->jobs) kly_job_wait(rt->jobs, &c->gen_counter);
        c->loading = false;
        c->base = c->loaded_base;
        c->loaded_base = NULL;
        if (!c->base) base_missing(c);
        return c->base;
    }
    if (c->base || c->base_failed) return c->base;
    if (!find_base(rt, c)) {
        base_missing(c);
        return NULL;
    }
    if (!wait && rt->jobs) {
        /* stand-ins show meanwhile */
        c->loading = true;
        kly_job_submit(rt->jobs, load_job, c, KLY_JOB_LOW, &c->gen_counter);
        if (pending) *pending = true;
        return NULL;
    }
    load_job(c);
    c->base = c->loaded_base;
    c->loaded_base = NULL;
    if (!c->base) base_missing(c);
    return c->base;
}

/* An extra file (1 anatomy, 2 young) into the base, once a character
 * needs it. Loading adds targets to the base every baker reads: the
 * bakes on the workers finish first and background refinements stop (the
 * next poll starts them again; they are presentation only). */
static void need_extra(KlyRuntime *rt, RtChar *c, int which) {
    bool *tried = which == 1 ? &c->anatomy_tried : &c->young_tried;
    bool has = which == 1 ? kly_char_base_has_anatomy(c->base) : kly_char_base_has_young(c->base);
    if (!c->base || has || *tried) return;
    *tried = true;
    if (rt->jobs) kly_job_wait(rt->jobs, &c->counter);
    kly_vec_foreach(RtCharSlot *, sp, &c->slots) if ((*sp)->baker) kly_char_baker_set_jobs((*sp)->baker, rt->jobs);
    KlyStrBuf p = { 0 };
    size_t n = 0;
    char *data = read_base_file(c, which, &n, &p);
    bool ok = data && (which == 1 ? kly_char_base_load_anatomy(c->base, data, n) : kly_char_base_load_young(c->base, data, n));
    if (!ok) kly_log_warn("runtime: character %s file %s unavailable", which == 1 ? "anatomy" : "young", kly_sb_cstr(&p));
    kly_free(data);
    kly_sb_free(&p);
}

static void need_anatomy(KlyRuntime *rt, RtChar *c) { need_extra(rt, c, 1); }

bool rt_char_cook_base(KlyRuntime *rt) {
    RtChar *c = rt->char_bakes;
    if (!c || (!c->dir[0] && !find_base(rt, c))) return false;
    return cook_base(rt, c);
}

/* ---- slots ---- */

static RtCharSlot *slot_of(RtChar *c, KlyEntity e, bool create) {
    uint32_t lo = 0, hi = c->slots.len;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (c->slots.data[mid]->e < e) lo = mid + 1;
        else hi = mid;
    }
    if (lo < c->slots.len && c->slots.data[lo]->e == e) return c->slots.data[lo];
    if (!create) return NULL;
    RtCharSlot *s = KLY_NEW(RtCharSlot);
    s->e = e;
    kly_char_init(&s->want);
    kly_vec_push(&c->slots, s);
    memmove(&c->slots.data[lo + 1], &c->slots.data[lo], sizeof(RtCharSlot *) * (c->slots.len - 1 - lo));
    c->slots.data[lo] = s;
    return s;
}

static void release_textures(KlyRuntime *rt, RtCharSlot *s) {
    KlyRenderer *r = kly_runtime_renderer(rt);
    for (uint32_t i = 0; i < s->tex_count; ++i)
        if (r && s->tex_guid[i]) kly_renderer_texture_release(r, s->tex_guid[i]);
    s->tex_count = 0;
}

static void live_clear(RtCharSlot *s) {
    kly_vec_foreach(char *, n, &s->live_name) kly_free(*n);
    kly_vec_clear(&s->live_name);
    kly_vec_clear(&s->live_morph);
    kly_vec_clear(&s->live_slot);
    kly_free(s->live_w);
    s->live_w = NULL;
    s->live_n = 0;
    s->live_rig = NULL;
}

/* The refined mesh's job done (it reads the baker's result). */
static void refine_mesh_wait(KlyRuntime *rt, RtCharSlot *s) {
    if (rt->jobs && s->refine == RT_REFINE_MESH) kly_job_wait(rt->jobs, &s->rcounter);
}

/* A refinement in flight dropped (the baker drops its own with the next
 * update). */
static void refine_drop(KlyRuntime *rt, RtCharSlot *s) {
    refine_mesh_wait(rt, s);
    kly_anim_mesh_destroy(s->rmesh);
    s->rmesh = NULL;
    s->refine = RT_REFINE_NONE;
}

static void slot_free(KlyRuntime *rt, RtCharSlot *s) {
    refine_drop(rt, s);
    live_clear(s);
    kly_vec_free(&s->live_name);
    kly_vec_free(&s->live_morph);
    kly_vec_free(&s->live_slot);
    release_textures(rt, s);
    kly_char_baker_destroy(s->baker);
    kly_char_proxy_destroy(s->proxy);
    kly_char_secondary_destroy(s->sec);
    kly_char_fini(&s->want);
    kly_anim_mesh_destroy(s->mesh);
    kly_skeleton_destroy(s->skel);
    kly_free(s);
}

/* ---- jobs ---- */

static void refine_mesh_job(void *arg) {
    RtCharSlot *s = arg;
    const KlyCharBake *b = kly_char_baker_result(s->baker);
    s->rmesh = b ? kly_char_bake_anim_mesh_lod(b, "character", lib_id(s, "char.mesh"), (KlyCharRest)s->rest) : NULL;
}

static void bake_job(void *arg) {
    RtCharSlot *s = arg;
    s->dirty = kly_char_baker_update(s->baker, &s->want, &s->opt);
    const KlyCharBake *b = kly_char_baker_result(s->baker);
    KlyCharRest rest = s->want.aligned_rest ? KLY_CHAR_REST_BONE_ALIGNED : KLY_CHAR_REST_IDENTITY;
    bool rest_changed = b && rest != (KlyCharRest)s->rest;
    if (b && ((s->dirty & ~(uint32_t)(KLY_CHAR_DIRTY_MORPH_WEIGHTS | KLY_CHAR_DIRTY_CREASES)) || rest_changed)) {
        if (rest_changed || (s->dirty & (KLY_CHAR_DIRTY_POSITIONS | KLY_CHAR_DIRTY_TOPOLOGY | KLY_CHAR_DIRTY_SKELETON |
                                         KLY_CHAR_DIRTY_MORPHS | KLY_CHAR_DIRTY_MATERIALS | KLY_CHAR_DIRTY_TEXTURES)))
            s->mesh = kly_char_bake_anim_mesh_lod(b, "character", lib_id(s, "char.mesh"), rest);
        if (rest_changed || (s->dirty & KLY_CHAR_DIRTY_SKELETON)) s->skel = kly_char_bake_skeleton_ex(b, rest);
        s->rest = (uint8_t)rest;
    }
    s->ready = true;
}

/* ---- applying a bake (main thread, tick start) ---- */

static uint32_t upload_texture(KlyRenderer *r, const KlyCharTexture *t, uint64_t guid) {
    KlyTextureMip mips[16];
    uint64_t off = 0;
    uint32_t w = t->width, h = t->height;
    for (uint32_t m = 0; m < t->mip_count && m < 16; ++m) {
        uint64_t size = (uint64_t)w * h * 4;
        mips[m] = (KlyTextureMip){ t->pixels + off, size };
        off += size;
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
    KlyRenderTextureDesc d = { t->linear ? KLY_FORMAT_RGBA8_UNORM : KLY_FORMAT_RGBA8_SRGB, t->width, t->height, t->mip_count < 16 ? t->mip_count : 16, mips, t->name,
                               NULL };
    return kly_renderer_texture_acquire(r, guid, &d);
}

static uint64_t slots_hash(const KlyCharacterMaterials *cm) {
    return cm ? kly_hash_bytes(cm, sizeof *cm, 0x736c6f7473ull) : 0;
}

/* Shader-graph material slots (KlyCharacterMaterials) onto the bake's
 * materials; regions without one keep the character's own. */
static void apply_slots(KlyRuntime *rt, RtCharSlot *s, const KlyCharBake *b) {
    const KlyCharacterMaterials *cm = kly_get(rt->ecs, s->e, KlyCharacterMaterials);
    uint64_t kmats[64] = { 0 };
    uint32_t n = b->material_count < 64 ? b->material_count : 64;
    for (uint32_t m = 0; m < n; ++m) kmats[m] = kly_char_material_slot(cm, b->materials[m].name);
    /* the levels of detail: their materials' */
    for (uint32_t i = 0; i < b->lod_submesh_count && n < 64; ++i) kmats[n++] = kmats[b->lod_submeshes[i].submesh.material];
    s->slots_hash = slots_hash(cm);
    rt_anim_set_material_slots(rt, lib_id(s, "char.mesh"), kmats, n);
}

/* Materials with the bake's textures uploaded (presentation only). */
static void apply_materials(KlyRuntime *rt, RtChar *c, RtCharSlot *s, const KlyCharBake *b) {
    KlyRenderer *r = kly_runtime_renderer(rt);
    KlyMaterialDesc mats[64];
    uint32_t n = b->material_count < 64 ? b->material_count : 64;
    uint32_t tex[KLY_CHAR_MAX_TEXTURES], ntex = b->texture_count < KLY_CHAR_MAX_TEXTURES ? b->texture_count : KLY_CHAR_MAX_TEXTURES;
    for (uint32_t t = 0; t < KLY_CHAR_MAX_TEXTURES; ++t) tex[t] = KLY_BINDLESS_NONE;
    if (r) {
        release_textures(rt, s);
        for (uint32_t t = 0; t < ntex; ++t) {
            uint64_t guid = kly_hash_combine(lib_id(s, b->textures[t].name), b->textures[t].hash) | 1u;
            tex[t] = upload_texture(r, &b->textures[t], guid);
            s->tex_guid[s->tex_count++] = guid;
            c->uploads++;
        }
    }
    for (uint32_t m = 0; m < n; ++m) mats[m] = kly_char_material_desc(&b->materials[m], tex, ntex);
    /* the hair's levels of detail (kly_char_bake_anim_mesh_lod): each its
     * material's */
    for (uint32_t i = 0; i < b->lod_submesh_count && n < 64; ++i) mats[n++] = mats[b->lod_submeshes[i].submesh.material];
    rt_anim_set_materials(rt, lib_id(s, "char.mesh"), mats, n, s->tex_guid, s->tex_count);
    /* the hair's levels of detail: its mass and big locks coarser while the
     * head covers under about 5% of the view's height, coarser again and
     * its small locks (tips, flyaways, facial hair's) left out under 2%
     * (their triangles aren't drawn for a few pixels) */
    uint64_t hide[3];
    for (uint32_t l = 0; l < 3; ++l) hide[l] = kly_char_bake_lod_hidden(b, l);
    rt_anim_set_material_lod(rt, lib_id(s, "char.mesh"), hide, 0.25f, 0.05f, 0.02f);
    apply_slots(rt, s, b);
}

static void apply(KlyRuntime *rt, RtChar *c, RtCharSlot *s) {
    s->ready = s->busy = false;
    const KlyCharBake *b = s->proxy_bake ? s->proxy_bake : kly_char_baker_result(s->baker);
    if (!b || !kly_entity_alive(rt->ecs, s->e)) {
        kly_anim_mesh_destroy(s->mesh);
        kly_skeleton_destroy(s->skel);
        s->mesh = NULL, s->skel = NULL;
        return;
    }
    KlyAnimLibrary *lib = kly_runtime_anim_library(rt);
    uint64_t skel_id = lib_id(s, "char.skeleton"), mesh_id = lib_id(s, "char.mesh");
    if (s->skel) kly_anim_library_add_skeleton(lib, skel_id, s->skel);
    if (s->mesh) {
        if (s->dirty & (KLY_CHAR_DIRTY_MATERIALS | KLY_CHAR_DIRTY_TEXTURES) || !s->applied_hash) apply_materials(rt, c, s, b);
        /* the same topology: re-baked in place (the library entry, the
         * animation bindings and the GPU instance stay; only what changed
         * is uploaded) */
        if (s->proxy_bake) kly_anim_library_add_mesh(lib, mesh_id, s->mesh);
        else if (kly_anim_library_update_mesh(lib, mesh_id, s->mesh)) c->in_place++;
    } else if (!s->proxy_bake && (s->dirty & KLY_CHAR_DIRTY_CREASES) && b->crease_count) {
        /* a weight edit: the garments in creases where a re-bake puts them
         * (the mesh's rest positions in place; presentation only) */
        if (kly_anim_library_set_mesh_positions(lib, mesh_id, b->crease_indices, b->crease_rest, b->crease_count)) c->creases++;
    }
    s->skel = NULL, s->mesh = NULL;
    /* the entity animates with the character's skeleton and draws its mesh */
    KlyAnimRig *rig = kly_get_mut(rt->ecs, s->e, KlyAnimRig);
    if (!rig) kly_set(rt->ecs, s->e, KlyAnimRig, { skel_id, 0 });
    else if (rig->skeleton != skel_id) rig->skeleton = skel_id;
    KlySkinnedMesh *sm = kly_get_mut(rt->ecs, s->e, KlySkinnedMesh);
    /* dual quaternions: bent and twisted joints keep their volume */
    if (!sm) kly_set(rt->ecs, s->e, KlySkinnedMesh, { mesh_id, 0, true });
    else if (sm->mesh != mesh_id) sm->mesh = mesh_id;
    /* live shape weights: overrides on the rig (no new mesh) */
    KlyAnim *anim = kly_runtime_anim(rt);
    for (uint32_t i = 0; anim && i < b->morph_count; ++i)
        if (b->morphs[i].kind == KLY_CHAR_MORPH_SHAPE) kly_anim_set_morph(anim, s->e, b->morphs[i].name, b->morphs[i].weight);
    s->applied_hash = s->want_hash;
    if (!s->proxy_bake) c->bakes++;
}

/* Refinements that finished: the refined bake's mesh is made on a job,
 * then re-baked into the library's in place (presentation only: see the
 * top of the file). */
static void refine_poll(KlyRuntime *rt, RtChar *c) {
    KlyAnimLibrary *lib = kly_runtime_anim_library(rt);
    kly_vec_foreach(RtCharSlot *, sp, &c->slots) {
        RtCharSlot *s = *sp;
        if (s->busy || !s->refine) continue;
        if (s->refine == RT_REFINE_RUNNING) {
            uint32_t d = kly_char_baker_refine(s->baker, false);
            if (kly_char_baker_pending(s->baker)) continue;
            s->refine = RT_REFINE_NONE;
            if (!(d & KLY_CHAR_DIRTY_MORPHS)) continue;
            s->refine = RT_REFINE_MESH;
            s->rcounter = (KlyJobCounter){ 0 };
            kly_job_submit(rt->jobs, refine_mesh_job, s, KLY_JOB_LOW, &s->rcounter);
            continue;
        }
        if (atomic_load(&s->rcounter.pending) > 0) continue;
        /* (always in place: a refinement changes only morphs) */
        if (s->rmesh && kly_anim_library_mesh(lib, lib_id(s, "char.mesh"))) {
            if (kly_anim_library_update_mesh(lib, lib_id(s, "char.mesh"), s->rmesh)) c->refined++;
            else kly_log_warn("runtime: a refined character mesh changed its topology");
        } else {
            kly_anim_mesh_destroy(s->rmesh);
        }
        s->rmesh = NULL;
        s->refine = RT_REFINE_NONE;
    }
}

static void preview_retry(KlyRuntime *rt, RtChar *c);

void rt_char_apply(KlyRuntime *rt) {
    RtChar *c = rt->char_bakes;
    if (!c) return;
    preview_retry(rt, c); /* the creator's expression once the preview's rig is there */
    if (rt->jobs) refine_poll(rt, c);
    bool any = false;
    kly_vec_foreach(RtCharSlot *, sp, &c->slots) any = any || (*sp)->busy;
    if (!any) return;
    if (rt->jobs) kly_job_wait(rt->jobs, &c->counter);
    kly_vec_foreach(RtCharSlot *, sp, &c->slots) if ((*sp)->busy && (*sp)->ready) apply(rt, c, *sp);
}

/* ---- the in-game creator's preview ---- */

static void gates_of(const KlyRuntime *rt, KlyCharGates *g);

/* The look in text on e (its KlyCharacterAsset kept: Cancel gives that look back). */
static void preview_look(KlyRuntime *rt, KlyEntity e, const char *text) {
    if (!text || !text[0]) return;
    KlyCharGates g;
    gates_of(rt, &g);
    KlyCharacter ch;
    kly_char_init(&ch);
    if (kly_char_read_kdl(&ch, kly_str(text), &g, NULL)) kly_char_copy(kly_ensure(rt->ecs, e, KlyCharacter), &ch);
    kly_char_fini(&ch);
}

/* The preview's expression on its entity's rig (or NaN: none); false while
 * the rig isn't there yet (the next tick tries again). */
static bool preview_expression(KlyRuntime *rt, KlyEntity e, int32_t expr) {
    KlyAnim *anim = kly_runtime_anim(rt);
    const char *names[16];
    float w[16];
    uint32_t n = kly_char_creator_expression_weights(expr < 0 ? KLY_CHAR_EXPR_NEUTRAL : (KlyCharExpression)expr, names, w, 16);
    bool ok = anim != NULL;
    for (uint32_t i = 0; anim && i < n && i < 16; ++i) ok = kly_anim_set_morph(anim, e, names[i], expr < 0 ? NAN : w[i]) && ok;
    return ok;
}

static void preview_retry(KlyRuntime *rt, RtChar *c) {
    if (!c->pv_guid || !c->pv_expr_dirty) return;
    KlyEntity e = kly_entity_by_guid(rt->ecs, c->pv_guid);
    if (e && preview_expression(rt, e, c->pv_expr)) c->pv_expr_dirty = false;
}

void rt_char_preview(KlyRuntime *rt, uint64_t guid, const char *action, float value, const char *text) {
    RtChar *c = rt->char_bakes;
    KlyEntity e = guid ? kly_entity_by_guid(rt->ecs, guid) : KLY_ENTITY_NULL;
    if (!c || !e || !action) return;
    KlyAnim *anim = kly_runtime_anim(rt);
    if (!strcmp(action, "character.preview")) {
        if (c->pv_guid != guid) {
            c->pv_guid = guid;
            const KlyAnimPlayer *p = kly_get(rt->ecs, e, KlyAnimPlayer);
            c->pv_had_player = p != NULL;
            if (p) c->pv_player = *p;
            c->pv_pose = c->pv_expr = -1;
        }
        preview_look(rt, e, text); /* the look being edited */
        int32_t v = value >= 0 ? (int32_t)value : 0;
        int32_t pose = v % 8, expr = v / 8;
        if (pose >= KLY_CHAR_POSE_COUNT) pose = KLY_CHAR_POSE_IDLE;
        if (expr >= KLY_CHAR_EXPR_COUNT) expr = KLY_CHAR_EXPR_NEUTRAL;
        if (pose != c->pv_pose && anim) {
            /* the pose clip, added to the library the first time a preview plays it */
            uint64_t clip = kly_char_pose_clip_id((KlyCharPose)pose);
            KlyAnimLibrary *lib = kly_anim_library(anim);
            if (!kly_anim_library_clip(lib, clip)) {
                KlyClip cl;
                kly_char_pose_clip((KlyCharPose)pose, &cl);
                kly_anim_library_add_clip(lib, &cl);
                kly_clip_free(&cl);
            }
            KlyAnimPlayer *p = kly_ensure(rt->ecs, e, KlyAnimPlayer);
            p->clip = clip;
            p->time = 0;
            p->speed = 1;
            p->playing = true;
            p->loop = true;
            p->root_motion = 0;
            p->root_bone = -1;
            c->pv_pose = pose;
        }
        if (expr != c->pv_expr) c->pv_expr = expr, c->pv_expr_dirty = true;
        preview_retry(rt, c);
        return;
    }
    /* the end: the entity's own animation player and expressions back */
    if (c->pv_guid == guid) {
        if (c->pv_had_player) *kly_ensure(rt->ecs, e, KlyAnimPlayer) = c->pv_player;
        else kly_remove(rt->ecs, e, KlyAnimPlayer);
        preview_expression(rt, e, -1);
        c->pv_guid = 0;
        c->pv_expr_dirty = false;
    }
    if (!strcmp(action, "character.preview.remove")) {
        kly_remove(rt->ecs, e, KlyCharacter); /* it had none */
    } else {
        preview_look(rt, e, text); /* cancelled: its own look */
    }
}

const KlyCharLibrary *rt_char_library_loaded(KlyRuntime *rt) {
    RtChar *c = rt->char_bakes;
    return c && c->base ? char_library(c) : NULL;
}

/* ---- simulation state in saves ---- */

/* A loaded save's hair state for this character, if it ran on this bake. */
static void take_loaded(RtChar *c, RtCharSlot *s) {
    if (!c->loaded.len || !s->sec) return;
    for (uint32_t i = 0; i < c->loaded.len; ++i) {
        RtCharState *st = &c->loaded.data[i];
        if (st->guid != s->key || st->bake_hash != s->sec_hash) continue;
        KlyBinReader r = kly_bin_reader(st->bytes.data, st->bytes.len);
        if (!kly_char_secondary_load(s->sec, &r)) kly_log_warn("runtime: saved hair state of %016llx doesn't fit its bake", (unsigned long long)st->guid);
        kly_vec_free(&st->bytes);
        c->loaded.data[i] = c->loaded.data[--c->loaded.len];
        return;
    }
}

static void loaded_clear(RtChar *c) {
    kly_vec_foreach(RtCharState, st, &c->loaded) kly_vec_free(&st->bytes);
    kly_vec_clear(&c->loaded);
}

#define RT_CHARS_VERSION 1u

static void chars_write(void *user, KlyBinWriter *w) {
    RtChar *c = user;
    kly_bin_varu(w, RT_CHARS_VERSION);
    uint32_t n = 0;
    kly_vec_foreach(RtCharSlot *, sp, &c->slots) n += (*sp)->sec && kly_entity_guid(c->rt->ecs, (*sp)->e) != 0;
    kly_bin_varu(w, n);
    kly_vec_foreach(RtCharSlot *, sp, &c->slots) {
        RtCharSlot *s = *sp;
        if (!s->sec || !kly_entity_guid(c->rt->ecs, s->e)) continue;
        kly_bin_u64(w, s->key);
        kly_bin_u64(w, s->sec_hash);
        KlyBinWriter one = { 0 };
        kly_char_secondary_save(s->sec, &one);
        kly_bin_varu(w, one.bytes.len);
        kly_bin_bytes(w, one.bytes.data, one.bytes.len);
        kly_bin_free(&one);
    }
}

static bool chars_read(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    RtChar *c = user;
    loaded_clear(c);
    uint64_t version = kly_bin_read_varu(r);
    if (version != RT_CHARS_VERSION) {
        kly_sb_appendf(warnings, "characters chunk version %llu is not supported\n", (unsigned long long)version);
        return true; /* the hair starts at rest */
    }
    uint64_t n = kly_bin_read_varu(r);
    for (uint64_t i = 0; i < n && !r->failed; ++i) {
        RtCharState st = { 0 };
        st.guid = kly_bin_read_u64(r);
        st.bake_hash = kly_bin_read_u64(r);
        uint64_t len = kly_bin_read_varu(r);
        if (r->failed || len > kly_bin_remaining(r)) break;
        const void *src = kly_bin_read_bytes(r, (size_t)len);
        if (!src) break;
        kly_vec_resize(&st.bytes, (uint32_t)len);
        if (len) memcpy(st.bytes.data, src, (size_t)len);
        kly_vec_push(&c->loaded, st);
    }
    if (r->failed) kly_sb_appendf(warnings, "characters chunk is truncated\n");
    /* characters whose bake is already the saved one take theirs now */
    kly_vec_foreach(RtCharSlot *, sp, &c->slots) if ((*sp)->sec && !(*sp)->busy && (*sp)->sec_hash == (*sp)->applied_hash) take_loaded(c, *sp);
    return true;
}

static void chars_clear(void *user) { loaded_clear(user); }

void rt_char_after_load(KlyRuntime *rt) {
    RtChar *c = rt->char_bakes;
    if (!c) return;
    rt_char_schedule(rt);
    kly_vec_foreach(RtCharSlot *, sp, &c->slots) if ((*sp)->busy) {
        rt_char_apply(rt);
        break;
    }
}

/* ---- secondary motion (main thread, after the ECS phases) ---- */

static KlyVec3 char_wind(KlyRuntime *rt, KlyEntity e) {
    KlyWorld *w = NULL;
    KlyGlobalPos gp;
    if (!kly_runtime_entity_global(rt, e, &w, &gp)) return kly_v3(0, 0, 0);
    RtWorld *rw = rt_world(rt, w);
    if (!rw || !rw->water || !rw->water->has_wind) return kly_v3(0, 0, 0);
    KlyDVec3 p = kly_world_pos_to_d(w, gp);
    return kly_wind_at(&rw->water->wind, kly_runtime_time(rt), p.x, p.z);
}

void rt_char_secondary(KlyRuntime *rt) {
    RtChar *c = rt->char_bakes;
    KlyAnim *anim = kly_runtime_anim(rt);
    if (!c || !anim) return;
    KlyMat4 local[KLY_CHAR_JOINT_MAX], orig[KLY_CHAR_JOINT_MAX];
    kly_vec_foreach(RtCharSlot *, sp, &c->slots) {
        RtCharSlot *s = *sp;
        if (!s->applied_hash || s->proxy_bake || !s->baker || !kly_entity_alive(rt->ecs, s->e)) continue;
        /* built from the applied bake; while the next one bakes (on a job
         * that owns the baker) the rig still plays this one */
        if (!s->busy && s->sec_hash != s->applied_hash) {
            const KlyCharBake *b = kly_char_baker_result(s->baker);
            KlyCharSecondary *old = s->sec;
            s->sec = b ? kly_char_secondary_create(b, (KlyCharRest)s->rest, NULL) : NULL;
            /* the hair goes on from where it was (a re-bake re-seats it) */
            if (s->sec && old) kly_char_secondary_take_state(s->sec, old);
            kly_char_secondary_destroy(old);
            s->sec_hash = s->applied_hash;
            take_loaded(c, s);
            /* the live shapes that move the hair or the colliders */
            live_clear(s);
            if (s->sec && b && b->morph_count) {
                s->live_n = b->morph_count;
                s->live_w = kly_alloc(sizeof(float) * b->morph_count);
                kly_char_bake_morph_weights(b, s->live_w);
                for (uint32_t m = 0; m < b->morph_count; ++m) {
                    if (!b->morphs[m].joint_deltas && !b->morphs[m].collider_deltas) continue;
                    kly_vec_push(&s->live_morph, m);
                    kly_vec_push(&s->live_name, kly_strdup(b->morphs[m].name));
                    kly_vec_push(&s->live_slot, -1);
                }
            }
        }
        if (!s->sec) continue;
        if (s->live_morph.len) {
            /* their weights as the rig plays them this tick (live sliders
             * set them as overrides; clips may key them) */
            const KlyRig *rig = kly_anim_rig(anim, s->e);
            const KlyPose *pose = kly_anim_pose(anim, s->e);
            if (rig && (rig != s->live_rig || kly_rig_morph_count(rig) != s->live_rig_morphs)) {
                for (uint32_t i = 0; i < s->live_morph.len; ++i) s->live_slot.data[i] = kly_rig_find_morph(rig, s->live_name.data[i]);
                s->live_rig = rig;
                s->live_rig_morphs = kly_rig_morph_count(rig);
            }
            for (uint32_t i = 0; rig && pose && i < s->live_morph.len; ++i) {
                int32_t slot = s->live_slot.data[i];
                if (slot >= 0 && (uint32_t)slot < pose->morph_count && pose->written[pose->bone_count + (uint32_t)slot])
                    s->live_w[s->live_morph.data[i]] = pose->morphs[slot];
            }
            kly_char_secondary_set_morph_weights(s->sec, s->live_w, s->live_n);
        }
        uint32_t n;
        const KlyMat4 *m = kly_anim_bone_models(anim, s->e, &n);
        if (!m || n > KLY_CHAR_JOINT_MAX) continue;
        memcpy(local, m, sizeof(KlyMat4) * n);
        memcpy(orig, m, sizeof(KlyMat4) * n);
        const KlyTransform *t = kly_get(rt->ecs, s->e, KlyTransform);
        KlyMat4 world = t ? kly_transform_matrix(*t) : kly_mat4_identity();
        /* the world's wind on the hair (only a world with a wind) */
        kly_char_secondary_set_wind(s->sec, char_wind(rt, s->e));
        /* the shoulder rhythm, contact IK (held hands and feet stay put in
         * the world), then the legs and hair */
        KlyCharContacts *cn = kly_get_mut(rt->ecs, s->e, KlyCharContacts);
        uint32_t moved = kly_char_secondary_step_contacts(s->sec, cn, local, n, world, rt->dt);
        /* the legs pressed together: their flattening corrective */
        float press[KLY_CHAR_LEGS_PRESS_COUNT];
        kly_char_secondary_press_weights(s->sec, press, KLY_CHAR_LEGS_PRESS_COUNT);
        for (uint32_t r = 0; r < KLY_CHAR_LEGS_PRESS_COUNT; ++r)
            if (press[r] != s->press[r]) {
                kly_anim_set_morph(anim, s->e, kly_char_legs_press_name(r), press[r]);
                s->press[r] = press[r];
            }
        /* the joints' bends: their volume-keeping correctives */
        float bend[KLY_CHAR_JOINT_BEND_COUNT];
        kly_char_secondary_bend_weights(s->sec, bend, KLY_CHAR_JOINT_BEND_COUNT);
        for (uint32_t r = 0; r < KLY_CHAR_JOINT_BEND_COUNT; ++r)
            if (bend[r] != s->bend[r]) {
                kly_anim_set_morph(anim, s->e, kly_char_joint_bend_name(r), bend[r]);
                s->bend[r] = bend[r];
            }
        if (!moved) continue;
        /* parents first: each set recomputes the bones below, then they get theirs */
        for (uint32_t j = 0; j < n; ++j)
            if (memcmp(&local[j], &orig[j], sizeof(KlyMat4)) != 0) kly_anim_set_bone_model(anim, s->e, j, local[j]);
    }
}

/* ---- scheduling (main thread, tick end) ---- */

static void gates_of(const KlyRuntime *rt, KlyCharGates *g) {
    KlyProjectContent pc = kly_project_content(rt->project);
    *g = kly_char_gates_from_settings(rt->settings, pc.nudity, pc.young_ages);
    /* the setting as applied at the last frame boundary, not a pending edit */
    double v = 0;
    g->player_nudity = pc.nudity && kly_setting_applied(rt->settings, "content.nudity", &v) && v >= 0.5;
    /* bodies without anatomy: the project's underwear, else the smooth cover */
    g->cover = pc.underwear ? KLY_CHAR_COVER_UNDERWEAR : KLY_CHAR_COVER_SMOOTH;
}

/* KlyCharacterAsset -> KlyCharacter (first sight, and after a re-cook). */
static void resolve_assets(KlyRuntime *rt, RtChar *c, const KlyCharGates *g) {
    if (!rt->assets) return;
    KlyIter it = kly_query_iter(rt->ecs, c->q_asset);
    KlyVec(KlyEntity) todo = { 0 };
    while (kly_query_next(&it))
        for (uint32_t i = 0; i < it.count; ++i) kly_vec_push(&todo, it.entities[i]);
    kly_vec_foreach(KlyEntity, ep, &todo) {
        KlyEntity e = *ep;
        KlyCharacterAsset *ca = kly_get_mut(rt->ecs, e, KlyCharacterAsset);
        const KlyCharacter *cur = kly_get(rt->ecs, e, KlyCharacter);
        if (!ca || !ca->asset) continue;
        if (cur && !kly_map_has(&c->recooked, ca->asset)) continue;
        if (cur && kly_char_hash(cur) != ca->loaded) continue; /* edited since: keep it */
        KlyMappedFile f;
        if (!kly_assets_map(rt->assets, ca->asset, &f)) continue;
        KlyCharacter fresh;
        kly_char_init(&fresh);
        KlyStrBuf warn = { 0 };
        bool ok = kly_char_read_cooked(&fresh, f.data, f.size, g, &warn);
        kly_cooked_unmap(&f);
        if (warn.len) kly_log_warn("runtime: character asset %016llx: %s", (unsigned long long)ca->asset, kly_sb_cstr(&warn));
        kly_sb_free(&warn);
        if (ok && (!cur || !kly_char_equal(cur, &fresh))) {
            KlyCharacter *dst = kly_ensure(rt->ecs, e, KlyCharacter);
            kly_char_copy(dst, &fresh);
            ca = kly_get_mut(rt->ecs, e, KlyCharacterAsset);
            if (ca) ca->loaded = kly_char_hash(dst);
        }
        kly_char_fini(&fresh);
    }
    kly_vec_free(&todo);
    kly_map_clear(&c->recooked);
}

bool kly_runtime_char_set_look(KlyRuntime *rt, KlyEntity e, uint64_t kchar_asset) {
    if (!e || !kly_entity_alive(rt->ecs, e) || !rt->assets || !kchar_asset) return false;
    KlyMappedFile f;
    if (!kly_assets_map(rt->assets, kchar_asset, &f)) return false;
    KlyCharGates g;
    gates_of(rt, &g);
    KlyCharacter fresh;
    kly_char_init(&fresh);
    KlyStrBuf warn = { 0 };
    bool ok = kly_char_read_cooked(&fresh, f.data, f.size, &g, &warn);
    kly_cooked_unmap(&f);
    kly_sb_free(&warn);
    if (ok) {
        KlyCharacter *dst = kly_ensure(rt->ecs, e, KlyCharacter);
        kly_char_copy(dst, &fresh);
        KlyCharacterAsset *ca = kly_ensure(rt->ecs, e, KlyCharacterAsset);
        ca->asset = kchar_asset;
        ca->loaded = kly_char_hash(dst);
    }
    kly_char_fini(&fresh);
    return ok;
}

bool kly_runtime_char_copy_look(KlyRuntime *rt, KlyEntity dst, KlyEntity src) {
    const KlyCharacter *from = src ? kly_get(rt->ecs, src, KlyCharacter) : NULL;
    if (!from || !dst || !kly_entity_alive(rt->ecs, dst) || dst == src) return from && dst == src;
    KlyCharacter copy;
    kly_char_init(&copy);
    kly_char_copy(&copy, from); /* from may move when dst gets the component */
    kly_char_copy(kly_ensure(rt->ecs, dst, KlyCharacter), &copy);
    kly_char_fini(&copy);
    kly_remove(rt->ecs, dst, KlyCharacterAsset); /* its own look now */
    return true;
}

bool rt_char_apply_text(KlyRuntime *rt, uint64_t guid, const char *text) {
    KlyEntity e = kly_entity_by_guid(rt->ecs, guid);
    if (!e || !text) return false;
    KlyCharGates g;
    gates_of(rt, &g);
    KlyCharacter c;
    kly_char_init(&c);
    bool ok = kly_char_read_kdl(&c, kly_str(text), &g, NULL);
    if (ok) {
        kly_char_copy(kly_ensure(rt->ecs, e, KlyCharacter), &c);
        kly_remove(rt->ecs, e, KlyCharacterAsset);
    }
    kly_char_fini(&c);
    return ok;
}

void rt_char_schedule(KlyRuntime *rt) {
    RtChar *c = rt->char_bakes;
    if (!c) return;
    /* replaying: the base becomes visible at the recorded tick, not when
     * this run's generation happens to finish */
    uint64_t base_at = 0;
    bool replay = rt_session_char_base_tick(rt, &base_at), hold = replay && rt->tick < base_at;
    KlyCharGates g;
    gates_of(rt, &g);
    resolve_assets(rt, c, &g);
    kly_vec_foreach(RtCharSlot *, sp, &c->slots) (*sp)->seen = false;
    KlyIter it = kly_query_iter(rt->ecs, c->q_char);
    while (kly_query_next(&it)) {
        const KlyCharacter *ch = kly_field(&it, KlyCharacter, 0);
        for (uint32_t i = 0; i < it.count; ++i) {
            KlyEntity e = it.entities[i];
            RtCharSlot *s = slot_of(c, e, true);
            s->seen = true;
            if (s->busy) continue;
            /* material slots changed: no re-bake, just the materials */
            if (s->applied_hash && s->baker && slots_hash(kly_get(rt->ecs, e, KlyCharacterMaterials)) != s->slots_hash) {
                const KlyCharBake *b = kly_char_baker_result(s->baker);
                if (b) apply_slots(rt, s, b);
            }
            /* interactive with workers (the refinement runs on them) */
            KlyCharBakeOptions opt = { .gates = g, .texture_size = rt->render ? 1024 : 64, .no_textures = !rt->render,
                                       .interactive = rt->jobs != NULL };
            uint64_t h = kly_hash_combine(kly_char_hash(&ch[i]), kly_hash_bytes(&opt.gates, sizeof opt.gates, 0x9a7e));
            h = kly_hash_combine(h, ((uint64_t)opt.texture_size << 1) | opt.no_textures);
            if (h == s->want_hash) {
                /* a tick without an edit after an interactive bake: its
                 * refinement starts in the background */
                if (s->baker && !s->proxy_bake && s->applied_hash == h && !s->refine && kly_char_baker_pending(s->baker)) {
                    kly_char_baker_refine(s->baker, false);
                    s->refine = RT_REFINE_RUNNING;
                }
                continue;
            }
            bool pending;
            KlyCharBase *base = load_base_ex(rt, c, replay && !hold, &pending);
            if (hold) pending = true; /* (started loading, or loaded: not visible yet) */
            if (!base || hold) {
                /* the base is loading (or missing): a stand-in, applied next
                 * tick like a bake (want_hash marks it, so the real bake
                 * follows) */
                uint64_t ph = h ^ 0x5052u;
                if ((!pending && !c->base_failed) || ph == s->want_hash) continue;
                if (!s->proxy) s->proxy = kly_char_proxy_create();
                if (!s->key) {
                    uint64_t guid = kly_entity_guid(rt->ecs, e);
                    s->key = guid ? guid : kly_hash_u64(e);
                }
                s->proxy_bake = kly_char_proxy_update(s->proxy, &ch[i], &g);
                s->mesh = kly_char_bake_anim_mesh(s->proxy_bake, "character", lib_id(s, "char.mesh"));
                s->skel = kly_char_bake_skeleton(s->proxy_bake);
                s->dirty = KLY_CHAR_DIRTY_MATERIALS;
                s->rest = KLY_CHAR_REST_IDENTITY;
                s->want_hash = ph;
                s->busy = s->ready = true;
                continue;
            }
            s->proxy_bake = NULL;
            rt_session_mark_char_base(rt);
            /* anatomy targets once a body uses chest form or detail, the
             * young ages' once a body is younger than the core's corners */
            if (kly_char_is_adult(&ch[i]) && (ch[i].anatomy.chest_size > 0 || kly_char_nudity_allowed(&ch[i], &g))) need_anatomy(rt, c);
            if (g.young_ages && ch[i].shape.age < 11.0f) need_extra(rt, c, 2);
            /* a refinement in flight goes (the update drops the baker's) */
            refine_drop(rt, s);
            /* a character's first bake (spawned, loaded, after its
             * stand-in) is a full one: its morph targets made and its
             * bend correctives fitted, not left to a refinement */
            if (!s->baker) opt.interactive = false;
            if (!s->baker) {
                s->baker = kly_char_baker_create(c->base);
                kly_char_baker_set_jobs(s->baker, rt->jobs);
                kly_char_baker_set_library(s->baker, char_library(c));
                uint64_t guid = kly_entity_guid(rt->ecs, e);
                s->key = guid ? guid : kly_hash_u64(e);
                s->rest = 0xff; /* after a stand-in: build the skeleton and mesh */
            }
            kly_char_copy(&s->want, &ch[i]);
            s->opt = opt;
            s->want_hash = h;
            s->busy = true;
            s->ready = false;
            if (rt->jobs) kly_job_submit(rt->jobs, bake_job, s, KLY_JOB_NORMAL, &c->counter);
            else bake_job(s);
        }
    }
    /* characters that went away (their bakes finished first) */
    bool busy = false;
    kly_vec_foreach(RtCharSlot *, sp, &c->slots) busy = busy || (!(*sp)->seen && (*sp)->busy);
    if (busy && rt->jobs) kly_job_wait(rt->jobs, &c->counter);
    uint32_t n = 0;
    for (uint32_t i = 0; i < c->slots.len; ++i) {
        RtCharSlot *s = c->slots.data[i];
        if (s->seen) c->slots.data[n++] = s;
        else {
            rt_anim_set_materials(rt, lib_id(s, "char.mesh"), NULL, 0, NULL, 0);
            slot_free(rt, s);
        }
    }
    c->slots.len = n;
}

/* ---- lifetime ---- */

RtChar *rt_char_create(KlyRuntime *rt) {
    RtChar *c = KLY_NEW(RtChar);
    c->rt = rt;
    kly_char_register(rt->ecs);
    kly_char_materials_register(rt->ecs);
    kly_char_contacts_register(rt->ecs);
    c->q_char = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyCharacter), KLY_ACCESS_READ, KLY_OPER_AND } } });
    c->q_asset = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyCharacterAsset), KLY_ACCESS_WRITE, KLY_OPER_AND } } });
    if (rt->save)
        kly_save_register_chunk(rt->save, &(KlySaveChunkDesc){ .id = RT_CHUNK_CHARACTERS, .name = "characters", .write = chars_write,
                                                               .read = chars_read, .clear = chars_clear, .user = c });
    return c;
}

void rt_char_destroy(KlyRuntime *rt, RtChar *c) {
    if (!c) return;
    if (rt->jobs) kly_job_wait(rt->jobs, &c->counter);
    if (c->loading) kly_job_wait(rt->jobs, &c->gen_counter);
    kly_vec_foreach(RtCharSlot *, sp, &c->slots) refine_mesh_wait(rt, *sp);
    kly_char_base_free(c->loaded_base);
    kly_vec_foreach(RtCharSlot *, sp, &c->slots) slot_free(rt, *sp);
    kly_vec_free(&c->slots);
    kly_query_free(rt->ecs, c->q_char);
    kly_query_free(rt->ecs, c->q_asset);
    kly_char_base_free(c->base);
    kly_char_library_close(c->lib);
    kly_map_free(&c->recooked);
    loaded_clear(c);
    kly_vec_free(&c->loaded);
    kly_free(c);
}

void rt_char_asset_cooked(KlyRuntime *rt, uint64_t guid) {
    if (rt->char_bakes) kly_map_set(&rt->char_bakes->recooked, guid, 1);
}

/* ---- public ---- */

const KlyCharBase *kly_runtime_char_base(KlyRuntime *rt) { return rt->char_bakes ? load_base(rt, rt->char_bakes) : NULL; }

const KlyCharLibrary *kly_runtime_char_library(KlyRuntime *rt) {
    return kly_runtime_char_base(rt) ? char_library(rt->char_bakes) : NULL;
}

bool kly_runtime_char_set_expression(KlyRuntime *rt, KlyEntity e, const char *name, float weight) {
    KlyAnim *anim = kly_runtime_anim(rt);
    if (!anim || !name || kly_char_expression_find(name) < 0 || !e || !kly_entity_alive(rt->ecs, e) ||
        !kly_get(rt->ecs, e, KlyCharacter))
        return false;
    if (!isnan(weight)) weight = weight < 0.0f ? 0.0f : weight > 1.0f ? 1.0f : weight;
    return kly_anim_set_morph(anim, e, name, weight);
}

bool kly_runtime_char_gates(const KlyRuntime *rt, KlyCharGates *out) {
    gates_of(rt, out);
    return true;
}

const KlyCharBake *kly_runtime_char_bake(const KlyRuntime *rt, KlyEntity e) {
    RtCharSlot *s = rt->char_bakes ? slot_of(rt->char_bakes, e, false) : NULL;
    if (!s || !s->applied_hash || s->busy) return NULL;
    return s->proxy_bake ? s->proxy_bake : s->baker ? kly_char_baker_result(s->baker) : NULL; /* a stand-in until the base is in */
}

KlyRuntimeCharStats kly_runtime_char_stats(const KlyRuntime *rt) {
    KlyRuntimeCharStats st = { 0 };
    if (!rt->char_bakes) return st;
    st.characters = rt->char_bakes->slots.len;
    st.bakes = rt->char_bakes->bakes;
    st.refined = rt->char_bakes->refined;
    st.in_place = rt->char_bakes->in_place;
    st.creases = rt->char_bakes->creases;
    st.texture_uploads = rt->char_bakes->uploads;
    st.base_loaded = rt->char_bakes->base != NULL;
    st.base_loading = rt->char_bakes->loading;
    kly_vec_foreach(RtCharSlot *, sp, &rt->char_bakes->slots) {
        st.stand_ins += (*sp)->proxy_bake != NULL;
        st.refining += (*sp)->refine != RT_REFINE_NONE || ((*sp)->baker && !(*sp)->busy && kly_char_baker_pending((*sp)->baker));
    }
    return st;
}
