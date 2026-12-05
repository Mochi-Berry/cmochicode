/*
 * emit_stmt_flow.c — control flow: if/while/for/for-in/for-of/switch.
 *
 * Split out of the former monolithic emit_stmt.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_stmt_parts.h"

void emit_if(Emit *em, CmcNode *n) {
    EStr c = emit_expr(em, n->test);
    Buf cond; b_init(&cond);
    co_bool(em, &cond, c);
    e_linef(em, "if (%s) {", cond.s);
    free(cond.s);
    em->indent++;
    emit_stmt(em, n->cons);
    em->indent--;
    if (n->alt) {
        e_line(em, "} else {");
        em->indent++;
        emit_stmt(em, n->alt);
        em->indent--;
    }
    e_line(em, "}");
}

void emit_block(Emit *em, CmcNode *n) {
    for (int i = 0; i < n->nstmts; i++) emit_stmt(em, n->stmts[i]);
}

void emit_while(Emit *em, CmcNode *n) {
    EStr c = emit_expr(em, n->test);
    Buf cond; b_init(&cond);
    co_bool(em, &cond, c);
    e_linef(em, "while (%s) {", cond.s);
    free(cond.s);
    em->indent++;
    emit_stmt(em, n->stmt);
    em->indent--;
    e_line(em, "}");
}

/* How many times a loop runs, when the AOT can know that at compile time:
 * `for (var i = a; i < b; i++)` with a and b numeric constants and a unit
 * step. Anything more exotic returns -1 and is left uninstrumented. */
static long long tj_loop_trip(CmcNode *n) {
    if (!n->init || !n->test || !n->update) return -1;
    if (n->init->kind != N_VAR || n->init->nstmts != 1) return -1;
    CmcNode *d = n->init->stmts[0];
    if (!d->lhs || d->lhs->kind != N_IDENT || !d->rhs || d->rhs->kind != N_NUM) return -1;
    double start = d->rhs->num;
    if (n->update->kind != N_UPDATE || n->update->op != 1) return -1;  /* i++, not i-- */
    if (!n->update->lhs || n->update->lhs->kind != N_IDENT) return -1;
    if (strcmp(n->update->lhs->name, d->lhs->name) != 0) return -1;
    if (n->test->kind != N_BIN || !n->test->lhs || !n->test->rhs) return -1;
    double bound = 0; int side = 0;
    if (n->test->rhs->kind == N_NUM && n->test->lhs->kind == N_IDENT) {
        bound = n->test->rhs->num; side = 1;
    } else if (n->test->lhs->kind == N_NUM && n->test->rhs->kind == N_IDENT) {
        bound = n->test->lhs->num; side = 2;
    } else return -1;
    CmcNode *id = side == 1 ? n->test->lhs : n->test->rhs;
    if (!id || !id->name || strcmp(id->name, d->lhs->name) != 0) return -1;
    long long trip;
    switch (n->test->op) {
        case TK_LT: case TK_LE: trip = (long long)(bound - start); break;
        case TK_GT: case TK_GE: trip = (long long)(start - bound); break;
        default: return -1;
    }
    return trip < 0 ? 0 : trip;
}

