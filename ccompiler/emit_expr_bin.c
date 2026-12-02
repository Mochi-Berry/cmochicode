/*
 * emit_expr_bin.c — binary/unary operators and field widening.
 *
 * Split out of the former monolithic emit_expr.c; behaviour is
 * unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_expr_parts.h"

EStr emit_bin(Emit *em, CmcNode *n) {
    EStr l = emit_expr(em, n->lhs);
    EStr r = emit_expr(em, n->rhs);
    Buf b; b_init(&b);
    switch (n->op) {
        case TK_PLUS: {
            if (l.type == CT_STR || r.type == CT_STR) {
                Buf ls, rs; b_init(&ls); b_init(&rs);
                co_str(em, &ls, l); co_str(em, &rs, r);
                b_putf(&b, "mochi_concat(%s, %s)", ls.s, rs.s);
                free(ls.s); free(rs.s);
                return estr(b.s, CT_STR, 1, 1, NULL);
            }
            Buf ln, rn; b_init(&ln); b_init(&rn);
            co_num(em, &ln, l); co_num(em, &rn, r);
            /* a mochi_val operand is unboxed to a double at runtime, so the
             * result is a double too (printing it with %d reads the varargs
             * as an int -> garbage) */
            if (l.type == CT_MOCHI_VAL || r.type == CT_MOCHI_VAL) {
                b_putf(&b, "(%s + %s)", ln.s, rn.s);
                free(ln.s); free(rn.s);
                return estr(b.s, CT_DOUBLE, 0, 0, NULL);
            }
            b_putf(&b, "(%s + %s)", ln.s, rn.s);
            free(ln.s); free(rn.s);
            CmcType t = (l.type == CT_DOUBLE || r.type == CT_DOUBLE) ? CT_DOUBLE :
                        (l.type == CT_INT64 || r.type == CT_INT64) ? CT_INT64 : CT_INT;
            return estr(b.s, t, 0, 0, NULL);
        }
        case TK_MINUS: case TK_STAR: {
            Buf ln, rn; b_init(&ln); b_init(&rn);
            co_num(em, &ln, l); co_num(em, &rn, r);
            b_putf(&b, "(%s %s %s)", ln.s, n->op == TK_MINUS ? "-" : "*", rn.s);
            free(ln.s); free(rn.s);
            return estr(b.s, CT_DOUBLE, 0, 0, NULL);
        }
        case TK_SLASH: {
            Buf ln, rn; b_init(&ln); b_init(&rn);
            co_num(em, &ln, l); co_num(em, &rn, r);
            /* JS division is always floating point: 7 / 2 == 3.5 */
            b_putf(&b, "((double)(%s) / (double)(%s))", ln.s, rn.s);
            free(ln.s); free(rn.s);
            return estr(b.s, CT_DOUBLE, 0, 0, NULL);
        }
        case TK_PERCENT: {
            if (l.type == CT_INT && r.type == CT_INT) { b_putf(&b, "(%s %% %s)", l.code, r.code); return estr(b.s, CT_INT, 0, 0, NULL); }
            b_putf(&b, "fmod(%s, %s)", l.code, r.code);
            return estr(b.s, CT_DOUBLE, 0, 0, NULL);
        }
        case TK_STARSTAR: {
            b_putf(&b, "pow(%s, %s)", l.code, r.code);
            return estr(b.s, CT_DOUBLE, 0, 0, NULL);
        }
        case TK_EQEQ: case TK_EQEQEQ: case TK_NE: case TK_NEEQ: {
            /* JS equality: === never coerces across types, == coerces but
             * null/undefined are equal ONLY to each other. */
            int strict = (n->op == TK_EQEQEQ || n->op == TK_NEEQ);
            int neg    = (n->op == TK_NE || n->op == TK_NEEQ);
            int lk = cmc_js_kind(l.type), rk = cmc_js_kind(r.type);
            int lnullish = (lk == 3 || lk == 4), rnullish = (rk == 3 || rk == 4);
            Buf eqb; b_init(&eqb);
            if (lk == 6 || rk == 6) {
                /* one side is only known at runtime: compare tagged values */
                Buf lv, rv; b_init(&lv); b_init(&rv);
                if (l.type == CT_MOCHI_VAL) b_put(&lv, l.code); else co_box(&lv, l);
                if (r.type == CT_MOCHI_VAL) b_put(&rv, r.code); else co_box(&rv, r);
                b_putf(&eqb, "mochi_val_%s_eq(%s, %s)", strict ? "strict" : "loose", lv.s, rv.s);
                free(lv.s); free(rv.s);
            } else if (lnullish && rnullish) {
                /* null/undefined: loosely equal to each other, strictly only
                 * when both are the same one */
                b_putf(&eqb, "%d", strict ? (lk == rk) : 1);
            } else if (lnullish || rnullish) {
                b_put(&eqb, "0");               /* bottom value vs anything else */
            } else if (strict && lk != rk) {
                b_put(&eqb, "0");               /* === across two JS types is false */
            } else if (lk == 5 && rk == 5) {
                /* reference identity — cast to void* so two different struct
                 * shapes compare cleanly instead of warning */
                b_putf(&eqb, "((const void *)(%s) == (const void *)(%s))", l.code, r.code);
            } else if (l.type == CT_STR && r.type == CT_STR) {
                em->need_string = 1;
                b_putf(&eqb, "(strcmp(%s, %s) == 0)", l.code, r.code);
            } else {
                Buf ln, rn; b_init(&ln); b_init(&rn);
                co_num(em, &ln, l); co_num(em, &rn, r);
                b_putf(&eqb, "(%s == %s)", ln.s, rn.s);
                free(ln.s); free(rn.s);
            }
            if (neg) b_putf(&b, "(!(%s))", eqb.s); else b_putf(&b, "(%s)", eqb.s);
            free(eqb.s);
            return estr(b.s, CT_BOOL, 0, 0, NULL);
        }
        case TK_LT: case TK_LE: case TK_GT: case TK_GE: {
            const char *op = n->op == TK_LT ? "<" : n->op == TK_LE ? "<=" :
                             n->op == TK_GT ? ">" : ">=";
            if (l.type == CT_STR && r.type == CT_STR) {
                em->need_string = 1;
                b_putf(&b, "(strcmp(%s, %s) %s 0)", l.code, r.code, op);
            } else {
                Buf ln, rn; b_init(&ln); b_init(&rn);
                co_num(em, &ln, l); co_num(em, &rn, r);
                b_putf(&b, "(%s %s %s)", ln.s, op, rn.s);
                free(ln.s); free(rn.s);
            }
            return estr(b.s, CT_BOOL, 0, 0, NULL);
        }
        case TK_IN: {
            /* `key in obj`: runtime membership over the shape's fields and
             * its overflow map */
            if (r.type == CT_OBJ && r.struct_name) {
                ensure_keys_helpers(em, r.struct_name);
                Buf ks; b_init(&ks); co_str(em, &ks, l);
                b_putf(&b, "%s_has(%s, %s)", r.struct_name, r.code, ks.s);
                free(ks.s);
                return estr(b.s, CT_BOOL, 0, 0, NULL);
            }
            fprintf(stderr, "cmochi: warning: the `in` operator needs an object on the right side\n");
            b_putf(&b, "(0)");
            return estr(b.s, CT_BOOL, 0, 0, NULL);
        }
        case TK_AND: case TK_OR: case TK_XOR:
            b_putf(&b, "(%s %s %s)", l.code, n->op == TK_AND ? "&" : n->op == TK_OR ? "|" : "^", r.code);
            return estr(b.s, CT_INT, 0, 0, NULL);
        case TK_SHL: b_putf(&b, "(%s << %s)", l.code, r.code); return estr(b.s, CT_INT, 0, 0, NULL);
        case TK_SHR: b_putf(&b, "(%s >> %s)", l.code, r.code); return estr(b.s, CT_INT, 0, 0, NULL);
        case TK_SHRU: b_putf(&b, "((unsigned)%s >> %s)", l.code, r.code); return estr(b.s, CT_INT, 0, 0, NULL);
        case TK_ANDAND: /* logical && — C already short-circuits */
            b_putf(&b, "((%s) && (%s))", l.code, r.code);
            return estr(b.s, CT_BOOL, 0, 0, NULL);
        case TK_OROR: /* logical || */
            b_putf(&b, "((%s) || (%s))", l.code, r.code);
            return estr(b.s, CT_BOOL, 0, 0, NULL);
        case TK_NULLISH: {
            /* `a ?? rhs` — if `a` is a nullish-guarded param, use its has_X;
             * if it's a pointer type, test NULL; numbers are never nullish. */
            const char *has = NULL;
            if (n->lhs && n->lhs->kind == N_IDENT) {
                CmcSym *s = cmc_env_lookup(&em->env, n->lhs->name);
                if (s && s->has_name) has = s->has_name;
            }
            if (has) b_putf(&b, "(%s ? (%s) : (%s))", has, l.code, r.code);
            else if (l.type == CT_OBJ || l.type == CT_STR || l.type == CT_ARR ||
                     l.type == CT_NULL || l.type == CT_UNDEF)
                b_putf(&b, "((%s) != NULL ? (%s) : (%s))", l.code, l.code, r.code);
            else b_put(&b, l.code);
            return estr(b.s, l.type, 0, 0, NULL);
        }
        default: b_putf(&b, "(%s %s %s)", l.code, r.code);
            return estr(b.s, CT_UNKNOWN, 0, 0, NULL);
    }
}

