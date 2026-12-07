/* Drivers: the expression compiler and evaluator, driver variables over
 * poses, and rig setups (constraints + drivers) in KDL (see anim_pose.h). */
#include "anim_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- expressions ---- */

enum {
    OP_CONST, OP_VAR, OP_NEG, OP_NOT, OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_POW,
    OP_LT, OP_LE, OP_GT, OP_GE, OP_EQ, OP_NE, OP_AND, OP_OR, OP_SELECT, OP_CALL,
};

enum {
    F_SIN, F_COS, F_TAN, F_ASIN, F_ACOS, F_ATAN, F_ATAN2, F_SQRT, F_ABS, F_MIN, F_MAX, F_POW, F_EXP, F_LOG,
    F_FLOOR, F_CEIL, F_ROUND, F_CLAMP, F_LERP, F_SIGN, F_FMOD, F_RADIANS, F_DEGREES, F_COUNT,
};

static const struct { const char *name; uint8_t argc; } funcs[F_COUNT] = {
    { "sin", 1 },   { "cos", 1 },   { "tan", 1 },   { "asin", 1 },  { "acos", 1 },  { "atan", 1 },
    { "atan2", 2 }, { "sqrt", 1 },  { "abs", 1 },   { "min", 2 },   { "max", 2 },   { "pow", 2 },
    { "exp", 1 },   { "log", 1 },   { "floor", 1 }, { "ceil", 1 },  { "round", 1 }, { "clamp", 3 },
    { "lerp", 3 },  { "sign", 1 },  { "fmod", 2 },  { "radians", 1 }, { "degrees", 1 },
};

#define EXPR_STACK 32u

typedef struct Parser {
    const char *s;
    const char *const *vars;
    uint32_t var_count;
    KlyExpr *e;
    int depth, max_depth;
    bool failed;
    KlyStrBuf *err;
    uint32_t nest;
} Parser;

static void perr(Parser *p, const char *msg) {
    if (!p->failed && p->err) kly_sb_appendf(p->err, "expression: %s near \"%.12s\"", msg, p->s);
    p->failed = true;
}

static void skip_ws(Parser *p) {
    while (*p->s == ' ' || *p->s == '\t' || *p->s == '\n' || *p->s == '\r') p->s++;
}

static void emit(Parser *p, uint8_t op, int stack_delta) {
    if (p->e->code_len + 1 > KLY_EXPR_MAX_CODE) {
        perr(p, "too long");
        return;
    }
    p->e->code[p->e->code_len++] = op;
    p->depth += stack_delta;
    if (p->depth > p->max_depth) p->max_depth = p->depth;
    if (p->max_depth > (int)EXPR_STACK) perr(p, "too deeply nested");
}

static void emit_arg(Parser *p, uint8_t a) {
    if (p->e->code_len + 1 > KLY_EXPR_MAX_CODE) {
        perr(p, "too long");
        return;
    }
    p->e->code[p->e->code_len++] = a;
}

static bool accept(Parser *p, const char *tok) {
    skip_ws(p);
    size_t n = strlen(tok);
    if (strncmp(p->s, tok, n) != 0) return false;
    /* keywords must end at a word boundary */
    if ((tok[0] >= 'a' && tok[0] <= 'z') && ((p->s[n] >= 'a' && p->s[n] <= 'z') || (p->s[n] >= '0' && p->s[n] <= '9') ||
                                              p->s[n] == '_' || (p->s[n] >= 'A' && p->s[n] <= 'Z')))
        return false;
    /* don't split operators: "*" must not match "**", "<" not "<=" */
    if ((n == 1 && tok[0] == '*' && p->s[1] == '*') || (n == 1 && (tok[0] == '<' || tok[0] == '>') && p->s[1] == '='))
        return false;
    p->s += n;
    return true;
}

static void parse_ternary(Parser *p);

static bool is_ident_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool is_ident(char c) { return is_ident_start(c) || (c >= '0' && c <= '9'); }

static void push_const(Parser *p, double v) {
    if (p->e->const_count >= KLY_EXPR_MAX_CONSTS) {
        perr(p, "too many constants");
        return;
    }
    p->e->consts[p->e->const_count] = v;
    emit(p, OP_CONST, 1);
    emit_arg(p, (uint8_t)p->e->const_count++);
}

static void parse_primary(Parser *p) {
    skip_ws(p);
    if (p->failed) return;
    if (++p->nest > 64) {
        perr(p, "too deeply nested");
        return;
    }
    char c = *p->s;
    if ((c >= '0' && c <= '9') || c == '.') {
        char *end;
        double v = strtod(p->s, &end);
        if (end == p->s || !isfinite(v)) {
            perr(p, "bad number");
            return;
        }
        p->s = end;
        push_const(p, v);
    } else if (is_ident_start(c)) {
        const char *st = p->s;
        while (is_ident(*p->s)) p->s++;
        size_t n = (size_t)(p->s - st);
        char name[64];
        if (n >= sizeof name) {
            perr(p, "name too long");
            return;
        }
        memcpy(name, st, n);
        name[n] = 0;
        skip_ws(p);
        if (*p->s == '(') {
            p->s++;
            uint32_t f = 0;
            while (f < F_COUNT && strcmp(funcs[f].name, name) != 0) f++;
            if (f == F_COUNT) {
                perr(p, "unknown function");
                return;
            }
            uint32_t argc = 0;
            skip_ws(p);
            if (*p->s != ')') {
                do {
                    parse_ternary(p);
                    argc++;
                } while (!p->failed && accept(p, ","));
            }
            if (!accept(p, ")")) {
                perr(p, "expected )");
                return;
            }
            if (argc != funcs[f].argc) {
                perr(p, "wrong number of arguments");
                return;
            }
            emit(p, OP_CALL, 1 - (int)argc);
            emit_arg(p, (uint8_t)f);
        } else if (strcmp(name, "pi") == 0) {
            push_const(p, 3.14159265358979323846);
        } else if (strcmp(name, "e") == 0) {
            push_const(p, 2.71828182845904523536);
        } else if (strcmp(name, "True") == 0 || strcmp(name, "true") == 0) {
            push_const(p, 1.0);
        } else if (strcmp(name, "False") == 0 || strcmp(name, "false") == 0) {
            push_const(p, 0.0);
        } else {
            uint32_t v = 0;
            while (v < p->var_count && strcmp(p->vars[v], name) != 0) v++;
            if (v == p->var_count) {
                perr(p, "unknown variable");
                return;
            }
            emit(p, OP_VAR, 1);
            emit_arg(p, (uint8_t)v);
        }
    } else if (c == '(') {
        p->s++;
        parse_ternary(p);
        if (!accept(p, ")")) perr(p, "expected )");
    } else {
        perr(p, "unexpected character");
    }
    p->nest--;
}