void emit_for(Emit *em, CmcNode *n) {
    Buf head; b_init(&head);
    /* MochiJIT / TurboJet tiering (only with --jit). A loop must never be
     * instrumented inside its own body: any per-iteration work there keeps
     * the C compiler from vectorising the hot accumulation. Instead the tier
     * notice is reported once, after the loop closes, and it carries the trip
     * count the AOT already knew statically. */
    const char *tjfn = NULL;
    long long tj_trip = -1;
    if (em->ctx->enable_turboj) {
        tjfn = (em->cur_fn && em->cur_fn->fname) ? em->cur_fn->fname : "main";
        tj_trip = tj_loop_trip(n);
    }
    /* @mochi.hint: hot_loop — marks a loop the JIT may tier up; the .mbcc/.c
     * output carries this comment so MochiTurboJ can find hot paths without
     * re-parsing the source. */
    b_put(&head, "// @mochi.hint: hot_loop\n");
    b_put(&head, "for (");
    /* `for (let i=0, j=4; ...)`: C has no room for a second typed declarator in
     * the for-init, and JS scopes both variables to the loop. Declare them all
     * in a scope block immediately before the loop instead. */
    int scope_opened = 0;
    if (n->init && n->init->kind == N_VAR && n->init->nstmts > 1) {
        for (int di = 0; di < n->init->nstmts; di++) {
            CmcNode *d = n->init->stmts[di];
            CmcType dt = CT_DOUBLE;
            Buf iv; b_init(&iv);
            if (d->rhs) {
                EStr e = emit_expr(em, d->rhs);
                dt = e.type;
                if (dt == CT_UNDEF || dt == CT_UNKNOWN) dt = CT_INT;
                if (dt == CT_STR) co_str(em, &iv, e);
                else if (dt == CT_BOOL) co_bool(em, &iv, e);
                else co_num(em, &iv, e);
            } else b_put(&iv, "0");
            cmc_env_decl(&em->env, d->lhs->name, dt, SYM_LOCAL);
            char *vd = vol_decl_type(em, d->lhs->name, dt, NULL);
            e_linef(em, "%s %s = %s;", vd ? vd : cmc_type_name(dt), d->lhs->name, iv.s);
            free(vd); free(iv.s);
        }
        e_line(em, "{");
        scope_opened = 1;
    }
    if (n->init) {
        if (n->init->kind == N_VAR && !scope_opened) {
            /* `for (let i=0, j=4; ...)` — every declarator is a loop var */
            for (int di = 0; di < n->init->nstmts; di++) {
                CmcNode *d = n->init->stmts[di];
                if (d->rhs) {
                    EStr e = emit_expr(em, d->rhs);
                    CmcType t = e.type;
                    if (t == CT_UNDEF || t == CT_UNKNOWN) t = CT_INT;
                    cmc_env_decl(&em->env, d->lhs->name, t, SYM_LOCAL);
                    Buf r; b_init(&r);
                    if (t == CT_STR) co_str(em, &r, e);
                    else if (t == CT_BOOL) co_bool(em, &r, e);
                    else co_num(em, &r, e);
                    /* only the FIRST declarator may carry a storage qualifier:
                     * C allows one, so `volatile int i=0, j=4;` is the 2nd-decl
                     * form (no repeat). */
                    char *vd = (di == 0) ? vol_decl_type(em, d->lhs->name, t, NULL) : NULL;
                    b_putf(&head, "%s %s = %s; ", vd ? vd : cmc_type_name(t), d->lhs->name, r.s);
                    free(vd); free(r.s);
                } else {
                    cmc_env_decl(&em->env, d->lhs->name, CT_DOUBLE, SYM_LOCAL);
                    char *ve = (di == 0) ? vol_decl_type(em, d->lhs->name, CT_DOUBLE, NULL) : NULL;
                    b_putf(&head, "%s %s = 0; ", ve ? ve : "double", d->lhs->name);
                    free(ve);
                }
            }
        } else {
            EStr e = emit_expr(em, n->init);
            b_put(&head, e.code); b_put(&head, "; ");
        }
    } else b_put(&head, "; ");
    /* by-ref capture: the update must live in the body so the shared cell can
     * be re-published right after it (the post-loop value is what JS exposes) */
    int defer_update = 0;
    const char *upd_text = NULL;
    if (n->init && n->init->kind == N_VAR && n->init->nstmts > 0 && n->update &&
        n->init->stmts[0]->lhs && n->init->stmts[0]->lhs->kind == N_IDENT &&
        n->init->stmts[0]->op == TK_VAR &&
        n->stmt && body_captures_name(em, n->stmt, n->init->stmts[0]->lhs->name)) {
        defer_update = 1;
        if (n->update->kind == N_UPDATE && n->update->lhs->kind == N_IDENT) {
            CmcSym *s = cmc_env_lookup(&em->env, n->update->lhs->name);
            char du[64];
            snprintf(du, sizeof du, "%s %s= 1", s ? s->cname : n->update->lhs->name,
                     n->update->op > 0 ? "+" : "-");
            upd_text = cmc_arena_strndup(em->ctx->arena, du, strlen(du));
        } else {
            EStr u = emit_expr(em, n->update);
            upd_text = cmc_arena_strndup(em->ctx->arena, u.code, strlen(u.code));
        }
    }
    if (n->test) {
        EStr c = emit_expr(em, n->test);
        Buf cond; b_init(&cond);
        co_bool(em, &cond, c);
        b_put(&head, cond.s);
        free(cond.s);
    }
    b_put(&head, "; ");
    if (n->update && !defer_update) {
        /* for-update: the value is discarded, so i++/i-- lower to i += 1 directly */
        if (n->update->kind == N_SEQ) {
            /* comma update: `i++, j--` -> both statements in the head */
            for (int ui = 0; ui < n->update->nstmts; ui++) {
                CmcNode *part = n->update->stmts[ui];
                if (ui) b_put(&head, ", ");
                if (part->kind == N_UPDATE && part->lhs->kind == N_IDENT) {
                    CmcSym *s = cmc_env_lookup(&em->env, part->lhs->name);
                    const char *t = s ? s->cname : part->lhs->name;
                    b_putf(&head, "%s %s= 1", t, part->op > 0 ? "+" : "-");
                } else {
                    EStr u = emit_expr(em, part);
                    b_put(&head, u.code);
                }
            }
        } else if (n->update->kind == N_UPDATE && n->update->lhs->kind == N_IDENT) {
            CmcSym *s = cmc_env_lookup(&em->env, n->update->lhs->name);
            const char *t = s ? s->cname : n->update->lhs->name;
            b_putf(&head, "%s %s= 1", t, n->update->op > 0 ? "+" : "-");
        } else {
            EStr u = emit_expr(em, n->update);
            b_put(&head, u.code);
        }
    }
    b_put(&head, ") {");
    flush_pre(em);
    /* A `var` loop variable captured by a closure is a SINGLE binding shared
     * by every closure (JS `var` semantics): the closure holds a pointer to
     * one cell that the loop keeps updating, instead of a per-iteration copy.
     * `let` keeps the snapshot (per-iteration) form, which is correct JS. */
    const char *cellvar = NULL;
    if (n->init && n->init->kind == N_VAR && n->init->nstmts > 0) {
        CmcNode *lvd = n->init->stmts[0];
        if (lvd->lhs && lvd->lhs->kind == N_IDENT && lvd->op == TK_VAR) {
            const char *lv = lvd->lhs->name;
            if (n->stmt && body_captures_name(em, n->stmt, lv) && em->ref_n < 8) {
                CmcSym *ls = cmc_env_lookup(&em->env, lv);
                CmcType lt = ls ? ls->type : CT_INT;
                cellvar = tmp_name(em, "cap");
                e_linef(em, "%s *%s = (%s *)CMC_ALLOC(sizeof(%s));",
                        cmc_type_name(lt), cellvar, cmc_type_name(lt), cmc_type_name(lt));
                em->ref_name[em->ref_n] = lv;
                em->ref_cell[em->ref_n] = cellvar;
                em->ref_n++;
            }
        }
    }
    e_line(em, head.s);
    free(head.s);
    em->indent++;
    emit_stmt(em, n->stmt);
    if (cellvar && !defer_update) {
        CmcSym *ls2 = cmc_env_lookup(&em->env, n->init->stmts[0]->lhs->name);
        e_linef(em, "*%s = %s;", cellvar, ls2 ? ls2->cname : n->init->stmts[0]->lhs->name);
    }
    if (cellvar && defer_update) {
        CmcSym *ls2 = cmc_env_lookup(&em->env, n->init->stmts[0]->lhs->name);
        /* publish this iteration's value, run the update, publish again: a
         * closure called after the loop sees the final value (JS `var`) */
        e_linef(em, "*%s = %s;", cellvar, ls2 ? ls2->cname : n->init->stmts[0]->lhs->name);
        e_linef(em, "%s;", upd_text);
        e_linef(em, "*%s = %s;", cellvar, ls2 ? ls2->cname : n->init->stmts[0]->lhs->name);
    }
    em->indent--;
    e_line(em, "}");
    if (scope_opened) e_line(em, "}");
    if (cellvar) em->ref_n--;
    /* the tier notice goes here: after the loop, once per entry, with the
     * statically known trip count. Cost on the hot path: nothing. */
    if (tjfn && tj_trip >= 0)
        e_linef(em, "mochi_tj_hot_loop_n(\"%s\", %lld);", tjfn, tj_trip);
}

