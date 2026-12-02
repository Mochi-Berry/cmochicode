/*
 * emit_expr_data.c — array, object and template literals.
 *
 * Split out of the former monolithic emit_expr.c; behaviour is
 * unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_expr_parts.h"

EStr emit_array(Emit *em, CmcNode *n) {
    const char *arr = tmp_name(em, "arr");
    Buf alloc; b_init(&alloc);
    b_putf(&alloc, "mochi_array *%s = mochi_array_new();", arr);
    e_preline(em, alloc.s);
    free(alloc.s);
    for (int i = 0; i < n->nelems; i++) {
        CmcNode *el = n->elems[i];
        EStr e;
        if (el == NULL) {
            /* a hole in an array literal is `undefined`, and it still
             * occupies an index */
            Buf pu; b_init(&pu);
            b_putf(&pu, "mochi_array_push(%s, mochi_undef());", arr);
            e_preline(em, pu.s);
            free(pu.s);
            continue;
        }
        if (el && el->is_spread) {
            /* `[...src, tail]`: splice src's ELEMENTS, not src as one item */
            EStr s = emit_expr(em, el);
            if (s.type == CT_ARR) {
                const char *idx = tmp_name(em, "i");
                Buf sp; b_init(&sp);
                b_putf(&sp, "for (int %s = 0; %s < (int)((%s)->len); %s++) "
                            "mochi_array_push(%s, mochi_array_get(%s, %s));",
                        idx, idx, s.code, idx, arr, s.code, idx);
                e_preline(em, sp.s);
                free(sp.s);
                continue;
            }
            /* source is not statically an array: keep the old single-element
             * behaviour rather than emitting C that cannot compile. */
            e = s;
        } else {
            e = emit_expr(em, el);
        }
        Buf v; b_init(&v);
        co_box(&v, e);
        Buf push; b_init(&push);
        b_putf(&push, "mochi_array_push(%s, %s);", arr, v.s);
        e_preline(em, push.s);
        free(push.s); free(v.s);
    }
    return estr(arr, CT_ARR, 1, 1, NULL);
}

