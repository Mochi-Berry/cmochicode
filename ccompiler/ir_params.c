/*
 * ir_params.c — parameter shape/type inference.
 *
 * Split out of the former monolithic ir.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "cmochi.h"
#include "ir_parts.h"

void cmc_param_shapes_reset(void) { g_param_shapes_n = 0; }
void cmc_record_param_shape(const char *fn, const char *param, const char *sname) {
    if (!fn || !param || !sname) return;
    for (int i = 0; i < g_param_shapes_n; i++)
        if (strcmp(g_param_shapes[i].fn, fn) == 0 && strcmp(g_param_shapes[i].param, param) == 0) {
            g_param_shapes[i].sname = sname;
            g_param_shapes[i].type = CT_OBJ;
            return;
        }
    if (g_param_shapes_n < 64) {
        g_param_shapes[g_param_shapes_n].fn = fn;
        g_param_shapes[g_param_shapes_n].param = param;
        g_param_shapes[g_param_shapes_n].sname = sname;
        g_param_shapes[g_param_shapes_n].type = CT_OBJ;
        g_param_shapes_n++;
    }
}
const char *cmc_param_shape(const char *fn, const char *param) {
    if (!fn || !param) return NULL;
    for (int i = 0; i < g_param_shapes_n; i++)
        if (strcmp(g_param_shapes[i].fn, fn) == 0 && strcmp(g_param_shapes[i].param, param) == 0)
            return g_param_shapes[i].sname;
    return NULL;
}
void cmc_record_param_type(const char *fn, const char *param, CmcType t) {
    if (!fn || !param || t == CT_UNKNOWN || t == CT_VOID) return;
    if (t == CT_NULL || t == CT_UNDEF) t = CT_MOCHI_VAL;
    for (int i = 0; i < g_param_shapes_n; i++)
        if (strcmp(g_param_shapes[i].fn, fn) == 0 && strcmp(g_param_shapes[i].param, param) == 0) {
            CmcType old = g_param_shapes[i].type;
            /* a recursive call with an as-yet-unresolved arg must not poison a
             * concrete type already learned from a real call site */
            if (t == CT_MOCHI_VAL && old != CT_UNKNOWN && old != CT_MOCHI_VAL) return;
            /* JS has one number type: int/double call sites agree on double */
            if (cmc_is_numeric(old) && cmc_is_numeric(t)) {
                g_param_shapes[i].type = CT_DOUBLE;
                return;
            }
            g_param_shapes[i].type = (old == CT_UNKNOWN || old == t) ? t : CT_MOCHI_VAL;
            return;
        }
    if (g_param_shapes_n < 64) {
        g_param_shapes[g_param_shapes_n].fn = fn;
        g_param_shapes[g_param_shapes_n].param = param;
        g_param_shapes[g_param_shapes_n].sname = NULL;
        g_param_shapes[g_param_shapes_n].type = t;
        g_param_shapes_n++;
    }
}
CmcType cmc_param_type(const char *fn, const char *param) {
    if (!fn || !param) return CT_UNKNOWN;
    for (int i = 0; i < g_param_shapes_n; i++)
        if (strcmp(g_param_shapes[i].fn, fn) == 0 && strcmp(g_param_shapes[i].param, param) == 0)
            return g_param_shapes[i].type;
    return CT_UNKNOWN;
}

/* Change an existing field's type (e.g. widen int -> double, or any static
 * type -> CT_MOCHI_VAL when a value of an incompatible type is assigned).
 * The struct definition is emitted AFTER the whole body, so this is visible
 * to every read in the program once a pass has run. */
void cmc_shape_widen_field(const char *struct_name, const char *field, CmcType t) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) != 0) continue;
        for (int j = 0; j < g_shapes.shapes[i].nfields; j++)
            if (strcmp(g_shapes.shapes[i].field_names[j], field) == 0) {
                CmcType cur = g_shapes.shapes[i].field_types[j];
                if (cur == CT_MOCHI_VAL && t != CT_MOCHI_VAL) return; /* never downgrade a dynamic field */
                g_shapes.shapes[i].field_types[j] = t;
                return;
            }
        return;
    }
}

