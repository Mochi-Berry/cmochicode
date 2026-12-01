/* emit_stmt.c — statement emitters (var/if/for/forin/forof/switch/block).
 * Part of the stage-4 C99 emitter. */
#include "emit_internal.h"

void uninit_record(Emit *em, const char *name) {
    if (!name) return;
    for (int i = 0; i < em->u_n; i++)
        if (strcmp(em->u_names[i], name) == 0) return;
    if (em->u_n < 128) { em->u_names[em->u_n] = name; em->u_types[em->u_n] = CT_UNKNOWN; em->u_n++; }
}

CmcType uninit_type(Emit *em, const char *name) {
    for (int i = 0; i < em->u_n; i++)
        if (strcmp(em->u_names[i], name) == 0) return em->u_types[i];
    return CT_UNKNOWN;
}

void uninit_set(Emit *em, const char *name, CmcType t) {
    for (int i = 0; i < em->u_n; i++)
        if (strcmp(em->u_names[i], name) == 0 && em->u_types[i] == CT_UNKNOWN) em->u_types[i] = t;
}

void uninit_collect(Emit *em, CmcNode *s) {
    if (!s) return;
    switch (s->kind) {
        case N_VAR:
            for (int i = 0; i < s->nstmts; i++) {
                CmcNode *dcl = s->stmts[i];
                if (dcl->lhs && dcl->lhs->kind == N_IDENT &&
                    (dcl->rhs == NULL || dcl->rhs->kind == N_NULL || dcl->rhs->kind == N_UNDEF))
                    uninit_record(em, dcl->lhs->name);
            }
            break;
        case N_IF:  uninit_collect(em, s->cons); uninit_collect(em, s->alt); break;
        case N_WHILE: case N_DOWHILE: uninit_collect(em, s->stmt); break;
        case N_FOR: uninit_collect(em, s->init); uninit_collect(em, s->stmt); break;
        case N_FOROF: uninit_collect(em, s->stmt); break;
        case N_BLOCK: for (int i = 0; i < s->nstmts; i++) uninit_collect(em, s->stmts[i]); break;
        case N_SWITCH: for (int i = 0; i < s->ncases; i++) uninit_collect(em, s->cases[i]); break;
        default: break;
    }
}

void uninit_resolve(Emit *em, CmcNode *s) {
    if (!s) return;
    if (s->kind == N_EXPRSTMT && s->lhs && s->lhs->kind == N_ASSIGN &&
        s->lhs->lhs && s->lhs->lhs->kind == N_IDENT && s->lhs->rhs &&
        /* a conditional assign (??=, &&=, ||=) does NOT guarantee the variable
         * gets a new value, so it must not refine a null/undefined-initialised
         * variable into a numeric type — the nullish-ness has to survive. */
        s->lhs->op != TK_NULLISHEQ && s->lhs->op != TK_ANDEQ && s->lhs->op != TK_OREQ)
        uninit_set(em, s->lhs->lhs->name, cmc_type_of(em->ctx, &em->env, s->lhs->rhs));
    switch (s->kind) {
        case N_IF:  uninit_resolve(em, s->cons); uninit_resolve(em, s->alt); break;
        case N_WHILE: case N_DOWHILE: uninit_resolve(em, s->stmt); break;
        case N_FOR: uninit_resolve(em, s->init); uninit_resolve(em, s->test); uninit_resolve(em, s->update); uninit_resolve(em, s->stmt); break;
        case N_FOROF: uninit_resolve(em, s->stmt); break;
        case N_BLOCK: for (int i = 0; i < s->nstmts; i++) uninit_resolve(em, s->stmts[i]); break;
        case N_SWITCH: for (int i = 0; i < s->ncases; i++) uninit_resolve(em, s->cases[i]); break;
        default: break;
    }
}

/* ---- int accumulator promotion (JS number overflow safety) ----
 * `let sum = 0; for (...) sum += i` overflows a 32-bit int (JS numbers are
 * exact to 2^53). Any local declared from an int literal that is later used
 * as `+=`/`-=`/`*=`/`++`/`--` LHS is promoted to int64_t so sums like
 * 1e6*1e6/2 = 5e11 stay exact instead of wrapping to 1783293664. */