EStr emit_unary(Emit *em, CmcNode *n) {
    if (n->op == TK_TYPEOF) {
        EStr a = emit_expr(em, n->lhs);
        const char *t = "number";
        if (a.type == CT_STR) t = "string";
        else if (a.type == CT_OBJ || a.type == CT_ARR || a.type == CT_NULL) t = "object";
        else if (a.type == CT_UNDEF) t = "undefined";
        else if (a.type == CT_BOOL) t = "boolean";
        Buf b; b_init(&b); c_lit(&b, t);
        return estr(b.s, CT_STR, 0, 1, NULL);
    }
    EStr a = emit_expr(em, n->lhs);
    Buf b; b_init(&b);
    switch (n->op) {
        case TK_NOT: { Buf c; b_init(&c); co_bool(em, &c, a); b_putf(&b, "(!(%s))", c.s); free(c.s); return estr(b.s, CT_BOOL, 0, 0, NULL); }
        case TK_TILDE: b_putf(&b, "(~(%s))", a.code); return estr(b.s, CT_INT, 0, 0, NULL);
        case TK_MINUS: { Buf c; b_init(&c); co_num(em, &c, a); b_putf(&b, "(-(%s))", c.s); free(c.s); return estr(b.s, a.type == CT_DOUBLE ? CT_DOUBLE : CT_INT, 0, 0, NULL); }
        case TK_PLUS: { Buf c; b_init(&c); co_num(em, &c, a); b_putf(&b, "(+(%s))", c.s); free(c.s); return estr(b.s, CT_DOUBLE, 0, 0, NULL); }
        case TK_DELETE: {
            /* delete obj[k] / obj.key:
             *  - a runtime key lives in the overflow map -> mochi_map_del
             *  - a static field cannot vanish from the C struct, so it widens
             *    to mochi_val and is set to undefined (JS reads undefined) */
            CmcNode *lhs = n->lhs;
            if (lhs && lhs->kind == N_MEMBER && lhs->obj) {
                EStr o = emit_expr(em, lhs->obj);
                if (o.type == CT_OBJ && o.struct_name) {
                    const char *sn = o.struct_name;
                    const char *key = NULL;
                    if (lhs->computed) key = kfold(em, lhs->prop);
                    else if (lhs->prop) key = lhs->prop->name;
                    if (lhs->computed && !key) {
                        ensure_dk_helpers(em, sn);
                        EStr idx = emit_expr(em, lhs->prop);
                        Buf ks; b_init(&ks); co_str(em, &ks, idx);
                        b_putf(&b, "(mochi_map_del(%s->extra, %s), 1)", o.code, ks.s);
                        free(ks.s);
                        return estr(b.s, CT_BOOL, 0, 0, NULL);
                    }
                    if (key) {
                        const char *ft = cmc_struct_field_type(sn, key);
                        if (!ft) {
                            ensure_dk_helpers(em, sn);
                            b_putf(&b, "(mochi_map_del(%s->extra, \"%s\"), 1)", o.code, key);
                            return estr(b.s, CT_BOOL, 0, 0, NULL);
                        }
                        if (strcmp(ft, "mochi_val") != 0)
                            cmc_shape_widen_field(sn, key, CT_MOCHI_VAL);
                        b_putf(&b, "(%s->%s = mochi_undef(), 1)", o.code, key);
                        return estr(b.s, CT_BOOL, 0, 0, NULL);
                    }
                }
                fprintf(stderr, "cmochi: warning: delete on a non-object property is not supported\n");
            }
            b_putf(&b, "(1)");
            return estr(b.s, CT_BOOL, 0, 0, NULL);
        }
        case TK_VOID: b_putf(&b, "(0)"); return estr(b.s, CT_UNDEF, 0, 0, NULL);
        default: b_put(&b, a.code); return estr(b.s, a.type, a.escapes, a.ptr, NULL);
    }
}

