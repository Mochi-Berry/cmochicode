/*
 * emit_expr_closure.c — arrow functions, captures, free variables.
 *
 * Split out of the former monolithic emit_expr.c; behaviour is
 * unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_expr_parts.h"

const char *ref_cell_for(Emit *em, const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < em->ref_n; i++)
        if (em->ref_name[i] && !strcmp(em->ref_name[i], name)) return em->ref_cell[i];
    return NULL;
}

/* does any closure in this body capture `name` from the enclosing scope? */
int body_captures_name(Emit *em, CmcNode *body, const char *name) {
    if (!body || !name) return 0;
    CmcNode *stack[512]; int sp = 0; stack[sp++] = body;
    while (sp) {
        CmcNode *cur = stack[--sp];
        if (!cur) continue;
        if (cur->kind == N_ARROW || cur->kind == N_FUNC) {
            CmcFreeVar fv[16]; int nfv = 0;
            fv_walk(cur->body, fv, &nfv);
            for (int i = 0; i < nfv; i++) {
                if (!fv[i].name || strcmp(fv[i].name, name) != 0) continue;
                if (fv_is_param(cur, name)) continue;
                if (fv_is_declared(cur->body, name)) continue;
                CmcSym *cs = cmc_env_lookup(&em->env, name);
                if (cs && cs->kind != SYM_FUNC && cs->kind != SYM_GLOBAL) return 1;
            }
            continue; /* the arrow's own body is a separate scope */
        }
        if (cur->lhs) stack[sp++] = cur->lhs;
        if (cur->rhs) stack[sp++] = cur->rhs;
        if (cur->obj) stack[sp++] = cur->obj;
        if (cur->prop) stack[sp++] = cur->prop;
        if (cur->cons) stack[sp++] = cur->cons;
        if (cur->alt) stack[sp++] = cur->alt;
        if (cur->third) stack[sp++] = cur->third;
        if (cur->init) stack[sp++] = cur->init;
        if (cur->test) stack[sp++] = cur->test;
        if (cur->update) stack[sp++] = cur->update;
        if (cur->stmt) stack[sp++] = cur->stmt;
        if (cur->body) stack[sp++] = cur->body;
        if (cur->left) stack[sp++] = cur->left;
        for (int i = 0; i < cur->nargs; i++) stack[sp++] = cur->args[i];
        for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i];
        for (int i = 0; i < cur->nelems; i++) stack[sp++] = cur->elems[i];
        for (int i = 0; i < cur->nprops; i++) if (cur->props[i].value) stack[sp++] = cur->props[i].value;
        for (int i = 0; i < cur->nexprs; i++) stack[sp++] = cur->exprs[i];
    }
    return 0;
}

int arrow_captures(Emit *em, CmcNode *arrow) {
    if (!arrow || (arrow->kind != N_ARROW && arrow->kind != N_FUNC)) return 0;
    CmcFreeVar fv[16]; int nfv = 0;
    fv_walk(arrow->body, fv, &nfv);
    for (int i = 0; i < nfv; i++) {
        if (fv_is_param(arrow, fv[i].name)) continue;
        if (fv_is_declared(arrow->body, fv[i].name)) continue;
        CmcSym *cs = cmc_env_lookup(&em->env, fv[i].name);
        if (cs && cs->kind != SYM_FUNC && cs->kind != SYM_GLOBAL) return 1;
    }
    return 0;
}