static const char *g_acc64[512];
static int g_acc64_n = 0;
static int is_acc64(const char *name) {
    if (!name) return 0;
    for (int i = 0; i < g_acc64_n; i++) if (strcmp(g_acc64[i], name) == 0) return 1;
    return 0;
}
static void acc64_add(const char *name) {
    if (!name || is_acc64(name)) return;
    if (g_acc64_n < 512) g_acc64[g_acc64_n++] = name;
}
static void collect_acc64(CmcNode *s) {
    if (!s) return;
    if (s->kind == N_EXPRSTMT && s->lhs) { collect_acc64(s->lhs); return; }
    if (s->kind == N_ASSIGN && s->lhs && s->lhs->kind == N_IDENT &&
        (s->op == TK_PLUSEQ || s->op == TK_MINUSEQ || s->op == TK_STAREQ))
        acc64_add(s->lhs->name);
    if (s->kind == N_UPDATE && s->lhs && s->lhs->kind == N_IDENT) acc64_add(s->lhs->name);
    switch (s->kind) {
        case N_IF: collect_acc64(s->cons); collect_acc64(s->alt); break;
        case N_WHILE: case N_DOWHILE: collect_acc64(s->stmt); break;
        case N_FOR: collect_acc64(s->init); collect_acc64(s->test); collect_acc64(s->update); collect_acc64(s->stmt); break;
        case N_FOROF: collect_acc64(s->stmt); break;
        case N_BLOCK: for (int i = 0; i < s->nstmts; i++) collect_acc64(s->stmts[i]); break;
        case N_SWITCH: for (int i = 0; i < s->ncases; i++) collect_acc64(s->cases[i]); break;
        default: break;
    }
}
void uninit_prepass(Emit *em, CmcNode *block) {
    em->u_n = 0;
    g_acc64_n = 0;
    collect_acc64(block);
    uninit_collect(em, block);
    uninit_resolve(em, block);
}

/* ---------------------- statements ---------------------- */

/* names assigned (or updated) inside any try/catch subtree of this function.
 * Per C rules, an automatic object modified between setjmp and longjmp has an
 * indeterminate value afterwards unless it is volatile — so these locals must
 * live in memory, not in a register, or the catch branch reads a stale value. */