/* The hybrid static/dynamic typing rule: a field's static type can only be
 * kept when the assigned value fits it faithfully. int -> double / int64 is
 * a static promotion (fast path kept); any genuinely incompatible pair (a
 * number field given a string, a string field given a number, etc.) widens
 * to CT_MOCHI_VAL — the dynamic tagged value. */
static CmcType widen_field_type(CmcType fk, CmcType rt) {
    if (fk == rt) return fk;
    if (rt == CT_UNKNOWN) return fk;
    if (fk == CT_INT && rt == CT_DOUBLE) return CT_DOUBLE;
    if (fk == CT_INT && rt == CT_INT64) return CT_INT64;
    if (fk == CT_BOOL && rt == CT_DOUBLE) return CT_DOUBLE;
    if (fk == CT_BOOL && rt == CT_INT) return CT_INT;
    if (fk == CT_BOOL && rt == CT_INT64) return CT_INT64;
    if (fk == CT_MOCHI_VAL) return CT_MOCHI_VAL;
    if (fk == CT_NULL || fk == CT_UNDEF) return fk;
    if (cmc_is_numeric(fk) && (rt == CT_STR || rt == CT_BOOL || rt == CT_ARR ||
        rt == CT_OBJ || rt == CT_NULL || rt == CT_UNDEF || rt == CT_MOCHI_VAL)) return CT_MOCHI_VAL;
    if (fk == CT_STR && (cmc_is_numeric(rt) || rt == CT_BOOL || rt == CT_ARR ||
        rt == CT_OBJ || rt == CT_NULL || rt == CT_UNDEF || rt == CT_MOCHI_VAL)) return CT_MOCHI_VAL;
    if ((fk == CT_ARR || fk == CT_OBJ) && !(rt == CT_ARR || rt == CT_OBJ || rt == CT_NULL || rt == CT_UNDEF))
        return CT_MOCHI_VAL;
    return fk;
}