static void parse_unary(Parser *p);

static void parse_power(Parser *p) {
    parse_primary(p);
    if (accept(p, "**")) {
        parse_unary(p);
        emit(p, OP_POW, -1);
    }
}

static void parse_unary(Parser *p) {
    if (p->failed) return;
    if (++p->nest > 64) {
        perr(p, "too deeply nested");
        return;
    }
    if (accept(p, "-")) {
        parse_unary(p);
        emit(p, OP_NEG, 0);
    } else if (accept(p, "+")) {
        parse_unary(p);
    } else {
        parse_power(p);
    }
    p->nest--;
}

static void parse_mul(Parser *p) {
    parse_unary(p);
    while (!p->failed) {
        if (accept(p, "*")) parse_unary(p), emit(p, OP_MUL, -1);
        else if (accept(p, "/")) parse_unary(p), emit(p, OP_DIV, -1);
        else if (accept(p, "%")) parse_unary(p), emit(p, OP_MOD, -1);
        else break;
    }
}

static void parse_add(Parser *p) {
    parse_mul(p);
    while (!p->failed) {
        if (accept(p, "+")) parse_mul(p), emit(p, OP_ADD, -1);
        else if (accept(p, "-")) parse_mul(p), emit(p, OP_SUB, -1);
        else break;
    }
}

static void parse_cmp(Parser *p) {
    parse_add(p);
    while (!p->failed) {
        if (accept(p, "<=")) parse_add(p), emit(p, OP_LE, -1);
        else if (accept(p, ">=")) parse_add(p), emit(p, OP_GE, -1);
        else if (accept(p, "==")) parse_add(p), emit(p, OP_EQ, -1);
        else if (accept(p, "!=")) parse_add(p), emit(p, OP_NE, -1);
        else if (accept(p, "<")) parse_add(p), emit(p, OP_LT, -1);
        else if (accept(p, ">")) parse_add(p), emit(p, OP_GT, -1);
        else break;
    }
}

static void parse_not(Parser *p) {
    if (accept(p, "not")) {
        parse_not(p);
        emit(p, OP_NOT, 0);
    } else {
        parse_cmp(p);
    }
}

static void parse_and(Parser *p) {
    parse_not(p);
    while (!p->failed && accept(p, "and")) parse_not(p), emit(p, OP_AND, -1);
}

static void parse_or(Parser *p) {
    parse_and(p);
    while (!p->failed && accept(p, "or")) parse_and(p), emit(p, OP_OR, -1);
}

static void parse_ternary(Parser *p) {
    if (p->failed) return;
    if (++p->nest > 64) {
        perr(p, "too deeply nested");
        return;
    }
    parse_or(p);
    if (accept(p, "if")) {
        parse_or(p);
        if (!accept(p, "else")) {
            perr(p, "expected else");
            return;
        }
        parse_ternary(p);
        emit(p, OP_SELECT, -2);
    }
    p->nest--;
}

bool kly_expr_compile(const char *src, const char *const *var_names, uint32_t var_count, KlyExpr *out, KlyStrBuf *err) {
    memset(out, 0, sizeof *out);
    if (var_count > KLY_EXPR_MAX_VARS) {
        if (err) kly_sb_append_c(err, "expression: too many variables");
        return false;
    }
    Parser p = { src ? src : "", var_names, var_count, out, 0, 0, false, err, 0 };
    parse_ternary(&p);
    skip_ws(&p);
    if (!p.failed && *p.s) perr(&p, "unexpected trailing text");
    if (!p.failed && out->code_len == 0) perr(&p, "empty");
    if (p.failed) {
        memset(out, 0, sizeof *out);
        return false;
    }
    out->var_count = var_count;
    out->max_stack = (uint32_t)p.max_depth;
    return true;
}