static void vol_collect_assign(CmcNode *n, const char **names, int *cnt) {
    if (!n) return;
    switch (n->kind) {
        case N_ASSIGN:
            if (n->lhs && n->lhs->kind == N_IDENT) {
                for (int i = 0; i < *cnt; i++) if (strcmp(names[i], n->lhs->name) == 0) break;
                if (*cnt < 64) {
                    int dup = 0; for (int i = 0; i < *cnt; i++) if (strcmp(names[i], n->lhs->name) == 0) dup = 1;
                    if (!dup) names[(*cnt)++] = n->lhs->name;
                }
            }
            vol_collect_assign(n->lhs, names, cnt);
            vol_collect_assign(n->rhs, names, cnt);
            return;
        case N_UPDATE:
            if (n->lhs && n->lhs->kind == N_IDENT && *cnt < 64) {
                int dup = 0; for (int i = 0; i < *cnt; i++) if (strcmp(names[i], n->lhs->name) == 0) dup = 1;
                if (!dup) names[(*cnt)++] = n->lhs->name;
            }
            return;
        case N_BLOCK: for (int i = 0; i < n->nstmts; i++) vol_collect_assign(n->stmts[i], names, cnt); return;
        case N_IF:  vol_collect_assign(n->test, names, cnt); vol_collect_assign(n->cons, names, cnt); vol_collect_assign(n->alt, names, cnt); return;
        case N_WHILE: case N_DOWHILE: case N_FOROF:
            vol_collect_assign(n->test, names, cnt); vol_collect_assign(n->stmt, names, cnt); return;
        case N_FOR:
            vol_collect_assign(n->init, names, cnt); vol_collect_assign(n->test, names, cnt);
            vol_collect_assign(n->update, names, cnt); vol_collect_assign(n->stmt, names, cnt); return;
        case N_VAR: for (int i = 0; i < n->nstmts; i++) vol_collect_assign(n->stmts[i], names, cnt); return;
        case N_EXPRSTMT: vol_collect_assign(n->lhs, names, cnt); return;
        case N_RETURN: vol_collect_assign(n->lhs, names, cnt); return;
        case N_CALL:
            if (n->obj) vol_collect_assign(n->obj, names, cnt);
            for (int i = 0; i < n->nargs; i++) vol_collect_assign(n->args[i], names, cnt);
            return;
        case N_MEMBER: vol_collect_assign(n->obj, names, cnt); return;
        case N_TRY:  vol_collect_assign(n->stmt, names, cnt); vol_collect_assign(n->alt, names, cnt); return;
        case N_FUNC: case N_CLASS: case N_ARROW: return;  /* separate function, own frame */
        default: return;
    }
}
void vol_pass(Emit *em, CmcNode *block) {
    em->vol_n = 0;
    vol_collect_assign(block, em->vol_names, &em->vol_n);
}
static int is_vol(Emit *em, const char *name) {
    for (int i = 0; i < em->vol_n; i++) if (strcmp(em->vol_names[i], name) == 0) return 1;
    return 0;
}
/* the declaration type text for a volatile local (NULL = not volatile) */
static char *vol_decl_type(Emit *em, const char *name, CmcType t, const char *sname) {
    if (!name || !is_vol(em, name)) return NULL;
    if (t == CT_STR) { char *r = malloc(32); strcpy(r, "const char * volatile"); return r; }
    if (t == CT_ARR) { char *r = malloc(32); strcpy(r, "mochi_array * volatile"); return r; }
    if (t == CT_OBJ || t == CT_NULL || t == CT_UNDEF) {
        Buf b; b_init(&b);
        if (t == CT_OBJ && sname) b_putf(&b, "struct %s * volatile", sname); else b_put(&b, "void * volatile");
        return b.s;
    }
    Buf b; b_init(&b);
    b_putf(&b, "volatile %s", cmc_type_name(t));
    return b.s;
}

/* ---------- destructuring ----------
 * `let [a, , b] = xs`, `let {a, b = 2} = o`, `[a, b] = xs` (assignment)
 * all go through here. Array patterns keep the element INDEX so a hole
 * consumes a position, `...r` collects the remainder, `x = def` applies a
 * default, and a nested pattern recurses. Object patterns read the static
 * shape field; a key the shape does not have is `undefined`, not 0 — JS
 * prints `undefined` for it. */
