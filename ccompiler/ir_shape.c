/*
 * ir_shape.c — object shape registry (fields, promotion, reorder).
 *
 * Split out of the former monolithic ir.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "cmochi.h"
#include "ir_parts.h"

static const char *shape_sig(CmcArena *arena, CmcNode *obj) {
    /* build a signature string like "x:int,y:str" */
    char buf[512]; size_t p = 0;
    for (int i = 0; i < obj->nprops; i++) {
        CmcProp *pr = &obj->props[i];
        if (pr->spread || pr->key == NULL) continue; /* spread handled at emit (limited) */
        CmcType t = CT_UNKNOWN;
        if (pr->value) {
            CmcNode *v = pr->value;
            if (v->kind == N_NUM) t = (v->num == (long long)v->num) ? CT_INT : CT_DOUBLE;
            else if (v->kind == N_BIGINT) t = CT_INT64;
            else if (v->kind == N_STR) t = CT_STR;
            else if (v->kind == N_BOOL) t = CT_BOOL;
            else if (v->kind == N_NULL) t = CT_NULL;
            else if (v->kind == N_ARR) t = CT_ARR;
            else if (v->kind == N_OBJ) t = CT_OBJ;
        }
        int n = snprintf(buf + p, sizeof(buf) - p, "%s:%d,", pr->key, (int)t);
        p += n;
    }
    return cmc_arena_strndup(arena, buf, p);
}

/* Register an object literal; return its struct name. */
const char *cmc_register_shape(CmcArena *arena, CmcNode *obj) {
    /* Key shapes per literal INSTANCE (by node identity), not per signature:
     * two `{a:1}` literals are independent objects, so a dynamic field added
     * to one (d.x = 5) must not leak into the other as an uninitialized field.
     * The same AST node is seen in every pass, so the name is stable. */
    const char *sig = shape_sig(arena, obj);
    for (int i = 0; i < g_shapes.n; i++) {
        if (g_shapes.shapes[i].literal == obj) return g_shapes.shapes[i].name;
    }
    if (g_shapes.n == g_shapes.cap) {
        g_shapes.cap = g_shapes.cap ? g_shapes.cap * 2 : 16;
        CmcShape *ns = (CmcShape *)realloc(g_shapes.shapes, sizeof(CmcShape) * g_shapes.cap);
        g_shapes.shapes = ns;
    }
    CmcShape *sh = &g_shapes.shapes[g_shapes.n++];
    memset(sh, 0, sizeof(*sh));
    sh->sig = sig;
    char nm[32]; snprintf(nm, sizeof nm, "CmcStruct_%d", g_shapes.n);
    sh->name = cmc_arena_strndup(arena, nm, strlen(nm));
    sh->literal = obj;
    int nf = 0;
    for (int i = 0; i < obj->nprops && i < 32; i++)
        if (!(obj->props[i].spread || obj->props[i].key == NULL)) nf++;
    sh->nfields = nf;
    int fi = 0;
    for (int i = 0; i < obj->nprops && i < 32; i++) {
        if (obj->props[i].spread || obj->props[i].key == NULL) continue; /* spread: skip */
        sh->field_names[fi] = obj->props[i].key;
        CmcNode *v = obj->props[i].value;
        CmcType t = CT_UNKNOWN;
        if (v) {
            if (v->kind == N_NUM) t = (v->num == (long long)v->num) ? CT_INT : CT_DOUBLE;
            else if (v->kind == N_BIGINT) t = CT_INT64;
            else if (v->kind == N_STR) t = CT_STR;
            else if (v->kind == N_BOOL) t = CT_BOOL;
            else if (v->kind == N_NULL) t = CT_NULL;
            else if (v->kind == N_ARR) t = CT_ARR;
            else if (v->kind == N_OBJ) {
                            t = CT_OBJ;
                            /* a nested object literal gets its own shape, so the field is
                               typed `struct X *` and can be printed recursively */
                            sh->field_shapes[fi] = cmc_register_shape(arena, v);
                        }
                        else if (v->kind == N_BIN) {
                /* string concatenation / template-ish expression */
                int ls = v->lhs && (v->lhs->kind == N_STR || v->lhs->kind == N_TEMPLATE);
                int rs = v->rhs && (v->rhs->kind == N_STR || v->rhs->kind == N_TEMPLATE);
                t = (ls || rs) ? CT_STR : CT_UNKNOWN;
            }
            else t = CT_UNKNOWN;
        }
        sh->field_types[fi] = t;
        fi++;
    }
    return sh->name;
}

const char *cmc_shape_name_for(const char *sig_or_name);
/* The C type of a field. An object-typed field with a registered inner shape
 * is typed `struct X *` (not void *), so nested objects keep their shape:
 * property access on them and recursive printing both work. */
static const char *field_type_str(const CmcShape *sh, int j) {
    if (sh->field_shapes[j]) {
        static char bufs[4][96]; static int bi = 0;
        bi = (bi + 1) & 3;
        snprintf(bufs[bi], sizeof bufs[bi], "struct %s *", sh->field_shapes[j]);
        return bufs[bi];
    }
    return cmc_type_name(sh->field_types[j]);
}
const char *cmc_struct_field_type(const char *struct_name, const char *field) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) == 0) {
            for (int j = 0; j < g_shapes.shapes[i].nfields; j++) {
                if (strcmp(g_shapes.shapes[i].field_names[j], field) == 0)
                    return field_type_str(&g_shapes.shapes[i], j);
            }
        }
    }
    return NULL; /* field not in shape: caller decides (dynamic add / default) */
}