static double call(uint32_t f, const double *a) {
    switch (f) {
    case F_SIN: return kly_dsin(a[0]);
    case F_COS: return kly_dcos(a[0]);
    case F_TAN: return kly_dtan(a[0]);
    case F_ASIN: return kly_dasin(a[0] < -1 ? -1 : a[0] > 1 ? 1 : a[0]);
    case F_ACOS: return kly_dacos(a[0] < -1 ? -1 : a[0] > 1 ? 1 : a[0]);
    case F_ATAN: return kly_datan(a[0]);
    case F_ATAN2: return kly_datan2(a[0], a[1]);
    case F_SQRT: return a[0] > 0 ? sqrt(a[0]) : 0.0;
    case F_ABS: return fabs(a[0]);
    case F_MIN: return a[0] < a[1] ? a[0] : a[1];
    case F_MAX: return a[0] > a[1] ? a[0] : a[1];
    case F_POW: return kly_dpow(a[0], a[1]);
    case F_EXP: return kly_dexp(a[0]);
    case F_LOG: return a[0] > 0 ? kly_dlog(a[0]) : 0.0;
    case F_FLOOR: return floor(a[0]);
    case F_CEIL: return ceil(a[0]);
    case F_ROUND: return floor(a[0] + 0.5);
    case F_CLAMP: return a[0] < a[1] ? a[1] : a[0] > a[2] ? a[2] : a[0];
    case F_LERP: return a[0] + (a[1] - a[0]) * a[2];
    case F_SIGN: return a[0] > 0 ? 1.0 : a[0] < 0 ? -1.0 : 0.0;
    case F_FMOD: return a[1] != 0 ? fmod(a[0], a[1]) : 0.0;
    case F_RADIANS: return a[0] * (3.14159265358979323846 / 180.0);
    case F_DEGREES: return a[0] * (180.0 / 3.14159265358979323846);
    default: return 0.0;
    }
}

double kly_expr_eval(const KlyExpr *e, const double *vars) {
    double st[EXPR_STACK + 4];
    int sp = 0;
    for (uint32_t pc = 0; pc < e->code_len;) {
        uint8_t op = e->code[pc++];
        switch (op) {
        case OP_CONST: st[sp++] = e->consts[e->code[pc++]]; break;
        case OP_VAR: st[sp++] = vars ? vars[e->code[pc++]] : (pc++, 0.0); break;
        case OP_NEG: st[sp - 1] = -st[sp - 1]; break;
        case OP_NOT: st[sp - 1] = st[sp - 1] == 0.0 ? 1.0 : 0.0; break;
        case OP_CALL: {
            uint32_t f = e->code[pc++];
            int argc = funcs[f].argc;
            sp -= argc;
            st[sp] = call(f, &st[sp]);
            sp++;
            break;
        }
        case OP_SELECT: { /* a cond b -> cond ? a : b */
            double b = st[--sp], c = st[--sp], a = st[--sp];
            st[sp++] = c != 0.0 ? a : b;
            break;
        }
        default: {
            double b = st[--sp], a = st[--sp], r;
            switch (op) {
            case OP_ADD: r = a + b; break;
            case OP_SUB: r = a - b; break;
            case OP_MUL: r = a * b; break;
            case OP_DIV: r = b != 0.0 ? a / b : 0.0; break;
            case OP_MOD: r = b != 0.0 ? a - b * floor(a / b) : 0.0; break; /* Python's sign rule */
            case OP_POW: r = kly_dpow(a, b); break;
            case OP_LT: r = a < b; break;
            case OP_LE: r = a <= b; break;
            case OP_GT: r = a > b; break;
            case OP_GE: r = a >= b; break;
            case OP_EQ: r = a == b; break;
            case OP_NE: r = a != b; break;
            case OP_AND: r = (a != 0.0 && b != 0.0); break;
            default: r = (a != 0.0 || b != 0.0); break;
            }
            st[sp++] = r;
            break;
        }
        }
    }
    return sp > 0 ? st[sp - 1] : 0.0;
}

/* ---- drivers ---- */

void kly_driver_init(KlyDriver *d, const char *path, uint32_t index, const char *expression) {
    memset(d, 0, sizeof *d);
    d->path = kly_strdup(path ? path : "");
    d->index = index;
    d->expression = kly_strdup(expression ? expression : "0");
}

void kly_driver_add_var(KlyDriver *d, const char *name, KlyDriverVarType type, const char *path0, const char *path1,
                        uint32_t index, uint32_t channel) {
    KlyDriverVar v = { 0 };
    v.name = kly_strdup(name ? name : "");
    v.type = type;
    v.path[0] = kly_strdup(path0 ? path0 : "");
    v.path[1] = kly_strdup(path1 ? path1 : "");
    v.index = index;
    v.channel = channel;
    kly_vec_push(&d->vars, v);
    d->valid = false;
}

bool kly_driver_compile(KlyDriver *d, KlyStrBuf *err) {
    const char *names[KLY_EXPR_MAX_VARS];
    if (d->vars.len > KLY_EXPR_MAX_VARS) {
        if (err) kly_sb_append_c(err, "driver: too many variables");
        return d->valid = false;
    }
    for (uint32_t i = 0; i < d->vars.len; i++) names[i] = d->vars.data[i].name;
    d->valid = kly_expr_compile(d->expression, names, d->vars.len, &d->expr, err);
    return d->valid;
}

void kly_driver_free(KlyDriver *d) {
    kly_free(d->path);
    kly_free(d->expression);
    kly_vec_foreach(KlyDriverVar, v, &d->vars) {
        kly_free(v->name);
        kly_free(v->path[0]);
        kly_free(v->path[1]);
    }
    kly_vec_free(&d->vars);
    memset(d, 0, sizeof *d);
}

static int32_t var_bone(const KlyRig *rig, const char *path) {
    if (strncmp(path, "bone:", 5) != 0) return -1;
    return kly_skeleton_find(kly_rig_skeleton(rig), path + 5);
}

static double transform_channel(KlyTransform t, uint32_t ch) {
    if (ch <= KLY_TC_LOC_Z) return (&t.pos.x)[ch];
    if (ch <= KLY_TC_ROT_Z) {
        KlyVec3 e = kly_quat_to_euler(t.rot, KLY_ROT_XYZ);
        return (&e.x)[ch - KLY_TC_ROT_X];
    }
    return (&t.scale.x)[ch - KLY_TC_SCALE_X];
}

