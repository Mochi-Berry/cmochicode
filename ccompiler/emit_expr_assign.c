/*
 * emit_expr_assign.c — assignment, update (+/++), conditional.
 *
 * Split out of the former monolithic emit_expr.c; behaviour is
 * unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_expr_parts.h"

CmcType cmc_expr_elem_type(Emit *em, CmcNode *n) {
    if (!n) return CT_UNKNOWN;
    if (n->kind == N_ARR && n->nelems > 0) return cmc_type_of(em->ctx, &em->env, n->elems[0]);
    if (n->kind == N_IDENT) {
        CmcSym *s = cmc_env_lookup(&em->env, n->name);
        if (s && s->type == CT_ARR) return s->elem_type;
    }
    return CT_UNKNOWN;
}

EStr emit_assign(Emit *em, CmcNode *n) {
    /* destructuring assignment: `[a,b] = xs` / `({a} = o)` — the RHS is
     * evaluated FIRST (JS semantics), then the pattern is written into the
     * existing bindings. Without this the whole statement was a silent
     * no-op: the assignment fell through to `return rhs`. */
    if (n->lhs && (n->lhs->kind == N_DESTRUCT_OBJ || n->lhs->kind == N_DESTRUCT_ARR
                   || n->lhs->kind == N_ARR || n->lhs->kind == N_OBJ)) {
        CmcNode *pat = n->lhs;
        CmcNode tmp;
        if (pat->kind == N_OBJ) {
            /* an object literal used as a pattern: `({a,b} = o)` — convert
             * its props into a destructure pattern (keys are the prop names) */
            memset(&tmp, 0, sizeof tmp);
            tmp.kind = N_DESTRUCT_OBJ;
            int np = pat->nprops ? pat->nprops : 1;
            CmcNode **ks = (CmcNode **)cmc_arena_alloc(em->ctx->arena, sizeof(CmcNode *) * np);
            CmcNode **vs = (CmcNode **)cmc_arena_alloc(em->ctx->arena, sizeof(CmcNode *) * np);
            for (int j = 0; j < pat->nprops; j++) {
                CmcNode *k = (CmcNode *)cmc_arena_alloc(em->ctx->arena, sizeof(CmcNode));
                memset(k, 0, sizeof(CmcNode)); k->kind = N_STR; k->str = pat->props[j].key;
                ks[j] = k; vs[j] = pat->props[j].value;
            }
            tmp.dpat_keys = ks; tmp.dpat_vals = vs; tmp.ndpat = pat->nprops;
            pat = &tmp;
        }
        EStr src = emit_expr(em, n->rhs);
        flush_pre(em);
        emit_destructure(em, pat, src, 0);
        return src;
    }
    EStr r = emit_expr(em, n->rhs);
    Buf b; b_init(&b);
    if (n->lhs->kind == N_IDENT) {
        const char *cap = capt_lvalue(em, n->lhs->name);
        if (cap) {
            char cb2[128];
            if (capt_is_ref(em, n->lhs->name))
                snprintf(cb2, sizeof cb2, "*((struct %s *)__env)->%s", cap, n->lhs->name);
            else
                snprintf(cb2, sizeof cb2, "((struct %s *)__env)->%s", cap, n->lhs->name);
            if (n->op == TK_EQ) {
                b_putf(&b, "%s = ", cb2);
                CmcType ct = CT_UNKNOWN;
                for (int i = 0; i < em->cur_ncapt; i++)
                    if (!strcmp(em->cur_capt[i], n->lhs->name)) ct = em->cur_capt_type[i];
                Buf rv; b_init(&rv);
                if (ct == CT_STR) co_str(em, &rv, r);
                else if (cmc_is_numeric(ct)) co_num(em, &rv, r);
                else b_put(&rv, r.code);
                b_put(&b, rv.s);
                free(rv.s);
            } else {
                b_putf(&b, "%s = %s", cb2, cb2);
                Buf rv; b_init(&rv);
                if (cmc_is_numeric(r.type)) co_num(em, &rv, r); else b_put(&rv, r.code);
                b_putf(&b, " + %s", rv.s);
                free(rv.s);
            }
            CmcType ct2 = CT_UNKNOWN;
            for (int i = 0; i < em->cur_ncapt; i++)
                if (!strcmp(em->cur_capt[i], n->lhs->name)) ct2 = em->cur_capt_type[i];
            return estr(b.s, ct2 == CT_UNKNOWN ? CT_DOUBLE : ct2, 0, 0, NULL);
        }
        CmcSym *s = cmc_env_lookup(&em->env, n->lhs->name);
        const char *target = s ? s->cname : n->lhs->name;
        CmcType t = s ? s->type : r.type;
        if (t == CT_UNKNOWN) t = r.type;
        if (t == CT_ARR && n->op == TK_EQ && s) {
            CmcType et = cmc_expr_elem_type(em, n->rhs);
            if (et != CT_UNKNOWN) s->elem_type = et;
        }
        if (n->op == TK_EQ) {
            Buf rv; b_init(&rv);
            if (t == CT_STR) co_str(em, &rv, r);
            else if (t == CT_BOOL) co_bool(em, &rv, r);
            else if (t == CT_MOCHI_VAL) co_box(&rv, r);
            else if (cmc_is_numeric(t)) co_num(em, &rv, r);
            else b_put(&rv, r.code);
            b_putf(&b, "%s = %s", target, rv.s);
            free(rv.s);
        } else {
            const char *cop = n->op == TK_PLUSEQ ? "+" : n->op == TK_MINUSEQ ? "-" :
                              n->op == TK_STAREQ ? "*" : n->op == TK_ANDEQ ? "&" :
                              n->op == TK_OREQ ? "|" : n->op == TK_XOREQ ? "^" : "+";
            if (t == CT_STR && n->op == TK_PLUSEQ) {
                Buf rv; b_init(&rv); co_str(em, &rv, r);
                b_putf(&b, "%s = mochi_concat(%s, %s)", target, target, rv.s);
                free(rv.s);
            } else {
            Buf rv; b_init(&rv);
            if (t == CT_STR) co_str(em, &rv, r); else co_num(em, &rv, r);
            if (n->op == TK_OROREQ)      { b_putf(&b, "%s = ((%s) ? (%s) : (%s))", target, target, target, rv.s); }
            else if (n->op == TK_ANDANDEQ){ b_putf(&b, "%s = ((%s) ? (%s) : (%s))", target, target, rv.s, target); }
            else if (n->op == TK_NULLISHEQ) {
                if (t == CT_MOCHI_VAL) {
                    /* runtime nullish test on the mochi_val tag (null=3, undef=6) */
                    Buf rv2; b_init(&rv2); co_box(&rv2, r);
                    b_putf(&b, "%s = ((%s).t == 3 || (%s).t == 6) ? %s : (%s)", target, target, target, rv2.s, target);
                    free(rv2.s);
                } else if (t == CT_NULL || t == CT_UNDEF) {
                    Buf rv2; b_init(&rv2); co_box(&rv2, r);
                    b_putf(&b, "%s = %s", target, rv2.s);   /* it IS nullish: assign */
                    free(rv2.s);
                } else if (t == CT_STR || t == CT_OBJ || t == CT_ARR)
                    b_putf(&b, "%s = ((%s) != NULL ? (%s) : (%s))", target, target, target, rv.s);
                else
                    b_putf(&b, "(void)(%s)", target);   /* numbers are never nullish */
            }
            else if (n->op == TK_SLASHEQ) b_putf(&b, "%s = (%s / %s)", target, target, rv.s);
            else if (n->op == TK_PERCENTEQ) b_putf(&b, "%s = fmod(%s, %s)", target, target, rv.s);
            else b_putf(&b, "%s %s= %s", target, cop, rv.s);
            free(rv.s);
            }
        }
        return estr(b.s, t, r.escapes, r.ptr, s ? s->struct_name : NULL);
    }
    if (n->lhs->kind == N_MEMBER) {
        CmcNode *m = n->lhs;
        EStr o = emit_expr(em, m->obj);
        if (m->computed) {
            EStr idx = emit_expr(em, m->prop);
            /* object + compile-time constant key -> static field assignment */
            if (o.type == CT_OBJ) {
                const char *k = kfold(em, m->prop);
                if (k) {
                    emit_member_assign(em, &b, o, k, r);
                    return estr(b.s, CT_UNKNOWN, 0, 0, NULL);
                }
                /* runtime key: dispatch via the shape's set helper (dynamic typing) */
                if (o.struct_name) {
                    ensure_dk_helpers(em, o.struct_name);
                    Buf ks; b_init(&ks); co_str(em, &ks, idx);
                    Buf v; b_init(&v); co_box(&v, r);
                    Buf b2; b_init(&b2);
                    b_putf(&b2, "%s_set(%s, %s, %s)", o.struct_name, o.code, ks.s, v.s);
                    free(ks.s); free(v.s);
                    return estr(b2.s, CT_MOCHI_VAL, 0, 0, NULL);
                }
                fprintf(stderr, "cmochi:%d:%d: warning: dynamic computed key on object unsupported (no static shape)\n", m->line, m->col);
                return estr("0", CT_UNKNOWN, 0, 0, NULL);
            }
            Buf v; b_init(&v); co_box(&v, r);
            b_putf(&b, "mochi_array_set(%s, %s, %s)", o.code, idx.code, v.s);
            free(v.s);
            return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
        }
        emit_member_assign(em, &b, o, m->prop->name, r);
        return estr(b.s, CT_UNKNOWN, 0, 0, NULL);
    }
    b_put(&b, r.code);
    return estr(b.s, r.type, r.escapes, r.ptr, NULL);
}