void fv_walk(CmcNode *nd, CmcFreeVar *out, int *cnt) {
    if (!nd || *cnt >= 16) return;
    switch (nd->kind) {
        case N_IDENT:
            if (nd->name) { out[*cnt].name = nd->name; out[*cnt].type = CT_UNKNOWN; out[*cnt].sn = NULL; (*cnt)++; }
            return;
        case N_MEMBER: fv_walk(nd->obj, out, cnt); if (!nd->computed) { } else fv_walk(nd->prop, out, cnt); return;
        case N_CALL: fv_walk(nd->obj, out, cnt); for (int i = 0; i < nd->nargs; i++) fv_walk(nd->args[i], out, cnt); return;
        case N_BIN: case N_ASSIGN: case N_NULLISH:
            fv_walk(nd->lhs, out, cnt); fv_walk(nd->rhs, out, cnt); return;
        case N_UNARY: case N_UPDATE: case N_THROW: fv_walk(nd->lhs, out, cnt); return;
        case N_COND: fv_walk(nd->cons, out, cnt); fv_walk(nd->alt, out, cnt); fv_walk(nd->third, out, cnt); return;
        case N_ARR: for (int i = 0; i < nd->nelems; i++) fv_walk(nd->elems[i], out, cnt); return;
        case N_OBJ: for (int i = 0; i < nd->nprops; i++) { if (nd->props[i].value) fv_walk(nd->props[i].value, out, cnt); } return;
        case N_TEMPLATE: for (int i = 0; i < nd->nexprs; i++) fv_walk(nd->exprs[i], out, cnt); return;
        case N_SEQ: for (int i = 0; i < nd->nstmts; i++) fv_walk(nd->stmts[i], out, cnt); return;
        case N_RETURN: fv_walk(nd->lhs, out, cnt); return;
        case N_IF: fv_walk(nd->cons, out, cnt); fv_walk(nd->alt, out, cnt); return;
        case N_WHILE: fv_walk(nd->test, out, cnt); fv_walk(nd->stmt, out, cnt); return;
        case N_FOR: fv_walk(nd->init, out, cnt); fv_walk(nd->test, out, cnt); fv_walk(nd->update, out, cnt); fv_walk(nd->stmt, out, cnt); return;
        case N_FOROF: case N_FORIN: fv_walk(nd->left, out, cnt); fv_walk(nd->obj, out, cnt); fv_walk(nd->stmt, out, cnt); return;
        case N_BLOCK: for (int i = 0; i < nd->nstmts; i++) fv_walk(nd->stmts[i], out, cnt); return;
        case N_VAR: for (int i = 0; i < nd->nstmts; i++) fv_walk(nd->stmts[i], out, cnt); return;
        case N_EXPRSTMT: fv_walk(nd->lhs, out, cnt); return;
        case N_ARROW: case N_FUNC:
            /* descend: a nested closure's free vars that resolve to THIS
             * function's scope must be captured transitively. */
            fv_walk(nd->body, out, cnt); return;
        case N_CLASS: return; /* methods have their own this/scope */
        default: return;
    }
}
int fv_is_param(CmcNode *n, const char *name) {
    for (int i = 0; i < n->nparams; i++) {
        const char *pn = n->params[i]->name;
        if (pn && !strcmp(pn, name)) return 1;
    }
    return 0;
}
int fv_is_declared(CmcNode *body, const char *name) {
    /* var/let/const declared directly in the arrow body */
    if (!body) return 0;
    if (body->kind == N_BLOCK) {
        for (int i = 0; i < body->nstmts; i++) {
            CmcNode *st = body->stmts[i];
            if (st->kind == N_VAR)
                for (int j = 0; j < st->nstmts; j++) {
                    const char *vn = st->stmts[j]->name;
                    if (vn && !strcmp(vn, name)) return 1;
                }
        }
    } else if (body->kind == N_VAR) {
        for (int j = 0; j < body->nstmts; j++) {
            const char *vn = body->stmts[j]->name;
            if (vn && !strcmp(vn, name)) return 1;
        }
    }
    return 0;
}
EStr emit_stored_fn_call(Emit *em, CmcNode *n, EStr o);
EStr emit_call(Emit *em, CmcNode *n);

/* a captured name read/written as an lvalue inside the arrow body */
int capt_is_ref(Emit *em, const char *name) {
    if (!em->cur_up || em->cur_ncapt <= 0 || !name) return 0;
    for (int i = 0; i < em->cur_ncapt; i++)
        if (em->cur_capt[i] && !strcmp(em->cur_capt[i], name)) return em->cur_capt_ref[i];
    return 0;
}
const char *capt_lvalue(Emit *em, const char *name) {
    if (!em->cur_up || em->cur_ncapt <= 0 || !name) return NULL;
    for (int i = 0; i < em->cur_ncapt; i++)
        if (em->cur_capt[i] && !strcmp(em->cur_capt[i], name)) return em->cur_up;
    return NULL;
}