bool kly_driver_eval_pose(const KlyDriver *d, KlyRig *rig, const KlyPose *pose, const KlyMat4 *model, double *out) {
    return kly_driver_eval(d, rig, pose, model, NULL, out);
}

/* An endpoint of a distance / rotation-difference variable: a bone's model
 * matrix, or an entity's transform the caller resolved. */
static bool var_endpoint(KlyRig *rig, const KlyPose *pose, const KlyMat4 *model, const KlyDriverVar *v,
                         const KlyDriverInput *in, int k, KlyMat4 *out) {
    int32_t b = var_bone(rig, v->path[k]);
    if (b >= 0) {
        if (!model || (uint32_t)b >= pose->bone_count) return false;
        *out = model[b];
        return true;
    }
    if (in && in->has_xf[k]) {
        *out = in->xf[k];
        return true;
    }
    return false;
}

bool kly_driver_eval(const KlyDriver *d, KlyRig *rig, const KlyPose *pose, const KlyMat4 *model,
                     const KlyDriverInput *inputs, double *out) {
    if (!d->valid) return false;
    double vals[KLY_EXPR_MAX_VARS];
    for (uint32_t i = 0; i < d->vars.len; i++) {
        const KlyDriverVar *v = &d->vars.data[i];
        const KlyDriverInput *in = inputs ? &inputs[i] : NULL;
        switch (v->type) {
        case KLY_DVAR_SINGLE: {
            /* an entity input, unless the pose animated that property this tick */
            float f;
            if (in && in->has_value) vals[i] = anim_pose_read_written(rig, pose, v->path[0], v->index, &f) ? f : in->value;
            else if (kly_pose_read_channel(rig, pose, v->path[0], v->index, &f)) vals[i] = f;
            else return false;
            break;
        }
        case KLY_DVAR_TRANSFORM: {
            int32_t b = var_bone(rig, v->path[0]);
            if (b < 0) {
                if (!in || !in->has_value) return false;
                vals[i] = in->value;
                break;
            }
            if ((uint32_t)b >= pose->bone_count) return false;
            KlyTransform t = v->space == KLY_SPACE_LOCAL || !model   ? pose->local[b]
                             : v->space == KLY_SPACE_REST_LOCAL        ? kly_bone_local_to_channel(kly_rig_skeleton(rig), (uint32_t)b, pose->local[b])
                                                                       : kly_transform_from_mat4(model[b]);
            vals[i] = transform_channel(t, v->channel);
            break;
        }
        case KLY_DVAR_ROTATION_DIFF:
        case KLY_DVAR_DISTANCE: {
            KlyMat4 ma, mb;
            if (!var_endpoint(rig, pose, model, v, in, 0, &ma) || !var_endpoint(rig, pose, model, v, in, 1, &mb)) return false;
            if (v->type == KLY_DVAR_DISTANCE) {
                vals[i] = kly_v3_dist(kly_v3(ma.m[12], ma.m[13], ma.m[14]), kly_v3(mb.m[12], mb.m[13], mb.m[14]));
            } else {
                KlyQuat qa = kly_quat_from_mat4(ma), qb = kly_quat_from_mat4(mb);
                float dot = fabsf(kly_quat_dot(qa, qb));
                vals[i] = 2.0 * kly_dacos(dot > 1 ? 1 : dot);
            }
            break;
        }
        default: return false;
        }
    }
    *out = kly_expr_eval(&d->expr, vals);
    return true;
}

/* ---- rig setups ---- */

void kly_rig_setup_init(KlyRigSetup *s) { memset(s, 0, sizeof *s); }

void kly_rig_setup_free(KlyRigSetup *s) {
    kly_vec_free(&s->constraints);
    kly_vec_foreach(KlyDriver, d, &s->drivers) kly_driver_free(d);
    kly_vec_free(&s->drivers);
    kly_vec_foreach(char *, t, &s->targets) kly_free(*t);
    kly_vec_free(&s->targets);
    kly_vec_free(&s->splines);
    memset(s, 0, sizeof *s);
}

static const char *const axis_names[6] = { "x", "y", "z", "-x", "-y", "-z" };
static const char *const solver_names[4] = { "auto", "two-bone", "ccd", "fabrik" };
static const char *const dist_names[3] = { "inside", "outside", "surface" };
static const char *const vol_names[4] = { "xz", "x", "z", "none" };
static const char *const dvar_names[4] = { "single", "transform", "rotation-diff", "distance" };
static const char *const tc_names[9] = { "loc_x", "loc_y", "loc_z", "rot_x", "rot_y", "rot_z", "scale_x", "scale_y", "scale_z" };
static const char *const space_names[KLY_SPACE_COUNT] = { "world", "local", "pose", "custom", "rest_local" };

/* Child node holding a target's fixed point: point / pole_point / <key>_point. */
static void point_key(const char *key, char *out, size_t cap) {
    if (strcmp(key, "target") == 0) snprintf(out, cap, "point");
    else snprintf(out, cap, "%s_point", key);
}

static bool find_name(const char *s, const char *const *names, uint32_t n, uint32_t *out) {
    for (uint32_t i = 0; s && i < n; i++)
        if (strcmp(s, names[i]) == 0) {
            *out = i;
            return true;
        }
    return false;
}

static float pf(const KlyKdlNode *n, const char *k, float d) {
    const KlyKdlValue *v = kly_kdl_get_prop(n, k);
    if (!v || !kly_kdl_is_number(v) || !isfinite(kly_kdl_as_float(v, 0))) return d;
    return (float)kly_kdl_as_float(v, d);
}

