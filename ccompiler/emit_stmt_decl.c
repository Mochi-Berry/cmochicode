/*
 * emit_stmt_decl.c — declarations: destructuring, var/let/const.
 *
 * Split out of the former monolithic emit_stmt.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_stmt_parts.h"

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