void cmc_shape_add_field(const char *struct_name, const char *field, CmcType t) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) != 0) continue;
        for (int j = 0; j < g_shapes.shapes[i].nfields; j++)
            if (strcmp(g_shapes.shapes[i].field_names[j], field) == 0) return; /* already there */
        if (g_shapes.shapes[i].nfields < 32) {
            int n = g_shapes.shapes[i].nfields++;
            g_shapes.shapes[i].field_names[n] = field;
            g_shapes.shapes[i].field_types[n] = t;
        }
        return;
    }
}

/* Reorder a shape's fields to match JS property insertion order (spread
   sources first, then literal props). Kinds/names travel with the field. */
void cmc_shape_reorder(const char *struct_name, const char **order, int n) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) != 0) continue;
        const char *oldn[32]; CmcType oldt[32];
        int on = g_shapes.shapes[i].nfields;
        for (int j = 0; j < on && j < 32; j++) { oldn[j] = g_shapes.shapes[i].field_names[j]; oldt[j] = g_shapes.shapes[i].field_types[j]; }
        int w = 0;
        for (int j = 0; j < n && w < 32; j++) {
            for (int k = 0; k < on && k < 32; k++) {
                if (strcmp(oldn[k], order[j]) == 0) {
                    g_shapes.shapes[i].field_names[w] = oldn[k];
                    g_shapes.shapes[i].field_types[w] = oldt[k];
                    w++; break;
                }
            }
        }
        /* Fields that were added dynamically (o.x = 1) are not part of the
         * literal's insertion order: keep them (and their current type)
         * instead of dropping them from the shape. */
        for (int k = 0; k < on && w < 32; k++) {
            int listed = 0;
            for (int j = 0; j < n; j++) if (strcmp(oldn[k], order[j]) == 0) { listed = 1; break; }
            if (listed) continue;
            g_shapes.shapes[i].field_names[w] = oldn[k];
            g_shapes.shapes[i].field_types[w] = oldt[k];
            w++;
        }
        g_shapes.shapes[i].nfields = w;
        return;
    }
}

