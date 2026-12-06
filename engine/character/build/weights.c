/* Skin weights of the MakeHuman base on our skeleton: MakeHuman's bones
 * summed onto J_* (mh_bones.inc), the twist split, the four largest
 * influences, normalised and exactly mirrored. */
#include "mh_build.h"

#include <stdio.h>
#include <string.h>

typedef struct BoneDef {
    const char *name;
    int8_t joint, group;
    bool left;
} BoneDef;

static const BoneDef g_bones[] = {
#define MHB(n, j, g) { n, j, g, false },
#define MHB_L(n, j, g) { n, j, g, true },
#include "mh_bones.inc"
#undef MHB
#undef MHB_L
};

static int group_mirror(int g) {
    if (g >= G_ARM_L && g <= G_PINKY_L) return g + (G_ARM_R - G_ARM_L);
    if (g == G_LEG_L || g == G_FOOT_L) return g + (G_LEG_R - G_LEG_L);
    if (g == G_EAR_L) return G_EAR_R;
    return g;
}

bool mh_bone_map(const char *name, int *joint, int *group) {
    size_t n = strlen(name);
    bool l = n > 2 && strcmp(name + n - 2, ".L") == 0, r = n > 2 && strcmp(name + n - 2, ".R") == 0;
    size_t base = l || r ? n - 2 : n;
    for (size_t i = 0; i < sizeof g_bones / sizeof g_bones[0]; ++i) {
        const BoneDef *b = &g_bones[i];
        if (b->left != (l || r) || strlen(b->name) != base || memcmp(b->name, name, base) != 0) continue;
        *joint = r ? char_joint_mirror(b->joint) : b->joint;
        *group = r ? group_mirror(b->group) : b->group;
        return true;
    }
    return false;
}

uint64_t mh_bones_table_hash(uint64_t h) {
    KlyStrBuf s = { 0 };
    for (size_t i = 0; i < sizeof g_bones / sizeof g_bones[0]; ++i)
        kly_sb_appendf(&s, "%s %d %d %d\n", g_bones[i].name, g_bones[i].joint, g_bones[i].group, g_bones[i].left);
    h = kly_hash_bytes(s.data, s.len, h);
    kly_sb_free(&s);
    return h;
}

/* The twist bones take a share of their limb bone's weight by the
 * vertex's place along it (as the procedural template's weights did):
 * the forearm's whole weight goes to its two twist bones, the wrist's
 * (the hand's twist) growing from the elbow to the wrist and the elbow's
 * (the forearm's own twist against the upper arm undone) the rest, so
 * pronation keyed on either the hand or the forearm spreads along the
 * forearm; the upper arm's and the thigh's grow from the far end to the
 * top (each twist bone turns by its limb's whole twist, so the twist
 * spreads evenly along the limb). */
void mh_twist_split(float *w, KlyVec3 p, const KlyVec3 *joint, const KlyVec3 *tail) {
    static const int8_t limb[6] = { J_ARM_L, J_FOREARM_L, J_UPLEG_L, J_ARM_R, J_FOREARM_R, J_UPLEG_R };
    static const int8_t twist[6] = { J_ARM_TWIST_L, J_FOREARM_TWIST_L, J_UPLEG_TWIST_L,
                                     J_ARM_TWIST_R, J_FOREARM_TWIST_R, J_UPLEG_TWIST_R };
    for (int k = 0; k < 6; ++k) {
        int j = limb[k];
        if (w[j] <= 0) continue;
        KlyVec3 a = joint[j], ab = kly_v3_sub(tail[j], a);
        float l2 = kly_v3_len2(ab);
        float t = cm_saturate(kly_v3_dot(kly_v3_sub(p, a), ab) / (l2 > 1e-9f ? l2 : 1e-9f));
        if (j == J_FOREARM_L || j == J_FOREARM_R) {
            int elbow = j == J_FOREARM_L ? J_ELBOW_TWIST_L : J_ELBOW_TWIST_R;
            w[twist[k]] += w[j] * t;
            w[elbow] += w[j] * (1.0f - t);
            w[j] = 0;
            continue;
        }
        float share = 1.0f - t;
        w[twist[k]] += w[j] * share;
        w[j] *= 1.0f - share;
    }
}

/* The four largest (ties: the lower joint first); on a mid-plane vertex a
 * sided joint comes with its mirror or not at all, so the set is its own
 * mirror image. */
static void top4(const float *w, bool mid, uint16_t *sj, float *sw) {
    int top[4] = { 0, 0, 0, 0 };
    float tw[4] = { 0, 0, 0, 0 };
    int n = 0;
    bool used[J_COUNT] = { false };
    while (n < 4) {
        int best = -1;
        for (int j = 0; j < J_COUNT; ++j)
            if (!used[j] && w[j] > 0 && (best < 0 || w[j] > w[best])) best = j;
        if (best < 0) break;
        int m = char_joint_mirror(best);
        used[best] = true;
        if (mid && m != best) {
            used[m] = true;
            if (n + 2 > 4) continue;
            top[n] = best, tw[n++] = w[best];
            if (w[m] > 0) top[n] = m, tw[n++] = w[m];
            continue;
        }
        top[n] = best, tw[n++] = w[best];
    }
    float s = 0;
    for (int k = 0; k < n; ++k) {
        if (tw[k] < 0.01f) tw[k] = 0;
        s += tw[k];
    }
    for (int k = 0; k < 4; ++k) {
        bool on = k < n && tw[k] > 0 && s > 0;
        sj[k] = (uint16_t)(on ? top[k] : 0);
        sw[k] = on ? tw[k] / s : 0.0f;
    }
    if (!(s > 0)) sj[0] = J_HIPS, sw[0] = 1.0f;
    /* sorted by weight (the mirror pairs of a mid-plane vertex are equal) */
    for (int a = 1; a < 4; ++a)
        for (int b = a; b > 0 && sw[b] > sw[b - 1]; --b) {
            float t = sw[b];
            sw[b] = sw[b - 1], sw[b - 1] = t;
            uint16_t u = sj[b];
            sj[b] = sj[b - 1], sj[b - 1] = u;
        }
}

void mh_weights_finish(uint32_t n, const KlyVec3 *pos, const uint32_t *mirror, const KlyVec3 *joint, const KlyVec3 *tail,
                       float *W, uint16_t (*sj)[4], float (*sw)[4]) {
    for (uint32_t v = 0; v < n; ++v) {
        float *w = &W[(size_t)v * J_COUNT];
        bool mid = mirror[v] == v;
        if (mid) {
            /* a mid-plane vertex: each side's share the mean of both */
            for (int j = 0; j < J_COUNT; ++j) {
                int m = char_joint_mirror(j);
                if (m > j) {
                    float a = 0.5f * (w[j] + w[m]);
                    w[j] = a, w[m] = a;
                }
            }
        }
        mh_twist_split(w, pos[v], joint, tail);
        top4(w, mid, sj[v], sw[v]);
    }
    /* exact mirror symmetry: the left side's weights copied */
    for (uint32_t v = 0; v < n; ++v) {
        uint32_t m = mirror[v];
        if (m == v || pos[v].x <= 0) continue;
        for (int k = 0; k < 4; ++k) {
            sj[m][k] = (uint16_t)char_joint_mirror(sj[v][k]);
            sw[m][k] = sw[v][k];
        }
    }
}