static bool read_target(const KlyKdlNode *n, const char *key, const KlySkeleton *skel, KlyConTarget *t, KlyStrBuf *err) {
    *t = (KlyConTarget){ -1, -1, 0.0f, { 0, 0, 0 }, false };
    const char *s = kly_kdl_as_str(kly_kdl_get_prop(n, key), NULL);
    char ht_key[32];
    snprintf(ht_key, sizeof ht_key, "%s_head_tail", key);
    t->head_tail = pf(n, ht_key, 0.0f);
    if (!s) {
        char pk[48];
        point_key(key, pk, sizeof pk);
        const KlyKdlNode *pt = kly_kdl_child(n, pk);
        if (pt && pt->arg_count == 3) {
            for (uint32_t i = 0; i < 3; i++) (&t->point.x)[i] = (float)kly_kdl_as_float(kly_kdl_get_arg(pt, i), 0);
            t->valid = isfinite(t->point.x) && isfinite(t->point.y) && isfinite(t->point.z);
        }
        return true;
    }
    if (strncmp(s, "bone:", 5) == 0) {
        t->bone = kly_skeleton_find(skel, s + 5);
        if (t->bone < 0) {
            if (err) kly_sb_appendf(err, "line %u: unknown bone %s", n->line, s + 5);
            return false;
        }
    } else if (strncmp(s, "target:", 7) == 0) {
        char *end;
        long v = strtol(s + 7, &end, 10);
        if (end == s + 7 || v < 0 || v > 4096) {
            if (err) kly_sb_appendf(err, "line %u: bad target %s", n->line, s);
            return false;
        }
        t->external = (int32_t)v;
    } else {
        if (err) kly_sb_appendf(err, "line %u: target must be bone:<name> or target:<index>", n->line);
        return false;
    }
    t->valid = true;
    return true;
}

static void write_target(KlyKdlDoc *d, KlyKdlNode *n, const char *key, const KlySkeleton *skel, const KlyConTarget *t) {
    char buf[300];
    if (t->bone >= 0) {
        snprintf(buf, sizeof buf, "bone:%s", kly_skeleton_bone(skel, (uint32_t)t->bone)->name);
        kly_kdl_prop(d, n, key, kly_kdl_str(d, buf));
    } else if (t->external >= 0) {
        snprintf(buf, sizeof buf, "target:%d", t->external);
        kly_kdl_prop(d, n, key, kly_kdl_str(d, buf));
    } else if (t->valid) {
        char pk[48];
        point_key(key, pk, sizeof pk);
        KlyKdlNode *pt = kly_kdl_add(d, n, pk);
        for (int i = 0; i < 3; i++) kly_kdl_arg(d, pt, kly_kdl_float((&t->point.x)[i]));
    }
    if (t->head_tail != 0.0f) {
        snprintf(buf, sizeof buf, "%s_head_tail", key);
        kly_kdl_prop(d, n, buf, kly_kdl_float(t->head_tail));
    }
}

static void axes_string(uint32_t flags, uint32_t first_bit, char *out) {
    int n = 0;
    for (int i = 0; i < 3; i++)
        if (flags & (first_bit << i)) out[n++] = (char)('x' + i);
    out[n] = 0;
}

static uint32_t axes_parse(const char *s, uint32_t first_bit) {
    uint32_t f = 0;
    for (; s && *s; s++)
        if (*s >= 'x' && *s <= 'z') f |= first_bit << (*s - 'x');
    return f;
}

static void v3_child(KlyKdlDoc *d, KlyKdlNode *n, const char *name, KlyVec3 v) {
    KlyKdlNode *c = kly_kdl_add(d, n, name);
    kly_kdl_arg(d, c, kly_kdl_float(v.x));
    kly_kdl_arg(d, c, kly_kdl_float(v.y));
    kly_kdl_arg(d, c, kly_kdl_float(v.z));
}

static KlyVec3 v3_read(const KlyKdlNode *n, const char *name, KlyVec3 d) {
    const KlyKdlNode *c = kly_kdl_child(n, name);
    if (!c || c->arg_count != 3) return d;
    KlyVec3 r;
    for (uint32_t i = 0; i < 3; i++) {
        const KlyKdlValue *v = kly_kdl_get_arg(c, i);
        double x = kly_kdl_as_float(v, (&d.x)[i]);
        (&r.x)[i] = isfinite(x) ? (float)x : (&d.x)[i];
    }
    return r;
}