EStr emit_object(Emit *em, CmcNode *n) {
    int np = n->nprops;
    /* emit all values first so spread sources reveal their struct_name */
    EStr *vals = (EStr *)malloc(sizeof(EStr) * (np ? np : 1));
    for (int i = 0; i < np; i++) vals[i] = (n->props[i].key == NULL && !n->props[i].spread)
        ? estr("0", CT_UNKNOWN, 0, 0, NULL)
        : (n->props[i].value && (n->props[i].value->kind == N_ARROW || n->props[i].value->kind == N_FUNC))
        ? estr("0", CT_UNKNOWN, 0, 0, NULL) /* method: lifted in the prop loop */
        : emit_expr(em, n->props[i].value);
    /* register the base shape (spread props skipped inside register_shape) */
    const char *sn = cmc_register_shape(em->ctx->arena, n);
    /* identifiers (e.g. typed function params) are unknown at shape-registration
     * time; widen fields now that their real types are available. */
    for (int i = 0; i < np; i++) {
        if (!n->props[i].key || n->props[i].spread) continue;
        CmcType vt = vals[i].type;
        if (vt != CT_UNKNOWN && vt != CT_VOID)
            cmc_shape_widen_field(sn, n->props[i].key, vt);
    }
    /* merge spread sources' fields into the shape, in prop order */
    for (int i = 0; i < np; i++) {
        CmcProp *pr = &n->props[i];
        if (!pr->spread) continue;
        const char *ss = vals[i].struct_name;
        if (!ss) {
            /* unknown source type: its fields cannot be enumerated statically.
               Warn loudly instead of silently dropping the spread. */
            fprintf(stderr, "cmochi:%d:%d: warning: object spread source has no static shape "
                            "(fields not copied); give the source a literal/object type\n",
                    n->line, n->col);
            continue;
        }
        for (int f = 0; f < 64; f++) {
            const char *fn = cmc_struct_field_name_n(ss, f);
            if (!fn) break;
            if (cmc_struct_field_type(sn, fn) == NULL)
                cmc_shape_add_field(sn, fn, cmc_struct_field_kind(ss, fn));
        }
    }
    /* reorder fields to JS insertion order (spread sources first, literal last) */
    {
        const char *order[64]; int on = 0;
        for (int i = 0; i < np && on < 64; i++) {
            CmcProp *pr = &n->props[i];
            if (pr->spread) {
                const char *ss = vals[i].struct_name;
                if (!ss) continue;   /* already warned in the merge loop */
                for (int f = 0; f < 64 && on < 64; f++) {
                    const char *fn = cmc_struct_field_name_n(ss, f);
                    if (!fn) break;
                    int dup = 0;
                    for (int d = 0; d < on; d++) if (strcmp(order[d], fn) == 0) { dup = 1; break; }
                    if (!dup) order[on++] = fn;
                }
            } else if (pr->key) {
                int dup = 0;
                for (int d = 0; d < on; d++) if (strcmp(order[d], pr->key) == 0) { dup = 1; break; }
                if (!dup) order[on++] = pr->key;
            }
        }
        if (on) cmc_shape_reorder(sn, order, on);
    }
    const char *obj = tmp_name(em, "obj");
    Buf alloc; b_init(&alloc);
    b_putf(&alloc, "struct %s *%s = (struct %s *)CMC_ALLOC(sizeof(struct %s));", sn, obj, sn, sn);
    e_preline(em, alloc.s);
    free(alloc.s);
    if (cmc_dk_is(sn)) { Buf xinit; b_init(&xinit); b_putf(&xinit, "%s->extra = NULL;", obj);
                         e_preline(em, xinit.s); free(xinit.s); }
    /* flush pending pre-lines now: a lifted method fn must not capture them */
    flush_pre(em);
    /* copy spread source fields, then literal props (later wins) */
    for (int i = 0; i < np; i++) {
        CmcProp *pr = &n->props[i];
        if (pr->spread) {
            const char *ss = vals[i].struct_name;
            if (!ss) continue;   /* already warned in the merge loop */
            for (int f = 0; f < 64; f++) {
                const char *fn = cmc_struct_field_name_n(ss, f);
                if (!fn) break;
                const char *ft = cmc_struct_field_type(ss, fn);
                Buf asg; b_init(&asg);
                if (ft && strcmp(ft, "const char *") == 0)
                    b_putf(&asg, "%s->%s = %s->%s;", obj, fn, vals[i].code, fn);
                else
                    b_putf(&asg, "%s->%s = %s->%s;", obj, fn, vals[i].code, fn);
                e_preline(em, asg.s);
                free(asg.s);
            }
            continue;
        }
        if (pr->key == NULL) continue;
        if (pr->value && (pr->value->kind == N_ARROW || pr->value->kind == N_FUNC)) {
            /* shorthand method: lift to a static fn, record the inline mapping.
             * Flush first: the lifted fn must not capture this literal's
             * pending field assignments. */
            flush_pre(em);
            EStr fe = emit_expr(em, pr->value);
            /* emit_arrow returns a box expression `mochi_fn_box_n(__shim_FN,
             * NULL, "FN")` — extract FN so call sites invoke the C function
             * directly rather than calling the box value. */
            const char *feC = fe.code;
            {
                const char *sh = strstr(fe.code, "__shim_");
                if (sh) {
                    sh += 7;
                    const char *q = strchr(sh, ',');
                    if (q) {
                        size_t fl = (size_t)(q - sh);
                        char *fnn = (char *)malloc(fl + 1);
                        memcpy(fnn, sh, fl); fnn[fl] = 0;
                        feC = fnn;
                    }
                }
            }
            if (em->m_n < 64) {
                em->m_shape[em->m_n] = sn;
                em->m_field[em->m_n] = pr->key;
                em->m_fn[em->m_n] = feC;
                em->m_node[em->m_n] = pr->value;
                em->m_guarded[em->m_n] = 1; /* arrow lifted w/ has_X guards */
                em->m_nparams[em->m_n] = pr->value->nparams;
                em->m_ret[em->m_n] = CT_INT;
                em->m_n++;
            }
            continue; /* no struct field assignment; calls are inlined */
        }
        Buf v; b_init(&v);
        const char *ft = cmc_struct_field_type(sn, pr->key);
        if (!ft) ft = "double";
        if (strcmp(ft, "mochi_val") == 0) co_box(&v, vals[i]);
        else if (strcmp(ft, "const char *") == 0) co_str(em, &v, vals[i]);
        else if (strcmp(ft, "int") == 0) co_int(&v, vals[i]);
        else if (strcmp(ft, "int64_t") == 0) { if (vals[i].type == CT_INT64) b_put(&v, vals[i].code); else b_putf(&v, "(int64_t)(%s)", vals[i].code); }
        else if (strcmp(ft, "double") == 0) co_num(em, &v, vals[i]);
        else if (strcmp(ft, "mochi_array *") == 0) b_putf(&v, "(%s)", vals[i].code);
        else b_put(&v, vals[i].code);
        Buf asg; b_init(&asg);
        b_putf(&asg, "%s->%s = %s;", obj, pr->key, v.s);
        e_preline(em, asg.s);
        free(asg.s); free(v.s);
    }
    free(vals);
    /* The field assignments are pre-lines: flush them HERE so they stay at
     * the literal's site (a returned literal must not leak its assignments
     * into the caller). */
    flush_pre(em);
    return estr(obj, CT_OBJ, 1, 1, sn);
}

EStr emit_template(Emit *em, CmcNode *n) {
    Buf code; b_init(&code);
    Buf lit; b_init(&lit);
    c_lit(&lit, n->quasis[0]->str);
    b_put(&code, lit.s);
    free(lit.s);
    for (int i = 0; i < n->nexprs; i++) {
        EStr e = emit_expr(em, n->exprs[i]);
        Buf s; b_init(&s); co_str(em, &s, e);
        Buf cur; b_init(&cur);
        b_putf(&cur, "mochi_concat(%s, %s)", code.s, s.s);
        free(code.s); code = cur;
        free(s.s);
        if (i + 1 < n->nquasis) {
            Buf q; b_init(&q); c_lit(&q, n->quasis[i + 1]->str);
            Buf cur2; b_init(&cur2);
            b_putf(&cur2, "mochi_concat(%s, %s)", code.s, q.s);
            free(code.s); code = cur2;
            free(q.s);
        }
    }
    return estr(code.s, CT_STR, 1, 1, NULL);
}

EStr emit_arrow(Emit *em, CmcNode *n);

/* ---------- closure capture ----------
 * A nested arrow that references a name declared in an enclosing function
 * (a param or a local, NOT a global) must capture it. We use snapshot
 * semantics: the value is copied into a heap env struct when the function
 * value is created, and the arrow reads/writes its own copy through env.
 * (JS captures by reference; snapshot is a documented approximation that
 * matches `let`-style iteration capture.) */
void fv_walk(CmcNode *nd, CmcFreeVar *out, int *cnt);
int fv_is_param(CmcNode *n, const char *name);
int fv_is_declared(CmcNode *body, const char *name);

/* the shared cell for a by-reference captured name (NULL if snapshot) */