static void dst_obj(Emit *em, CmcNode *t, EStr src, int declare) {
    const char *sname = src.struct_name;
    for (int j = 0; j < t->ndpat; j++) {
        const char *key = t->dpat_keys[j]->str;
        CmcNode *val = t->dpat_vals[j];
        CmcNode *dv = NULL;
        if (val->kind == N_ASSIGN) { dv = val->rhs; val = val->lhs; } /* default value */
        if (val->kind != N_IDENT) continue;
        const char *ft = sname ? cmc_struct_field_type(sname, key) : NULL;
        CmcSym *ex = cmc_env_lookup(&em->env, val->name);
        const char *nm = ex ? ex->cname : val->name;
        if (!ft) {
            /* the shape has no such field: JS reads `undefined` */
            if (declare) {
                cmc_env_decl(&em->env, val->name, CT_MOCHI_VAL, SYM_LOCAL);
                e_linef(em, "mochi_val %s = mochi_undef();", val->name);
            } else if (ex) {
                if (ex->type == CT_MOCHI_VAL) e_linef(em, "%s = mochi_undef();", nm);
                else if (ex->type == CT_STR) e_linef(em, "%s = NULL;", nm);
                else if (ex->type == CT_ARR || ex->type == CT_OBJ) e_linef(em, "%s = NULL;", nm);
                else e_linef(em, "%s = 0;", nm);
            }
            if (dv) {
                EStr de = emit_expr(em, dv);
                Buf v; b_init(&v); co_box(&v, de);
                if (declare) e_linef(em, "%s = %s;", val->name, v.s);
                else if (ex && ex->type == CT_MOCHI_VAL) e_linef(em, "%s = %s;", nm, v.s);
                free(v.s);
            }
            continue;
        }
        CmcType vt = CT_DOUBLE;
        if (strcmp(ft, "int") == 0) vt = CT_INT;
        else if (strcmp(ft, "int64_t") == 0) vt = CT_INT64;
        else if (strcmp(ft, "double") == 0) vt = CT_DOUBLE;
        else if (strcmp(ft, "const char *") == 0) vt = CT_STR;
        else if (strcmp(ft, "mochi_array *") == 0) vt = CT_ARR;
        else if (strcmp(ft, "mochi_val") == 0) vt = CT_MOCHI_VAL;
        if (declare) {
            cmc_env_decl(&em->env, val->name, vt, SYM_LOCAL);
            e_linef(em, "%s %s = %s->%s;", ft, val->name, src.code, key);
        } else {
            /* assignment into an existing binding. A struct field is a native
             * C value; box it only when the target binding is boxed. */
            if (ex && ex->type == CT_MOCHI_VAL) {
                size_t n = strlen(src.code) + strlen(key) + 4;
                char *fc = (char *)cmc_arena_alloc(em->ctx->arena, n);
                snprintf(fc, n, "%s->%s", src.code, key);
                EStr fe; memset(&fe, 0, sizeof fe);
                fe.code = fc; fe.type = vt;
                Buf v; b_init(&v); co_box(&v, fe);
                e_linef(em, "%s = %s;", nm, v.s);
                free(v.s);
            } else {
                e_linef(em, "%s = %s->%s;", nm, src.code, key);
            }
        }
        /* best-effort default: a struct field is 0 / NULL when absent */
        if (dv) {
            EStr dvv = emit_expr(em, dv);
            if (vt == CT_STR)
                e_linef(em, "if (!%s) %s = (const char *)%s;", nm, nm, dvv.code);
            else if (vt == CT_ARR || vt == CT_OBJ)
                e_linef(em, "if (!%s) %s = %s;", nm, nm, dvv.code);
            else
                e_linef(em, "if (%s == 0) %s = %s;", nm, nm, dvv.code);
        }
    }
}

/* Write one value into an already-declared binding of its real C type.
 * Destructuring reads `mochi_val`, so an assignment target that is a native
 * `int`/`double`/`const char *` needs the conversion — without it the
 * generated C does not even compile. */
static void dst_store(Emit *em, const char *nm, CmcType ty, const char *vex) {
    Buf c; b_init(&c);
    if (ty == CT_MOCHI_VAL)        b_put(&c, vex);
    else if (ty == CT_STR)         b_putf(&c, "mochi_val_str(%s)", vex);
    else if (ty == CT_ARR)         b_putf(&c, "(mochi_array *)((%s).p)", vex);
    else if (ty == CT_OBJ)         b_putf(&c, "((%s).p)", vex);
    else if (ty == CT_INT64)       b_putf(&c, "(int64_t)mochi_val_num(%s)", vex);
    else if (ty == CT_INT)         b_putf(&c, "(int)mochi_val_num(%s)", vex);
    else                          b_putf(&c, "mochi_val_num(%s)", vex);
    e_linef(em, "%s = %s;", nm, c.s);
    free(c.s);
}