void kly_rig_setup_write_kdl(const KlyRigSetup *s, const KlySkeleton *skel, KlyKdlDoc *d, KlyKdlNode *parent) {
    KlyKdlNode *rn = kly_kdl_add(d, parent, "rig");
    for (uint32_t i = 0; i < s->targets.len; i++)
        kly_kdl_arg(d, kly_kdl_add(d, rn, "target"), kly_kdl_str(d, s->targets.data[i]));
    for (uint32_t i = 0; i < s->splines.len; i++) kly_kdl_arg(d, kly_kdl_add(d, rn, "spline"), kly_kdl_uint(s->splines.data[i]));
    char ax[4];
    for (uint32_t i = 0; i < s->constraints.len; i++) {
        const KlyConstraint *c = &s->constraints.data[i];
        KlyKdlNode *n = kly_kdl_add(d, rn, "constraint");
        kly_kdl_arg(d, n, kly_kdl_str(d, kly_constraint_type_name((KlyConstraintType)c->type)));
        kly_kdl_prop(d, n, "owner", kly_kdl_str(d, kly_skeleton_bone(skel, c->owner)->name));
        if (c->influence != 1.0f) kly_kdl_prop(d, n, "influence", kly_kdl_float(c->influence));
        bool default_space = c->space == (c->type == KLY_CON_LIMIT_ROTATION ? KLY_SPACE_LOCAL : KLY_SPACE_WORLD);
        if (!default_space && c->space < KLY_SPACE_COUNT) kly_kdl_prop(d, n, "space", kly_kdl_str(d, space_names[c->space]));
        if (c->space == KLY_SPACE_CUSTOM) write_target(d, n, "space_target", skel, &c->space_target);
        write_target(d, n, "target", skel, &c->target);
        switch (c->type) {
        case KLY_CON_IK:
            write_target(d, n, "pole", skel, &c->pole);
            kly_kdl_prop(d, n, "chain", kly_kdl_int(c->ik.chain_length));
            kly_kdl_prop(d, n, "iterations", kly_kdl_int(c->ik.iterations));
            kly_kdl_prop(d, n, "solver", kly_kdl_str(d, solver_names[c->ik.solver < 4 ? c->ik.solver : 0]));
            if (c->ik.pole_angle != 0.0f) kly_kdl_prop(d, n, "pole_angle", kly_kdl_float(c->ik.pole_angle));
            if (c->flags & KLY_CON_IK_STRETCH) kly_kdl_prop(d, n, "max_stretch", kly_kdl_float(c->ik.max_stretch));
            if (c->flags & KLY_CON_IK_NO_TAIL) kly_kdl_prop(d, n, "use_tail", kly_kdl_bool(false));
            break;
        case KLY_CON_COPY_LOCATION:
        case KLY_CON_COPY_ROTATION:
        case KLY_CON_COPY_SCALE:
            axes_string(c->flags, KLY_CON_USE_X, ax);
            kly_kdl_prop(d, n, "axes", kly_kdl_str(d, ax));
            axes_string(c->flags, KLY_CON_INVERT_X, ax);
            if (ax[0]) kly_kdl_prop(d, n, "invert", kly_kdl_str(d, ax));
            if (c->flags & KLY_CON_OFFSET) kly_kdl_prop(d, n, "offset", kly_kdl_bool(true));
            break;
        case KLY_CON_LIMIT_ROTATION:
            axes_string(c->flags, KLY_CON_USE_X, ax);
            kly_kdl_prop(d, n, "axes", kly_kdl_str(d, ax));
            v3_child(d, n, "min", c->limit.min);
            v3_child(d, n, "max", c->limit.max);
            break;
        case KLY_CON_LIMIT_LOCATION:
        case KLY_CON_LIMIT_SCALE:
            axes_string(c->flags, KLY_CON_USE_MIN_X, ax);
            kly_kdl_prop(d, n, "use_min", kly_kdl_str(d, ax));
            axes_string(c->flags, KLY_CON_USE_MAX_X, ax);
            kly_kdl_prop(d, n, "use_max", kly_kdl_str(d, ax));
            v3_child(d, n, "min", c->limit.min);
            v3_child(d, n, "max", c->limit.max);
            break;
        case KLY_CON_LIMIT_DISTANCE:
            kly_kdl_prop(d, n, "distance", kly_kdl_float(c->distance.distance));
            kly_kdl_prop(d, n, "mode", kly_kdl_str(d, dist_names[c->distance.mode < 3 ? c->distance.mode : 0]));
            break;
        case KLY_CON_DAMPED_TRACK:
        case KLY_CON_TRACK_TO:
            kly_kdl_prop(d, n, "track", kly_kdl_str(d, axis_names[c->track.track_axis < 6 ? c->track.track_axis : 1]));
            if (c->type == KLY_CON_TRACK_TO) kly_kdl_prop(d, n, "up", kly_kdl_str(d, axis_names[c->track.up_axis < 6 ? c->track.up_axis : 2]));
            break;
        case KLY_CON_STRETCH_TO:
            kly_kdl_prop(d, n, "rest_length", kly_kdl_float(c->stretch.rest_length));
            kly_kdl_prop(d, n, "bulge", kly_kdl_float(c->stretch.bulge));
            kly_kdl_prop(d, n, "volume", kly_kdl_str(d, vol_names[c->stretch.volume < 4 ? c->stretch.volume : 0]));
            break;
        case KLY_CON_CHILD_OF: {
            KlyKdlNode *inv = kly_kdl_add(d, n, "inverse");
            for (int k = 0; k < 16; k++) kly_kdl_arg(d, inv, kly_kdl_float(c->child_of.inverse.m[k]));
            break;
        }
        case KLY_CON_FOLLOW_PATH:
            kly_kdl_prop(d, n, "spline", kly_kdl_int(c->path.spline));
            kly_kdl_prop(d, n, "offset", kly_kdl_float(c->path.offset));
            kly_kdl_prop(d, n, "forward", kly_kdl_str(d, axis_names[c->path.forward_axis < 6 ? c->path.forward_axis : 5]));
            kly_kdl_prop(d, n, "up", kly_kdl_str(d, axis_names[c->path.up_axis < 6 ? c->path.up_axis : 1]));
            if (c->flags & KLY_CON_PATH_FOLLOW) kly_kdl_prop(d, n, "follow", kly_kdl_bool(true));
            if (c->flags & KLY_CON_PATH_ZONE) kly_kdl_prop(d, n, "path_space", kly_kdl_str(d, "zone"));
            break;
        default: break;
        }
    }
    for (uint32_t i = 0; i < s->drivers.len; i++) {
        const KlyDriver *dr = &s->drivers.data[i];
        KlyKdlNode *n = kly_kdl_add(d, rn, "driver");
        kly_kdl_arg(d, n, kly_kdl_str(d, dr->path));
        kly_kdl_prop(d, n, "index", kly_kdl_int(dr->index));
        kly_kdl_prop(d, n, "expr", kly_kdl_str(d, dr->expression));
        for (uint32_t k = 0; k < dr->vars.len; k++) {
            const KlyDriverVar *v = &dr->vars.data[k];
            KlyKdlNode *vn = kly_kdl_add(d, n, "var");
            kly_kdl_arg(d, vn, kly_kdl_str(d, v->name));
            kly_kdl_prop(d, vn, "type", kly_kdl_str(d, dvar_names[v->type < 4 ? v->type : 0]));
            kly_kdl_prop(d, vn, "path", kly_kdl_str(d, v->path[0]));
            if (v->path[1] && v->path[1][0]) kly_kdl_prop(d, vn, "path2", kly_kdl_str(d, v->path[1]));
            if (v->type == KLY_DVAR_SINGLE) kly_kdl_prop(d, vn, "index", kly_kdl_int(v->index));
            if (v->type == KLY_DVAR_TRANSFORM) {
                kly_kdl_prop(d, vn, "channel", kly_kdl_str(d, tc_names[v->channel < 9 ? v->channel : 0]));
                if (v->space != KLY_SPACE_WORLD && v->space < KLY_SPACE_COUNT)
                    kly_kdl_prop(d, vn, "space", kly_kdl_str(d, space_names[v->space]));
            }
        }
    }
}