EStr emit_arrow(Emit *em, CmcNode *n) {
    /* the enclosing function's capture set: a name it captured must be read
     * through ITS env at this boxing site (nested closures). */
    const char *enc_up = em->cur_up;
    const char *enc_capt[16];
    for (int i = 0; i < em->cur_ncapt && i < 16; i++) enc_capt[i] = em->cur_capt[i];
    int enc_ncap = em->cur_ncapt;
    char fnbuf[64];
    snprintf(fnbuf, sizeof fnbuf, "__cmc_fn_%d", em->fnid++);
    const char *fnname = cmc_arena_strndup(em->ctx->arena, fnbuf, strlen(fnbuf));
    int np = n->nparams ? n->nparams : 0;
    CmcType *pt = (CmcType *)malloc(sizeof(CmcType) * (np ? np : 1));
    int *prest = (int *)malloc(sizeof(int) * (np ? np : 1));
    /* resolve each param's name + whether it has a default */
    const char **pname = (const char **)malloc(sizeof(char *) * (np ? np : 1));
    CmcNode **pdef = (CmcNode **)malloc(sizeof(CmcNode *) * (np ? np : 1));
    for (int i = 0; i < np; i++) {
        prest[i] = n->params[i]->is_rest ? 1 : 0;
        if (n->params[i]->kind == N_IDENT) {
            pname[i] = n->params[i]->name; pdef[i] = NULL;
            pt[i] = infer_param_type_lite(em, n, pname[i]);
        } else if (n->params[i]->kind == N_ASSIGN && n->params[i]->lhs->kind == N_IDENT) {
            pname[i] = n->params[i]->lhs->name; pdef[i] = n->params[i]->rhs;
            pt[i] = cmc_type_of(em->ctx, &em->env, pdef[i]);
            if (pt[i] == CT_UNKNOWN || pt[i] == CT_VOID) pt[i] = CT_DOUBLE;
        } else { pname[i] = "p"; pdef[i] = NULL; pt[i] = CT_DOUBLE; }
    }
    /* block-bodied arrows: infer the return type from their return statements
     * (fn_return_type knows that returning a function means CT_MOCHI_VAL) */
    CmcType ret = n->is_expr_body ? cmc_type_of(em->ctx, &em->env, n->body) : fn_return_type(n);
    if (ret == CT_UNKNOWN || ret == CT_VOID) ret = CT_INT;

    /* closure capture: names used in the body that come from an enclosing
     * function scope (params/locals), not declared here, not global. */
    CmcFreeVar fv[16]; int nfv = 0;
    fv_walk(n->body, fv, &nfv);
    /* resolve each candidate's type from the CURRENT (enclosing) env */
    {
        CmcFreeVar cap[16]; int ncap = 0;
        for (int i = 0; i < nfv; i++) {
            if (fv_is_param(n, fv[i].name)) continue;
            if (fv_is_declared(n->body, fv[i].name)) continue;
            int dup = 0;
            for (int j = 0; j < ncap; j++) if (!strcmp(cap[j].name, fv[i].name)) { dup = 1; break; }
            if (dup) continue;
            CmcSym *cs = cmc_env_lookup(&em->env, fv[i].name);
            if (!cs || cs->kind == SYM_FUNC || cs->kind == SYM_GLOBAL) continue;
            cap[ncap].name = fv[i].name; cap[ncap].type = cs->type; cap[ncap].sn = cs->struct_name;
            ncap++;
        }
        nfv = ncap;
        for (int i = 0; i < ncap; i++) fv[i] = cap[i];
    }
    const char *upstruct = NULL;
    int capref[16];
    if (nfv > 0) {
        for (int i = 0; i < nfv; i++) capref[i] = 0;
        upstruct = (char *)0;
        Buf us; b_init(&us);
        b_putf(&us, "struct __up_%s {\n", fnname);
        for (int i = 0; i < nfv; i++) {
            CmcSym *cs = cmc_env_lookup(&em->env, fv[i].name);
            CmcType t = cs ? cs->type : CT_DOUBLE;
            const char *tn = cmc_type_name(t);
            if (t == CT_STR) tn = "const char *";
            if (t == CT_OBJ) { const char *sh = cs ? cs->struct_name : NULL;
                if (sh) { Buf tnb; b_init(&tnb); b_putf(&tnb, "struct %s *", sh); tn = cmc_arena_strndup(em->ctx->arena, tnb.s, tnb.len); free(tnb.s); } }
            /* by-reference capture: the field holds the shared cell pointer */
            if (ref_cell_for(em, fv[i].name)) {
                Buf pb; b_init(&pb);
                b_putf(&pb, "%s *", tn);
                tn = cmc_arena_strndup(em->ctx->arena, pb.s, pb.len);
                free(pb.s);
                capref[i] = 1;
            }
            b_putf(&us, "    %s %s;\n", tn, fv[i].name);
        }
        b_put(&us, "};\n");
        b_put(&em->fn_extra, us.s);
        free(us.s);
        upstruct = cmc_arena_strndup(em->ctx->arena, (char[]){0}, 0);
        /* store the struct name as a string */
        char un[64]; snprintf(un, sizeof un, "__up_%s", fnname);
        upstruct = cmc_arena_strndup(em->ctx->arena, un, strlen(un));
    }

    vol_pass(em, n->body);
    Buf save = em->out;
    Buf body; b_init(&body);
    em->out = body;
    cmc_env_push(&em->env, em->ctx->arena);
    /* signature: bool has_X, <type> X for EVERY param (nullish guard). */
    Buf sig; b_init(&sig);
    b_putf(&sig, "static %s %s(", cmc_type_name(ret), fnname);
    for (int i = 0; i < np; i++) {
        char hasbuf[64];
        snprintf(hasbuf, sizeof hasbuf, "has_%s", pname[i]);
        const char *hasname = cmc_arena_strndup(em->ctx->arena, hasbuf, strlen(hasbuf));
        if (i) b_put(&sig, ", ");
        if (prest[i]) {
            /* rest param: a real mochi_array* — args[]/args.length resolve like an array */
            b_putf(&sig, "mochi_array *%s", pname[i]);
            cmc_env_decl(&em->env, pname[i], CT_ARR, SYM_PARAM);
            continue;
        }
        b_putf(&sig, "int %s, %s %s", hasname, cmc_type_name(pt[i]), pname[i]);
        CmcSym *ps = cmc_env_decl(&em->env, pname[i], pt[i], SYM_PARAM);
        ps->has_name = hasname;
        ps->func_node = n;
        CmcSym *hs = cmc_env_decl(&em->env, hasname, CT_BOOL, SYM_PARAM);
        hs->has_name = hasname;
    }
    if (nfv > 0) { if (np > 0) b_put(&sig, ", "); b_put(&sig, "void *__env"); }
    b_put(&sig, ") {");
    /* set the current function's capture set for emit_ident to rewrite */
    em->cur_up = upstruct; em->cur_ncapt = nfv;
    for (int i = 0; i < nfv; i++) { em->cur_capt[i] = fv[i].name; em->cur_capt_type[i] = fv[i].type; }
    if (upstruct) for (int i = 0; i < nfv; i++) em->cur_capt_ref[i] = capref[i];
    e_line(em, sig.s);
    free(sig.s);
    em->indent++;
    /* default-value resets: if (!has_X) X = default; */
    for (int i = 0; i < np; i++) {
        if (!pdef[i] || prest[i]) continue;
        Buf dv; b_init(&dv);
        EStr de = emit_expr(em, pdef[i]);
        if (pt[i] == CT_STR) co_str(em, &dv, de);
        else if (cmc_is_numeric(pt[i])) co_num(em, &dv, de);
        else b_put(&dv, de.code);
        e_linef(em, "if (!has_%s) %s = %s;", pname[i], pname[i], dv.s);
        free(dv.s);
    }
    if (n->is_expr_body) {
        EStr e = emit_expr(em, n->body);
        Buf r; b_init(&r);
        if (ret == CT_STR) co_str(em, &r, e);
        else if (cmc_is_numeric(ret)) co_num(em, &r, e);
        else b_put(&r, e.code);
        e_linef(em, "return %s;", r.s);
        free(r.s);
    } else {
        emit_stmt(em, n->body);
    }
    em->indent--;
    e_line(em, "}");
    cmc_env_pop(&em->env);
    em->cur_up = NULL; em->cur_ncapt = 0;
    /* re-read em->out: a realloc during emission left body.s stale */
    body = em->out;
    em->out = save;
    if (!em->fn_extra.s) b_init(&em->fn_extra);
    b_put(&em->fn_extra, body.s);
    b_put(&em->fn_extra, "\n");
    free(body.s);
    /* first-class shim for this arrow (nullish-guarded signature) */
    {
        Buf sh; b_init(&sh);
        b_putf(&sh, "static %s %s(", cmc_type_name(ret), fnname);
        for (int i = 0; i < np; i++) {
            if (i) b_put(&sh, ", ");
            if (prest[i]) b_putf(&sh, "mochi_array *%s", pname[i]);
            else b_putf(&sh, "int has_%s, %s %s", pname[i], cmc_type_name(pt[i]), pname[i]);
        }
        if (nfv > 0) { if (np > 0) b_put(&sh, ", "); b_put(&sh, "void *__env"); }
        b_put(&sh, ");\n");
        b_putf(&sh, "static mochi_val __shim_%s(int argc, mochi_val *argv, void *env) {\n", fnname);
        b_put(&sh, "    (void)argc; (void)env;\n");
        b_put(&sh, "    ");
        b_putf(&sh, "%s __r = %s(", cmc_type_name(ret), fnname);
        for (int i = 0; i < np; i++) {
            if (i) b_put(&sh, ", ");
            if (prest[i]) {
                b_putf(&sh, "(mochi_array_from_argv(argv, %d, argc))", i);
            } else if (pt[i] == CT_STR) {
                b_putf(&sh, "(argc > %d ? 1 : 0), (argc > %d ? mochi_str_or_empty(argv[%d]) : \"\")", i, i, i);
            } else if (pt[i] == CT_ARR) {
                b_putf(&sh, "(argc > %d ? 1 : 0), (argc > %d ? mochi_arr_or_empty(argv[%d]) : NULL)", i, i, i);
            } else if (pt[i] == CT_OBJ) {
                b_putf(&sh, "(argc > %d ? 1 : 0), (argc > %d && argv[%d].p ? (struct %s *)argv[%d].p : NULL)",
                       i, i, i, pname[i] ? pname[i] : "CmcStruct_1", i);
            } else if (pt[i] == CT_MOCHI_VAL) {
                b_putf(&sh, "(argc > %d ? 1 : 0), (argc > %d ? argv[%d] : mochi_undef())", i, i, i);
            } else if (pt[i] == CT_BOOL) {
                b_putf(&sh, "(argc > %d ? 1 : 0), (argc > %d ? mochi_val_bool(argv[%d]) : 0)", i, i, i);
            } else {
                b_putf(&sh, "(argc > %d ? 1 : 0), (argc > %d ? mochi_val_num(argv[%d]) : 0)", i, i, i);
            }
        }
        if (nfv > 0) { if (np > 0) b_put(&sh, ", "); b_put(&sh, "env"); }
        b_put(&sh, ");\n");
        b_put(&sh, "    ");
        if (ret == CT_STR) b_put(&sh, "return mochi_str(__r);\n");
        else if (ret == CT_BOOL) b_put(&sh, "return mochi_bool(__r);\n");
        else if (ret == CT_ARR) b_put(&sh, "return mochi_arr_box(__r);\n");
        else if (ret == CT_OBJ) b_put(&sh, "return mochi_obj_box(__r);\n");
        else if (ret == CT_MOCHI_VAL) b_put(&sh, "return __r;\n");
        else b_put(&sh, "return mochi_num((double)__r);\n");
        b_put(&sh, "}\n");
        b_put(&em->fn_extra, sh.s);
        free(sh.s);
    }
    free(pt); free(pname); free(pdef);
    char boxbuf[96];
    if (nfv > 0) {
        /* allocate the env struct and snapshot the captured locals now */
        const char *up = tmp_name(em, "up");
        Buf mk; b_init(&mk);
        b_putf(&mk, "struct %s *%s = (struct %s *)CMC_ALLOC(sizeof(struct %s));", upstruct, up, upstruct, upstruct);
        /* emitted straight into the enclosing body: em->out is already restored */
        e_line(em, mk.s); free(mk.s);
        for (int i = 0; i < nfv; i++) {
            Buf st; b_init(&st);
            /* the captured name is in scope at the boxing site (enclosing fn) —
             * unless THIS arrow captured it too, in which case read it from
             * our own env (nested closure). */
            const char *src = fv[i].name;
            char nb2[128];
            for (int j = 0; j < enc_ncap; j++) {
                if (enc_capt[j] && !strcmp(enc_capt[j], fv[i].name) && enc_up) {
                    snprintf(nb2, sizeof nb2, "((struct %s *)__env)->%s", enc_up, fv[i].name);
                    src = cmc_arena_strndup(em->ctx->arena, nb2, strlen(nb2));
                    break;
                }
            }
            if (capref[i]) {
                const char *rc = ref_cell_for(em, fv[i].name);
                Buf pp; b_init(&pp);
                b_putf(&pp, "%s->%s = %s;", up, fv[i].name, rc);
                e_line(em, pp.s); free(pp.s);
                continue;
            }
            b_putf(&st, "%s->%s = %s;", up, fv[i].name, src);
            e_line(em, st.s); free(st.s);
        }
        snprintf(boxbuf, sizeof boxbuf, "mochi_fn_box_n(__shim_%s, %s, \"%s\")", fnname, up, fnname);
    } else {
        snprintf(boxbuf, sizeof boxbuf, "mochi_fn_box_n(__shim_%s, NULL, \"%s\")", fnname, fnname);
    }
    const char *box = cmc_arena_strndup(em->ctx->arena, boxbuf, strlen(boxbuf));
    return estr(box, CT_MOCHI_VAL, 0, 0, NULL);
}

/* nullish-ness guard for a call argument: writes a C int expression that is
 * 1 when the argument is definitely non-nullish, 0 when null/undefined. */