/* ------------------------- type inference ------------------------- */
CmcType cmc_type_of(CmcCtx *ctx, CmcEnv *env, CmcNode *n) {
    if (!n) return CT_UNKNOWN;
    switch (n->kind) {
        case N_NUM:    return (n->num == (long long)n->num) ? CT_INT : CT_DOUBLE;
        case N_BIGINT: return CT_INT64;
        case N_STR:    return CT_STR;
        case N_BOOL:   return CT_BOOL;
        case N_NULL:   return CT_NULL;
        case N_UNDEF:  return CT_UNDEF;
        case N_THIS:   return CT_UNKNOWN;
        case N_IDENT: {
            CmcSym *s = cmc_env_lookup(env, n->name);
            return s ? s->type : CT_UNKNOWN;
        }
        case N_MEMBER: {
            CmcType ot = cmc_type_of(ctx, env, n->obj);
            if (n->computed) return ot == CT_ARR ? CT_MOCHI_VAL : (ot == CT_STR ? CT_STR : CT_UNKNOWN);
            const char *prop = n->prop ? n->prop->name : "";
            if (ot == CT_ARR && strcmp(prop, "length") == 0) return CT_INT;
            if (ot == CT_STR && strcmp(prop, "length") == 0) return CT_INT;
            if (ot == CT_STR) return CT_STR;
            if (ot == CT_OBJ) {
                /* look up symbol for struct */
                if (n->obj->kind == N_IDENT) {
                    CmcSym *s = cmc_env_lookup(env, n->obj->name);
                    if (s && s->struct_name) {
                        for (int i = 0; i < g_shapes.n; i++) {
                            if (strcmp(g_shapes.shapes[i].name, s->struct_name) == 0) {
                                for (int j = 0; j < g_shapes.shapes[i].nfields; j++) {
                                    if (strcmp(g_shapes.shapes[i].field_names[j], prop) == 0)
                                        return g_shapes.shapes[i].field_types[j];
                                }
                            }
                        }
                    }
                }
                return CT_UNKNOWN;
            }
            return CT_UNKNOWN;
        }
        case N_CALL: {
            CmcNode *callee = n->obj;
            if (callee->kind == N_IDENT) {
                const char *nm = callee->name;
                if (strcmp(nm, "parseInt") == 0 || strcmp(nm, "parseFloat") == 0 ||
                    strcmp(nm, "Number") == 0 || strcmp(nm, "isNaN") == 0 ||
                    strcmp(nm, "isFinite") == 0) return CT_DOUBLE;
                if (strcmp(nm, "String") == 0) return CT_STR;
                if (strcmp(nm, "Boolean") == 0) return CT_BOOL;
                if (n->nargs >= 3 && n->args[2] && n->args[2]->kind == N_STR) {
                    CmcType ret, at[16]; int na = 0;
                    if ((strcmp(nm, "ffi") == 0 || strcmp(nm, "callOnce") == 0) &&
                        cmc_ffi_parse_sig(n->args[2]->str, &ret, at, 16, &na))
                        return ret == CT_VOID ? CT_INT : ret;
                    if ((strcmp(nm, "ffiGet") == 0 || strcmp(nm, "ffiSet") == 0) &&
                        cmc_ffi_parse_type(n->args[2]->str, &ret))
                        return ret;
                }
                CmcSym *s = cmc_env_lookup(env, nm);
                if (s && s->kind == SYM_FUNC) return s->type;
                /* a variable/param used as a callee is a boxed callable */
                if (s && (s->kind == SYM_LOCAL || s->kind == SYM_PARAM)) return CT_MOCHI_VAL;
                return CT_UNKNOWN;
            }
            if (callee->kind == N_MEMBER) {
                CmcType ot = cmc_type_of(ctx, env, callee->obj);
                const char *prop = callee->prop ? callee->prop->name : "";
                if (ot == CT_ARR) {
                    if (strcmp(prop, "push") == 0 || strcmp(prop, "pop") == 0 ||
                        strcmp(prop, "length") == 0) return CT_INT;
                    if (strcmp(prop, "join") == 0) return CT_STR;
                }
                if (ot == CT_STR) {
                    if (strcmp(prop, "indexOf") == 0 || strcmp(prop, "includes") == 0 ||
                        strcmp(prop, "startsWith") == 0) return CT_INT;
                    return CT_STR;
                }
            }
            return CT_UNKNOWN;
        }
        case N_BIN: {
            if (n->op == TK_PLUS) {
                CmcType l = cmc_type_of(ctx, env, n->lhs);
                CmcType r = cmc_type_of(ctx, env, n->rhs);
                if (l == CT_STR || r == CT_STR) return CT_STR;
                return promote(l, r);
            }
            if (n->op == TK_SLASH) return CT_DOUBLE;
            if (n->op == TK_PERCENT) return CT_INT;
            if (n->op == TK_EQEQ || n->op == TK_EQEQEQ || n->op == TK_NE || n->op == TK_NEEQ ||
                n->op == TK_LT || n->op == TK_LE || n->op == TK_GT || n->op == TK_GE) return CT_BOOL;
            if (n->op == TK_ANDAND || n->op == TK_OROR || n->op == TK_NULLISH)
                return promote(cmc_type_of(ctx, env, n->lhs), cmc_type_of(ctx, env, n->rhs));
            return CT_INT;
        }
        case N_UNARY:
            if (n->op == TK_TYPEOF) return CT_STR;
            if (n->op == TK_NOT || n->op == TK_TILDE) return CT_INT;
            return cmc_type_of(ctx, env, n->lhs);
        case N_ASSIGN:
            return n->rhs ? cmc_type_of(ctx, env, n->rhs) : cmc_type_of(ctx, env, n->lhs);
        case N_UPDATE:
            return cmc_type_of(ctx, env, n->lhs);
        case N_COND:
            return promote(cmc_type_of(ctx, env, n->rhs), cmc_type_of(ctx, env, n->third));
        case N_ARR:  return CT_ARR;
        case N_OBJ:  return CT_OBJ;
        case N_TEMPLATE: return CT_STR;
        case N_SEQ:  return n->nstmts ? cmc_type_of(ctx, env, n->stmts[n->nstmts - 1]) : CT_UNDEF;
        case N_NULLISH:
            return promote(cmc_type_of(ctx, env, n->lhs), cmc_type_of(ctx, env, n->rhs));
        default: return CT_UNKNOWN;
    }
}

/* ------------------------- escape analysis ------------------------- */