static void dst_arr(Emit *em, CmcNode *t, EStr src, int declare) {
    for (int j = 0; j < t->nelems; j++) {
        CmcNode *el = t->elems[j];
        if (el == NULL) continue;                    /* a hole consumes a position */
        CmcNode *dv = NULL;
        if (el->kind == N_ASSIGN) { dv = el->rhs; el = el->lhs; }   /* default value */
        if (el->is_spread && el->kind == N_IDENT) {
            /* `...r` collects the remainder (JS forbids anything after it) */
            if (declare) {
                cmc_env_decl(&em->env, el->name, CT_ARR, SYM_LOCAL);
                e_linef(em, "mochi_array *%s = mochi_array_slice(%s, %d, (int)((%s)->len));",
                        el->name, src.code, j, src.code);
            } else {
                CmcSym *s = cmc_env_lookup(&em->env, el->name);
                e_linef(em, "%s = mochi_array_slice(%s, %d, (int)((%s)->len));",
                        s ? s->cname : el->name, src.code, j, src.code);
            }
            break;
        }
        if (el->kind == N_DESTRUCT_ARR) {
            /* nested pattern `[a, [b, c]]`: take this slot as an array,
             * then recurse into it */
            const char *rt = tmp_name(em, "n");
            const char *rv = tmp_name(em, "rn");
            e_linef(em, "mochi_val %s = mochi_array_get(%s, %d);", rv, src.code, j);
            e_linef(em, "mochi_array *%s = (mochi_array *)((%s).p);", rt, rv);
            EStr inner; memset(&inner, 0, sizeof inner);
            inner.code = rt; inner.type = CT_ARR;
            dst_arr(em, el, inner, declare);
            continue;
        }
        if (el->kind != N_IDENT) continue;            /* other pattern: not lowered */
        CmcSym *ex = cmc_env_lookup(&em->env, el->name);
        const char *nm = ex ? ex->cname : el->name;
        if (declare) {
            cmc_env_decl(&em->env, el->name, CT_MOCHI_VAL, SYM_LOCAL);
            e_linef(em, "mochi_val %s = mochi_array_get(%s, %d);", el->name, src.code, j);
            if (dv) {
                EStr de = emit_expr(em, dv);
                Buf v; b_init(&v); co_box(&v, de);
                e_linef(em, "if ((%s).t == 6 || (%s).t == 3) %s = %s;",
                        el->name, el->name, el->name, v.s);
                free(v.s);
            }
        } else {
            /* read through a temp so the default check works on the boxed
             * value, then store with the target's own C type */
            const char *vn = tmp_name(em, "v");
            e_linef(em, "mochi_val %s = mochi_array_get(%s, %d);", vn, src.code, j);
            if (dv) {
                EStr de = emit_expr(em, dv);
                Buf v; b_init(&v); co_box(&v, de);
                e_linef(em, "if ((%s).t == 6 || (%s).t == 3) %s = %s;", vn, vn, vn, v.s);
                free(v.s);
            }
            dst_store(em, nm, ex ? ex->type : CT_MOCHI_VAL, vn);
        }
    }
}
void emit_destructure(Emit *em, CmcNode *target, EStr src, int declare) {
    if (target->kind == N_DESTRUCT_OBJ) dst_obj(em, target, src, declare);
    else dst_arr(em, target, src, declare);
}