EStr emit_update(Emit *em, CmcNode *n) {
    EStr a = emit_expr(em, n->lhs);
    Buf b; b_init(&b);
    if (n->lhs->kind == N_IDENT) {
        const char *capu = capt_lvalue(em, n->lhs->name);
        if (capu) {
            char cb3[128];
            if (capt_is_ref(em, n->lhs->name))
                snprintf(cb3, sizeof cb3, "*((struct %s *)__env)->%s", capu, n->lhs->name);
            else
                snprintf(cb3, sizeof cb3, "((struct %s *)__env)->%s", capu, n->lhs->name);
            b_putf(&b, "(%s %s= 1)", cb3, n->op > 0 ? "+" : "-");
            return estr(b.s, CT_INT, 0, 0, NULL);
        }
        CmcSym *s = cmc_env_lookup(&em->env, n->lhs->name);
        const char *target = s ? s->cname : n->lhs->name;
        int prefix = (n->third != NULL);
        const char *op = n->op > 0 ? "+" : "-";
        if (prefix) {
            b_putf(&b, "(%s %s= 1)", target, op);
            return estr(b.s, s ? s->type : CT_INT, 0, 0, NULL);
        }
        const char *old = tmp_name(em, "old");
        Buf pre; b_init(&pre);
        b_putf(&pre, "%s %s = %s;", cmc_type_name(s ? s->type : CT_INT), old, target);
        b_putf(&pre, "%s %s= 1;", target, op);
        e_preline(em, pre.s);
        free(pre.s);
        return estr(old, s ? s->type : CT_INT, 0, 0, NULL);
    }
    b_put(&b, a.code);
    return estr(b.s, a.type, 0, 0, NULL);
}