void emit_member_assign(Emit *em, Buf *b, EStr o, const char *prop, EStr r) {
    Buf base; b_init(&base); member_base(em, &base, o);
    Buf rv; b_init(&rv);
    const char *ft = o.struct_name ? cmc_struct_field_type(o.struct_name, prop) : NULL;
    if (!ft && o.struct_name && cmc_dk_is(o.struct_name)) {
        /* The shape has a dynamic overflow map: keep this key OUT of the
         * struct so the map preserves JS insertion order (and so a literal
         * key and a runtime key interleave the way JS does). */
        ensure_dk_helpers(em, o.struct_name);
        Buf v; b_init(&v); co_box(&v, r);
        b_putf(b, "%s_set(%s, \"%s\", %s)", o.struct_name, o.code, prop, v.s);
        free(v.s); free(base.s);
        return;
    }
    if (!ft && o.struct_name) {
        /* JS allows point.label = "P" on a shape that only had {x, y}:
         * merge the field into the registered shape so the struct def
         * (emitted at assembly) grows to include it. */
        CmcType vt = r.type;
        if (vt == CT_UNKNOWN) vt = CT_DOUBLE;
        cmc_shape_add_field(o.struct_name, prop, vt);
        cmc_shape_mark_promoted(o.struct_name, prop);
        ft = cmc_struct_field_type(o.struct_name, prop);
    }
    if (o.struct_name && ft && strcmp(ft, "mochi_val") != 0) {
        CmcType fk = cmc_struct_field_kind(o.struct_name, prop);
        CmcType target = widen_field_type(fk, r.type);
        if (target != fk) {
            cmc_shape_widen_field(o.struct_name, prop, target);
            ft = cmc_struct_field_type(o.struct_name, prop);
        }
    }
    if (ft && strcmp(ft, "mochi_val") == 0) co_box(&rv, r);
    else if (ft && strcmp(ft, "const char *") == 0) co_str(em, &rv, r);
    else if (ft && strcmp(ft, "int") == 0) co_int(&rv, r);
    else if (ft && strcmp(ft, "int64_t") == 0) { if (r.type == CT_INT64) b_put(&rv, r.code); else b_putf(&rv, "(int64_t)(%s)", r.code); }
    else if (ft && strcmp(ft, "double") == 0) co_num(em, &rv, r);
    else if (r.type == CT_STR) co_str(em, &rv, r);
    else if (cmc_is_numeric(r.type)) co_num(em, &rv, r);
    else b_put(&rv, r.code);
    b_putf(b, "%s%s = %s", base.s, prop, rv.s);
    free(base.s); free(rv.s);
}

/* The static element type of an array-valued expression: from an array
 * literal's first element, or from the symbol's recorded elem_type when the
 * expression is a variable. This is what makes `var alias = arr` keep the
 * element type of `arr` (a string array stays a string array). */