bool kly_rig_setup_read_kdl(const KlyKdlNode *node, const KlySkeleton *skel, KlyRigSetup *out, KlyStrBuf *err) {
    kly_rig_setup_init(out);
    uint32_t v;
    kly_kdl_foreach_child(node, n) {
        if (strcmp(n->name, "target") == 0) {
            kly_vec_push(&out->targets, kly_strdup(kly_kdl_as_str(kly_kdl_get_arg(n, 0), "")));
        } else if (strcmp(n->name, "spline") == 0) {
            kly_vec_push(&out->splines, kly_kdl_as_uint(kly_kdl_get_arg(n, 0), 0));
        } else if (strcmp(n->name, "constraint") == 0) {
            KlyConstraintType type;
            const char *ts = kly_kdl_as_str(kly_kdl_get_arg(n, 0), NULL);
            const char *owner = kly_kdl_as_str(kly_kdl_get_prop(n, "owner"), NULL);
            int32_t ob = kly_skeleton_find(skel, owner);
            if (!kly_constraint_type_parse(ts, &type) || ob < 0) {
                if (err) kly_sb_appendf(err, "line %u: bad constraint type or owner", n->line);
                goto fail;
            }
            KlyConstraint c = kly_constraint(type, (uint32_t)ob);
            c.influence = pf(n, "influence", 1.0f);
            const char *sp = kly_kdl_as_str(kly_kdl_get_prop(n, "space"), NULL);
            if (sp && !find_name(sp, space_names, KLY_SPACE_COUNT, &c.space)) {
                if (err) kly_sb_appendf(err, "line %u: unknown space %s", n->line, sp);
                goto fail;
            }
            if (c.space == KLY_SPACE_CUSTOM && !read_target(n, "space_target", skel, &c.space_target, err)) goto fail;
            if (!read_target(n, "target", skel, &c.target, err)) goto fail;
            switch (type) {
            case KLY_CON_IK:
                if (!read_target(n, "pole", skel, &c.pole, err)) goto fail;
                c.ik.chain_length = (uint32_t)KLY_CLAMP(kly_kdl_as_int(kly_kdl_get_prop(n, "chain"), 2), 0, 64);
                c.ik.iterations = (uint32_t)KLY_CLAMP(kly_kdl_as_int(kly_kdl_get_prop(n, "iterations"), 10), 1, 256);
                if (find_name(kly_kdl_as_str(kly_kdl_get_prop(n, "solver"), NULL), solver_names, 4, &v)) c.ik.solver = v;
                c.ik.pole_angle = pf(n, "pole_angle", 0.0f);
                if (kly_kdl_get_prop(n, "max_stretch")) {
                    c.flags |= KLY_CON_IK_STRETCH;
                    c.ik.max_stretch = pf(n, "max_stretch", 1.0f);
                }
                if (!kly_kdl_as_bool(kly_kdl_get_prop(n, "use_tail"), true)) c.flags |= KLY_CON_IK_NO_TAIL;
                break;
            case KLY_CON_COPY_LOCATION:
            case KLY_CON_COPY_ROTATION:
            case KLY_CON_COPY_SCALE: {
                const char *axes = kly_kdl_as_str(kly_kdl_get_prop(n, "axes"), "xyz");
                c.flags = axes_parse(axes, KLY_CON_USE_X) | axes_parse(kly_kdl_as_str(kly_kdl_get_prop(n, "invert"), ""), KLY_CON_INVERT_X);
                if (kly_kdl_as_bool(kly_kdl_get_prop(n, "offset"), false)) c.flags |= KLY_CON_OFFSET;
                break;
            }
            case KLY_CON_LIMIT_ROTATION:
                c.flags = axes_parse(kly_kdl_as_str(kly_kdl_get_prop(n, "axes"), ""), KLY_CON_USE_X);
                c.limit.min = v3_read(n, "min", kly_v3(0, 0, 0));
                c.limit.max = v3_read(n, "max", kly_v3(0, 0, 0));
                break;
            case KLY_CON_LIMIT_LOCATION:
            case KLY_CON_LIMIT_SCALE:
                c.flags = axes_parse(kly_kdl_as_str(kly_kdl_get_prop(n, "use_min"), ""), KLY_CON_USE_MIN_X) |
                          axes_parse(kly_kdl_as_str(kly_kdl_get_prop(n, "use_max"), ""), KLY_CON_USE_MAX_X);
                c.limit.min = v3_read(n, "min", kly_v3(0, 0, 0));
                c.limit.max = v3_read(n, "max", kly_v3(0, 0, 0));
                break;
            case KLY_CON_LIMIT_DISTANCE:
                c.distance.distance = pf(n, "distance", 0.0f);
                if (find_name(kly_kdl_as_str(kly_kdl_get_prop(n, "mode"), NULL), dist_names, 3, &v)) c.distance.mode = v;
                break;
            case KLY_CON_DAMPED_TRACK:
            case KLY_CON_TRACK_TO:
                if (find_name(kly_kdl_as_str(kly_kdl_get_prop(n, "track"), NULL), axis_names, 6, &v)) c.track.track_axis = v;
                if (find_name(kly_kdl_as_str(kly_kdl_get_prop(n, "up"), NULL), axis_names, 6, &v)) c.track.up_axis = v;
                break;
            case KLY_CON_STRETCH_TO:
                c.stretch.rest_length = pf(n, "rest_length", 0.0f);
                c.stretch.bulge = pf(n, "bulge", 1.0f);
                if (find_name(kly_kdl_as_str(kly_kdl_get_prop(n, "volume"), NULL), vol_names, 4, &v)) c.stretch.volume = v;
                break;
            case KLY_CON_CHILD_OF: {
                const KlyKdlNode *inv = kly_kdl_child(n, "inverse");
                if (inv && inv->arg_count == 16)
                    for (uint32_t k = 0; k < 16; k++) {
                        double x = kly_kdl_as_float(kly_kdl_get_arg(inv, k), 0);
                        c.child_of.inverse.m[k] = isfinite(x) ? (float)x : 0.0f;
                    }
                break;
            }
            case KLY_CON_FOLLOW_PATH:
                c.path.spline = (uint32_t)KLY_CLAMP(kly_kdl_as_int(kly_kdl_get_prop(n, "spline"), 0), 0, 1 << 20);
                c.path.offset = pf(n, "offset", 0.0f);
                if (find_name(kly_kdl_as_str(kly_kdl_get_prop(n, "forward"), NULL), axis_names, 6, &v)) c.path.forward_axis = v;
                if (find_name(kly_kdl_as_str(kly_kdl_get_prop(n, "up"), NULL), axis_names, 6, &v)) c.path.up_axis = v;
                if (kly_kdl_as_bool(kly_kdl_get_prop(n, "follow"), false)) c.flags |= KLY_CON_PATH_FOLLOW;
                if (strcmp(kly_kdl_as_str(kly_kdl_get_prop(n, "path_space"), "rig"), "zone") == 0) c.flags |= KLY_CON_PATH_ZONE;
                break;
            default: break;
            }
            kly_vec_push(&out->constraints, c);
        } else if (strcmp(n->name, "driver") == 0) {
            KlyDriver *dr = kly_vec_push_zero(&out->drivers);
            kly_driver_init(dr, kly_kdl_as_str(kly_kdl_get_arg(n, 0), ""),
                            (uint32_t)KLY_CLAMP(kly_kdl_as_int(kly_kdl_get_prop(n, "index"), 0), 0, 4096),
                            kly_kdl_as_str(kly_kdl_get_prop(n, "expr"), "0"));
            kly_kdl_foreach_child(n, vn) {
                if (strcmp(vn->name, "var") != 0) continue;
                uint32_t type = 0, ch = 0;
                find_name(kly_kdl_as_str(kly_kdl_get_prop(vn, "type"), "single"), dvar_names, 4, &type);
                find_name(kly_kdl_as_str(kly_kdl_get_prop(vn, "channel"), "loc_x"), tc_names, 9, &ch);
                kly_driver_add_var(dr, kly_kdl_as_str(kly_kdl_get_arg(vn, 0), ""), (KlyDriverVarType)type,
                                   kly_kdl_as_str(kly_kdl_get_prop(vn, "path"), ""),
                                   kly_kdl_as_str(kly_kdl_get_prop(vn, "path2"), ""),
                                   (uint32_t)KLY_CLAMP(kly_kdl_as_int(kly_kdl_get_prop(vn, "index"), 0), 0, 4096), ch);
                const char *sp = kly_kdl_as_str(kly_kdl_get_prop(vn, "space"), NULL);
                uint32_t spv;
                if (sp && find_name(sp, space_names, KLY_SPACE_COUNT, &spv)) kly_vec_last(&dr->vars).space = spv;

            }
            if (!kly_driver_compile(dr, err)) goto fail;
        }
    }
    return true;
fail:
    kly_rig_setup_free(out);
    return false;
}

/* ---- a rig setup on a sampled pose ---- */

void kly_rig_setup_eval(const KlyRigSetup *setup, const KlySkeleton *s, KlyRig *rig, const KlyRigSetupEnv *env,
                        KlyPose *pose, KlyMat4 *model) {
    if (!setup) return;
    uint32_t k = 0;
    for (uint32_t i = 0; i < setup->drivers.len; i++) {
        double v;
        const KlyDriver *d = &setup->drivers.data[i];
        const KlyDriverInput *in = env && env->inputs && k + d->vars.len <= env->input_count ? &env->inputs[k] : NULL;
        k += d->vars.len;
        if (kly_driver_eval(d, rig, pose, s ? model : NULL, in, &v)) kly_pose_write_channel(rig, pose, d->path, d->index, (float)v);
    }
    if (!s) return;
    kly_pose_model(s, pose, model);
    KlyConstraintEnv none = { 0 };
    kly_constraints_eval(s, setup->constraints.data, setup->constraints.len, env ? &env->constraints : &none, pose, model);
}