EStr emit_cond(Emit *em, CmcNode *n) {
    EStr c = emit_expr(em, n->lhs);
    EStr a = emit_expr(em, n->rhs);
    EStr b2 = emit_expr(em, n->third);
    Buf cc, aa, bb; b_init(&cc); b_init(&aa); b_init(&bb);
    co_bool(em, &cc, c);
    CmcType t = (a.type == b2.type) ? a.type :
                (a.type == CT_DOUBLE || b2.type == CT_DOUBLE) ? CT_DOUBLE :
                (a.type == CT_STR || b2.type == CT_STR) ? CT_STR :
                (a.type == CT_INT64 || b2.type == CT_INT64) ? CT_INT64 : CT_INT;
    if (t == CT_STR) { co_str(em, &aa, a); co_str(em, &bb, b2); }
    else if (t == CT_BOOL) { co_bool(em, &aa, a); co_bool(em, &bb, b2); }
    else if (cmc_is_numeric(t)) { co_num(em, &aa, a); co_num(em, &bb, b2); }
    else { b_put(&aa, a.code); b_put(&bb, b2.code); }
    Buf b; b_init(&b);
    b_putf(&b, "(%s ? %s : %s)", cc.s, aa.s, bb.s);
    free(cc.s); free(aa.s); free(bb.s);
    return estr(b.s, t, 0, t == CT_STR ? 1 : 0, a.struct_name ? a.struct_name : b2.struct_name);
}