void emit_var_decl(Emit *em, CmcNode *n) {
    for (int i = 0; i < n->nstmts; i++) {
        CmcNode *d = n->stmts[i];
        CmcNode *target = d->lhs;
        if (target->kind == N_DESTRUCT_OBJ || target->kind == N_DESTRUCT_ARR) {
            EStr src = d->rhs ? emit_expr(em, d->rhs) : estr("0", CT_NULL, 0, 0, NULL);
            flush_pre(em);
            emit_destructure(em, target, src, 1);
            continue;
        }

        if (target->kind != N_IDENT) continue;
        const char *name = target->name;
        if (d->rhs == NULL) {
            CmcType t = uninit_type(em, name);
            cmc_env_decl(&em->env, name, t, SYM_LOCAL);
            char *va = vol_decl_type(em, name, t, NULL);
            if (va) { e_linef(em, "%s %s = %s;", va, name, t == CT_STR ? "NULL" : (t == CT_OBJ ? "NULL" : "0")); free(va); }
            else if (t == CT_STR) e_linef(em, "const char *%s = NULL;", name);
            else e_linef(em, "double %s = 0;", name);
            continue;
        }
        if (d->rhs->kind == N_CALL && d->rhs->obj && d->rhs->obj->kind == N_IDENT &&
            d->rhs->obj->name && strcmp(d->rhs->obj->name, "ffi") == 0 &&
            d->rhs->nargs >= 3 && d->rhs->args[0]->kind == N_STR &&
            d->rhs->args[1]->kind == N_STR && d->rhs->args[2]->kind == N_STR) {
            const char *file = d->rhs->args[0]->str;
            const char *symnm = d->rhs->args[1]->str;
            const char *sig = d->rhs->args[2]->str;
            CmcType rt, at[16]; int na = 0;
            cmc_ffi_parse_sig(sig, &rt, at, 16, &na);
            CmcSym *fs = cmc_env_decl(&em->env, name, rt, SYM_FUNC);
            fs->native_file = cmc_arena_strndup(em->ctx->arena, file, strlen(file));
            fs->native_sym = cmc_arena_strndup(em->ctx->arena, symnm, strlen(symnm));
            fs->native_sig = cmc_arena_strndup(em->ctx->arena, sig, strlen(sig));
            cmc_ffi_emit_decl(em, fs->cname, sig);
            Buf st; b_init(&st);
            cmc_ffi_emit_bind_stmts(em, &st, fs->cname, file, symnm);
            e_linef(em, "%s", st.s);
            free(st.s);
            continue;
        }
        EStr e = emit_expr(em, d->rhs);
        flush_pre(em);
        if (d->rhs->kind == N_ARROW && !arrow_captures(em, d->rhs)) {
            /* `const f = (a,b=10) => ...` — f aliases the generated function.
             * emit_arrow returns a box expression `mochi_fn_box_n(__shim_FN,
             * NULL, "FN")`; extract FN so `f(...)` calls the C function
             * directly rather than through the box value. */
            CmcSym *fs = cmc_env_decl(&em->env, name, fn_return_type(d->rhs), SYM_FUNC);
            fs->func_node = d->rhs;
            const char *sh = strstr(e.code, "__shim_");
            if (sh) {
                sh += 7;
                const char *q = strchr(sh, ',');
                if (q) {
                    size_t fl = (size_t)(q - sh);
                    char *fn = (char *)malloc(fl + 1);
                    memcpy(fn, sh, fl); fn[fl] = 0;
                    fs->cname = fn;
                }
            }
            continue;
        }
        /* `let x = null/undefined` with NO later definite assignment (only
         * conditional ??= etc.) stays dynamic: a mochi_val can hold null then
         * a number then null again, and ??= must test the actual tag. */
        if ((d->rhs->kind == N_NULL || d->rhs->kind == N_UNDEF) && uninit_type(em, name) == CT_UNKNOWN) {
            cmc_env_decl(&em->env, name, CT_MOCHI_VAL, SYM_LOCAL);
            e_linef(em, "mochi_val %s = %s;", name, d->rhs->kind == N_NULL ? "mochi_null()" : "mochi_undef()");
            continue;
        }
        /* `var x = null/undefined` with a later assignment: use the resolved type. */
        if ((d->rhs->kind == N_NULL || d->rhs->kind == N_UNDEF) && uninit_type(em, name) != CT_UNKNOWN) {
            CmcType rt = uninit_type(em, name);
            cmc_env_decl(&em->env, name, rt, SYM_LOCAL);
            char *vb = vol_decl_type(em, name, rt, NULL);
            if (vb) { e_linef(em, "%s %s = %s;", vb, name, rt == CT_STR || rt == CT_OBJ ? "NULL" : "0"); free(vb); }
            else if (rt == CT_STR) e_linef(em, "const char *%s = NULL;", name);
            else if (rt == CT_OBJ) e_linef(em, "void *%s = NULL;", name);
            else e_linef(em, "double %s = 0;", name);
            continue;
        }
        CmcType t = e.type;
        if (t == CT_UNDEF || t == CT_VOID) t = CT_DOUBLE;
        if (t == CT_UNKNOWN) t = CT_DOUBLE;
        if (t == CT_INT && is_acc64(name)) t = CT_INT64;   /* sum += i in a loop */
        CmcSym *s = cmc_env_decl(&em->env, name, t, SYM_LOCAL);
        s->struct_name = e.struct_name;
        if (t == CT_ARR) {
            CmcType et = cmc_expr_elem_type(em, d->rhs);
            if (et != CT_UNKNOWN) s->elem_type = et;
        }
        s->heap = (t == CT_OBJ || t == CT_ARR) ? 1 : 0;
        Buf r; b_init(&r);
        switch (t) {
            case CT_STR: co_str(em, &r, e); break;
            case CT_BOOL: co_bool(em, &r, e); break;
            case CT_INT: case CT_INT64: case CT_DOUBLE: co_num(em, &r, e); break;
            case CT_MOCHI_VAL: b_put(&r, e.code); break;
            case CT_OBJ: b_putf(&r, "(%s)", e.code); break;
            case CT_ARR: b_putf(&r, "(%s)", e.code); break;
            default: b_put(&r, e.code);
        }
        /* object/array values keep their concrete struct type, not void* */
        char *vc = vol_decl_type(em, name, t, e.struct_name);
        if (vc) { e_linef(em, "%s %s = %s;", vc, name, r.s); free(vc); }
        else if (t == CT_OBJ && e.struct_name)
            e_linef(em, "struct %s * %s = %s;", e.struct_name, name, r.s);
        else
            e_linef(em, "%s %s = %s;", cmc_type_name(t), name, r.s);
        free(r.s);
    }
}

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