/* Semantic (CmcType) of a named field — lets the emitter tell `bool` (CT_BOOL,
   C type "int") from a real integer, since both map to "int" in C. */
CmcType cmc_struct_field_kind(const char *struct_name, const char *field) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) == 0) {
            for (int j = 0; j < g_shapes.shapes[i].nfields; j++) {
                if (strcmp(g_shapes.shapes[i].field_names[j], field) == 0)
                    return g_shapes.shapes[i].field_types[j];
            }
        }
    }
    return CT_UNKNOWN;
}

/* Field access by index — used by the emitter to print object literals. */
const char *cmc_struct_field_name_n(const char *struct_name, int idx) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) == 0) {
            if (idx < 0 || idx >= g_shapes.shapes[i].nfields) return NULL;
            return g_shapes.shapes[i].field_names[idx];
        }
    }
    return NULL;
}
const char *cmc_struct_field_type_n(const char *struct_name, int idx) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) == 0) {
            if (idx < 0 || idx >= g_shapes.shapes[i].nfields) return NULL;
            return field_type_str(&g_shapes.shapes[i], idx);
        }
    }
    return NULL;
}

/* Registered-shape iteration (used by the emitter to emit struct defs). */
int cmc_shape_count(void) { return g_shapes.n; }
const char *cmc_shape_name(int i) { return (i >= 0 && i < g_shapes.n) ? g_shapes.shapes[i].name : NULL; }
int cmc_shape_field_count(int i) { return (i >= 0 && i < g_shapes.n) ? g_shapes.shapes[i].nfields : 0; }
const char *cmc_shape_field_name(int i, int j) {
    if (i < 0 || i >= g_shapes.n || j < 0 || j >= g_shapes.shapes[i].nfields) return NULL;
    return g_shapes.shapes[i].field_names[j];
}
const char *cmc_shape_field_type(int i, int j) {
    if (i < 0 || i >= g_shapes.n || j < 0 || j >= g_shapes.shapes[i].nfields) return NULL;
    return field_type_str(&g_shapes.shapes[i], j);
}
/* The inner shape of an object-typed field (NULL for other fields). */
const char *cmc_struct_field_shape(const char *struct_name, const char *field) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) != 0) continue;
        for (int j = 0; j < g_shapes.shapes[i].nfields; j++)
            if (strcmp(g_shapes.shapes[i].field_names[j], field) == 0)
                return g_shapes.shapes[i].field_shapes[j];
    }
    return NULL;
}

/* Merge a dynamically-assigned field into a registered shape (JS allows
 * point.label = "P" on an object literal that only had {x, y}). */
/* Shapes that use dynamic-key dispatch (and thus need the `extra` overflow
 * map field in their struct). Global across passes: the dry pass discovers the
 * need, the real pass's literal allocation (which runs before the dynamic-key
 * use) must still know to init `extra` to NULL. */
static const char *g_dk_shapes[64];
static int g_dk_shapes_n = 0;
void cmc_dk_register(const char *sn) {
    if (!sn) return;
    for (int i = 0; i < g_dk_shapes_n; i++) if (strcmp(g_dk_shapes[i], sn) == 0) return;
    if (g_dk_shapes_n < 64) g_dk_shapes[g_dk_shapes_n++] = sn;
}
int cmc_dk_is(const char *sn) {
    if (!sn) return 0;
    for (int i = 0; i < g_dk_shapes_n; i++) if (strcmp(g_dk_shapes[i], sn) == 0) return 1;
    return 0;
}

/* Fields added by member-assign promotion. A shape that ends up with a
 * dynamic overflow map (dk) must NOT keep these as static fields, or the
 * console.log order would diverge from JS insertion order and the map would
 * be bypassed. We record the promotion, then at the end of the dry passes
 * (cmc_shape_flush_promotions) drop the field from any shape that became dk. */
static CmcPromoted g_promoted[128]; static int g_promoted_n = 0;
void cmc_shape_mark_promoted(const char *sn, const char *field) {
    if (!sn || !field) return;
    for (int i = 0; i < g_promoted_n; i++)
        if (g_promoted[i].shape == sn && g_promoted[i].field == field) return;
    if (g_promoted_n < 128) { g_promoted[g_promoted_n].shape = sn; g_promoted[g_promoted_n].field = field; g_promoted_n++; }
}
void cmc_shape_remove_field(const char *sn, const char *field) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, sn) != 0) continue;
        for (int j = 0; j < g_shapes.shapes[i].nfields; j++)
            if (strcmp(g_shapes.shapes[i].field_names[j], field) == 0) {
                for (int k = j; k < g_shapes.shapes[i].nfields - 1; k++) {
                    g_shapes.shapes[i].field_names[k] = g_shapes.shapes[i].field_names[k+1];
                    g_shapes.shapes[i].field_types[k] = g_shapes.shapes[i].field_types[k+1];
                }
                g_shapes.shapes[i].nfields--;
                return;
            }
        return;
    }
}
void cmc_shape_flush_promotions(void) {
    for (int i = 0; i < g_promoted_n; i++)
        if (cmc_dk_is(g_promoted[i].shape))
            cmc_shape_remove_field(g_promoted[i].shape, g_promoted[i].field);
}
/* Call-site shape inference for polymorphic object params: a function
 * parameter that receives an object at a call site gets the object's shape,
 * so `fill(q)` with q = {v:1} types fill's `q` as `struct <shape> *`. */
CmcParamShape g_param_shapes[64];
int g_param_shapes_n = 0;