void emit_forof(Emit *em, CmcNode *n) {
    EStr arr = emit_expr(em, n->test);
    flush_pre(em);
    const char *idx = tmp_name(em, "i");
    if (arr.type == CT_STR) {
        /* a string iterates its UTF-8 chars as single-char strings */
        cmc_env_decl(&em->env, n->left->name, CT_STR, SYM_LOCAL);
        e_linef(em, "for (size_t %s = 0; %s < strlen(%s); %s++) {", idx, idx, arr.code, idx);
        em->indent++;
        e_linef(em, "const char *%s = mochi_str_at(%s, (int)%s);", n->left->name, arr.code, idx);
        emit_stmt(em, n->stmt);
        em->indent--;
        e_line(em, "}");
        return;
    }
    cmc_env_decl(&em->env, n->left->name, CT_MOCHI_VAL, SYM_LOCAL);
    e_linef(em, "for (size_t %s = 0; %s < (%s)->len; %s++) {", idx, idx, arr.code, idx);
    em->indent++;
    e_linef(em, "mochi_val %s = (%s)->items[%s];", n->left->name, arr.code, idx);
    emit_stmt(em, n->stmt);
    em->indent--;
    e_line(em, "}");
}

void emit_forin(Emit *em, CmcNode *n) {
    EStr obj = emit_expr(em, n->test);
    flush_pre(em);
    const char *sname = obj.struct_name;
    if (!sname) { e_line(em, "(void)0;"); return; }
    cmc_env_decl(&em->env, n->left->name, CT_STR, SYM_LOCAL);
    const char *kl = tmp_name(em, "kl");
    const char *ki = tmp_name(em, "ki");
    ensure_keys_helpers(em, sname);
    e_linef(em, "mochi_array *%s = %s_keys(%s);", kl, sname, obj.code);
    e_linef(em, "for (size_t %s = 0; %s < (%s)->len; %s++) {", ki, ki, kl, ki);
    em->indent++;
    e_linef(em, "const char *%s = mochi_val_str(mochi_array_get(%s, %s));", n->left->name, kl, ki);
    emit_stmt(em, n->stmt);
    em->indent--;
    e_line(em, "}");
}

void emit_switch(Emit *em, CmcNode *n) {
    EStr disc = emit_expr(em, n->test);
    int first = 1;
    for (int i = 0; i < n->ncases; i++) {
        CmcNode *c = n->cases[i];
        CmcNode *t = n->case_tests[i];
        if (t) {
            EStr ce = emit_expr(em, t);
            Buf cond; b_init(&cond);
            if (disc.type == CT_STR || ce.type == CT_STR) {
                em->need_string = 1;
                b_putf(&cond, "strcmp(%s, %s) == 0", disc.code, ce.code);
            } else {
                b_putf(&cond, "(%s == %s)", disc.code, ce.code);
            }
            e_linef(em, "%sif (%s) {", first ? "" : "} else ", cond.s);
            free(cond.s);
        } else {
            e_linef(em, "%s{", first ? "" : "} else ");
        }
        first = 0;
        em->indent++;
        for (int j = 0; j < c->nstmts; j++) {
            if (c->stmts[j]->kind == N_BREAK) continue;
            emit_stmt(em, c->stmts[j]);
        }
        em->indent--;
    }
    if (!first) e_line(em, "}");
}