void emit_for(Emit *em, CmcNode *n) {
    Buf head; b_init(&head);
    /* @mochi.hint: hot_loop — marks a loop the JIT may tier up; the .mbcc/.c
     * output carries this comment so MochiTurboJ can find hot paths without
     * re-parsing the source. */
    b_put(&head, "// @mochi.hint: hot_loop\n");
    b_put(&head, "for (");
    if (n->init) {
        if (n->init->kind == N_VAR) {
            CmcNode *d = n->init->stmts[0];
            if (d->rhs) {
                EStr e = emit_expr(em, d->rhs);
                CmcType t = e.type;
                if (t == CT_UNDEF || t == CT_UNKNOWN) t = CT_INT;
                cmc_env_decl(&em->env, d->lhs->name, t, SYM_LOCAL);
                Buf r; b_init(&r);
                if (t == CT_STR) co_str(em, &r, e);
                else if (t == CT_BOOL) co_bool(em, &r, e);
                else co_num(em, &r, e);
                char *vd = vol_decl_type(em, d->lhs->name, t, NULL);
                b_putf(&head, "%s %s = %s; ", vd ? vd : cmc_type_name(t), d->lhs->name, r.s);
                free(vd); free(r.s);
            } else {
                cmc_env_decl(&em->env, d->lhs->name, CT_DOUBLE, SYM_LOCAL);
                char *ve = vol_decl_type(em, d->lhs->name, CT_DOUBLE, NULL);
                b_putf(&head, "%s %s = 0; ", ve ? ve : "double", d->lhs->name);
                free(ve);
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
        if (n->update->kind == N_UPDATE && n->update->lhs->kind == N_IDENT) {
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
    if (cellvar) em->ref_n--;
}

void emit_forof(Emit *em, CmcNode *n) {
    EStr arr = emit_expr(em, n->test);
    flush_pre(em);
    cmc_env_decl(&em->env, n->left->name, CT_MOCHI_VAL, SYM_LOCAL);
    const char *idx = tmp_name(em, "i");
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

void emit_stmt(Emit *em, CmcNode *n) {
    flush_pre(em);
    switch (n->kind) {
        case N_VAR: emit_var_decl(em, n); break;
        case N_FUNC: break; /* hoisted above main() */
        case N_CLASS: break; /* hoisted above main() */
        case N_IF: emit_if(em, n); break;
        case N_WHILE: emit_while(em, n); break;
        case N_DOWHILE: {
            e_line(em, "do {");
            em->indent++;
            emit_stmt(em, n->stmt);
            em->indent--;
            EStr c = emit_expr(em, n->test);
            Buf cond; b_init(&cond);
            co_bool(em, &cond, c);
            e_linef(em, "} while (%s);", cond.s);
            free(cond.s);
            break;
        }
        case N_FOR: emit_for(em, n); break;
        case N_FOROF: emit_forof(em, n); break;
        case N_FORIN: emit_forin(em, n); break;
        case N_RETURN: {
            if (n->lhs) {
                EStr e = emit_expr(em, n->lhs);
                Buf r; b_init(&r);
                if (e.type == CT_STR) co_str(em, &r, e);
                else if (e.type == CT_BOOL) co_bool(em, &r, e);
                else if (cmc_is_numeric(e.type)) co_num(em, &r, e);
                else b_put(&r, e.code);
                /* pre-lines generated BY the return expression (argv arrays
                 * for boxed calls) must land before the return statement */
                flush_pre(em);
                for (int ti = 0; ti < em->try_depth; ti++) e_line(em, "mochi_try_pop();");
                e_linef(em, "return %s;", r.s);
                free(r.s);
            } else {
                for (int ti = 0; ti < em->try_depth; ti++) e_line(em, "mochi_try_pop();");
                e_line(em, "return;");
            };
            break;
        }
        case N_BREAK: e_line(em, "break;"); break;
        case N_CONTINUE: e_line(em, "continue;"); break;
        case N_BLOCK: emit_block(em, n); break;
        case N_SWITCH: emit_switch(em, n); break;
        case N_THROW: {
            /* real unwinding: longjmp to the innermost live try frame */
            EStr e = emit_expr(em, n->lhs);
            Buf r; b_init(&r);
            co_str(em, &r, e);
            e_linef(em, "mochi_throw(%s);", r.s);
            free(r.s);
            break;
        }
        case N_TRY: {
            /* try { ... } catch (e) { ... } finally { ... }
             * setjmp MUST be inline here: a longjmp into a frame that has
             * already returned is UB, so the buffer is a local of this very
             * function and only registered with the runtime frame stack.
             * finally runs after both try and catch, always (unless throw). */
            CmcNode *fin = n->cons;   /* the finally block (parse.c) */
            e_linef(em, "{");
            const char *jb = tmp_name(em, "jb");
            e_linef(em, "MochiJmpBuf %s;", jb);
            e_linef(em, "if (cmc_setjmp(%s) == 0) {", jb);
            em->indent++;
            e_linef(em, "mochi_try_push(&%s);", jb);
            em->try_depth++;
            emit_stmt(em, n->stmt);
            em->try_depth--;
            e_line(em, "mochi_try_pop();");
            em->indent--;
            e_line(em, "} else {");
            em->indent++;
            e_line(em, "mochi_try_pop();");   /* the throw did not pop for us */
            if (n->alt) {
                if (n->third && n->third->kind == N_IDENT) {
                    cmc_env_decl(&em->env, n->third->name, CT_STR, SYM_LOCAL);
                    e_linef(em, "const char *%s = mochi_last_thrown ? mochi_last_thrown : \"\";", n->third->name);
                }
                emit_stmt(em, n->alt);
            }
            em->indent--;
            e_line(em, "}");
            e_line(em, "}");
            /* finally block runs after both try and catch always */
            if (fin) {
                emit_stmt(em, fin);
            }
            break;
        }
        case N_EXPRSTMT: {
            EStr e = emit_expr(em, n->lhs);
            flush_pre(em);
            if (e.type != CT_VOID && e.type != CT_UNDEF) {
                e_linef(em, "(void)(%s);", e.code);
            }
            break;
        }
        default: break;
    }
}

/* ---------------------- function analysis ---------------------- */
