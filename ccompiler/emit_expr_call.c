/*
 * emit_expr_call.c — call sites: member calls, mochi calls, stored fn calls.
 *
 * Split out of the former monolithic emit_expr.c; behaviour is
 * unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_expr_parts.h"

static void emit_assign_helper(Emit *em, const char *ss, const char *ts) {
    char pair[192]; snprintf(pair, sizeof pair, "%s|%s", ss, ts);
    for (int i = 0; i < em->asg_n; i++)
        if (strcmp(em->asg_pairs[i], pair) == 0) return;
    if (em->asg_n < 64) em->asg_pairs[em->asg_n++] = cmc_arena_strndup(em->ctx->arena, pair, strlen(pair));
    int tgt_dk = cmc_dk_is(ts);
    if (tgt_dk) ensure_dk_helpers(em, ts);
    Buf g; b_init(&g);
    b_putf(&g, "static void %s_into_%s(struct %s *t, const struct %s *s) {\n", ss, ts, ts, ss);
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(ss, f);
        if (!fn) break;
        const char *tft = cmc_struct_field_type(ts, fn);
        CmcType sk = cmc_struct_field_kind(ss, fn);
        Buf rhs; b_init(&rhs); b_putf(&rhs, "s->%s", fn);
        if (tft) {
            CmcType tk = cmc_struct_field_kind(ts, fn);
            if (tk == CT_MOCHI_VAL) { char *bx = dk_box(sk, rhs.s); b_putf(&g, "    t->%s = %s;\n", fn, bx); free(bx); }
            else if (sk == CT_MOCHI_VAL) { b_putf(&g, "    t->%s = %s;\n", fn, dk_unbox(tk)); }
            else if (tk == CT_STR && sk == CT_STR) b_putf(&g, "    t->%s = s->%s;\n", fn, fn);
            else if (cmc_is_numeric(tk) && cmc_is_numeric(sk)) b_putf(&g, "    t->%s = (%s)s->%s;\n", fn, cmc_type_name(tk), fn);
            else if (tk == CT_BOOL) b_putf(&g, "    t->%s = s->%s ? 1 : 0;\n", fn, fn);
            else b_putf(&g, "    t->%s = s->%s;\n", fn, fn);
        } else if (tgt_dk) {
            char *bx = dk_box(sk, rhs.s);
            b_putf(&g, "    %s_set(t, \"%s\", %s);\n", ts, fn, bx);
            free(bx);
        }
        free(rhs.s);
    }
    if (cmc_dk_is(ss) && tgt_dk)
        b_putf(&g, "    if (s->extra) for (MochiMapEntry *e = s->extra->head; e; e = e->next)\n        %s_set(t, e->key, e->val);\n", ts);
    b_put(&g, "}\n\n");
    b_put(&em->fn_extra, g.s);
    free(g.s);
}

/* call a boxed function value: build a mochi_val argv[] pre-line and
 * dispatch through mochi_call (runtime tag t=5). */
void emit_mochi_call(Emit *em, Buf *b, const char *fnv, CmcNode *n, EStr *args) {
    const char *av = tmp_name(em, "argv");
    Buf mk; b_init(&mk);
    b_putf(&mk, "mochi_val %s[%d];", av, n->nargs ? n->nargs : 1);
    e_preline(em, mk.s); free(mk.s);
    for (int i = 0; i < n->nargs; i++) {
        Buf v; b_init(&v); co_box(&v, args[i]);
        Buf st; b_init(&st);
        b_putf(&st, "%s[%d] = %s;", av, i, v.s);
        e_preline(em, st.s); free(st.s); free(v.s);
    }
    b_putf(b, "mochi_call(%s, %d, %s)", fnv, n->nargs, av);
}

/* call through a stored function value (arr[i](...), obj.fn(...) where the
 * value is a boxed function): dispatch via mochi_call. */
EStr emit_stored_fn_call(Emit *em, CmcNode *n, EStr o) {
    EStr *args = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
    for (int i = 0; i < n->nargs; i++) args[i] = emit_expr(em, n->args[i]);
    Buf b; b_init(&b);
    emit_mochi_call(em, &b, o.code, n, args);
    free(args);
    return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
}

EStr emit_call(Emit *em, CmcNode *n) {
    CmcNode *callee = n->obj;
    if (n->is_new) return emit_new(em, n); /* `new Ctor(...)` */
    if (callee->kind == N_CALL && callee->obj && callee->obj->kind == N_IDENT &&
        callee->obj->name && strcmp(callee->obj->name, "ffi") == 0 &&
        callee->nargs >= 3 && callee->args[0]->kind == N_STR &&
        callee->args[1]->kind == N_STR && callee->args[2]->kind == N_STR) {
        const char *file = callee->args[0]->str;
        const char *sym = callee->args[1]->str;
        const char *sig = callee->args[2]->str;
        CmcType rt, at[16]; int na = 0;
        cmc_ffi_parse_sig(sig, &rt, at, 16, &na);
        const char *fn = tmp_name(em, "nat");
        cmc_ffi_emit_decl(em, fn, sig);
        Buf st; b_init(&st);
        cmc_ffi_emit_bind_stmts(em, &st, fn, file, sym);
        e_preline(em, st.s); free(st.s);
        EStr *args = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
        for (int i = 0; i < n->nargs; i++) args[i] = emit_expr(em, n->args[i]);
        Buf b; b_init(&b);
        b_putf(&b, "%s(", fn);
        cmc_ffi_emit_args(em, &b, sig, args, n->nargs);
        b_put(&b, ")");
        free(args);
        return estr(b.s, rt, 0, rt == CT_STR ? 1 : 0, NULL);
    }
    /* IIFE: `(function(x){...})(v)` / `((x)=>...)(v)`. emit_arrow emits a
     * BOXED callable (mochi_val, tag t=5), which is not a C function pointer —
     * calling it directly is "called object is not a function". Route through
     * the same runtime dispatch the stored-function path uses. */
    if (callee->kind == N_ARROW || callee->kind == N_FUNC) {
        EStr fnv = emit_expr(em, callee);
        return emit_stored_fn_call(em, n, fnv);
    }
    /* the callee is itself a call returning a boxed function: (f())() */
    if (callee->kind == N_CALL) {
        EStr fnv = emit_call(em, callee);
        return emit_stored_fn_call(em, n, fnv);
    }
    if (callee->kind == N_IDENT) {
        const char *nm = callee->name;
        /* `require(...)` / an built-in that needs a node module system: the
         * callee is dispatched by name here, so emit_ident's guard never sees
         * it — check before anything else, and say why. */
        static const char *call_nodeish[] = {"require","import","module","exports",
            "process","Buffer","__dirname","__filename","global","fs","path","os",
            "http","https","url","crypto","events","stream","util","zlib",
            "child_process","net","tls","querystring","assert","buffer", NULL};
        for (int i = 0; call_nodeish[i]; i++)
            if (!strcmp(nm, call_nodeish[i])) {
                fprintf(stderr,
                    "cmochi: error: '%s(...)' is a node module-system call — cmochicode "
                    "does not load node modules\n"
                    "           (no require()/import resolution: no CommonJS/ESM loader, "
                    "no fs/path/os, no npm packages)\n",
                    nm);
                exit(1);
            }
        if (strcmp(nm, "console") == 0) {
            emit_console(em, n->args, n->nargs, 1);
            return estr("0", CT_UNDEF, 0, 0, NULL);
        }
        EStr *args = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
        for (int i = 0; i < n->nargs; i++) args[i] = emit_expr(em, n->args[i]);
        Buf b; b_init(&b);
        CmcType t = CT_UNKNOWN;
        const char *rsh = NULL;   /* shape of the returned object literal */
        if (strcmp(nm, "parseInt") == 0) {
            Buf s; b_init(&s); co_str(em, &s, args[0]);
            b_putf(&b, "(int)atoi(%s)", s.s); free(s.s); t = CT_INT;
        } else if (strcmp(nm, "parseFloat") == 0) {
            Buf s; b_init(&s); co_str(em, &s, args[0]);
            b_putf(&b, "atof(%s)", s.s); free(s.s); t = CT_DOUBLE;
        } else if (strcmp(nm, "Number") == 0) { co_num(em, &b, args[0]); t = CT_DOUBLE; }
        else if (strcmp(nm, "String") == 0) { co_str(em, &b, args[0]); t = CT_STR; }
        else if (strcmp(nm, "Boolean") == 0) { co_bool(em, &b, args[0]); t = CT_BOOL; }
        else if (strcmp(nm, "isNaN") == 0) { Buf c; b_init(&c); co_num(em, &c, args[0]); b_putf(&b, "isnan(%s)", c.s); free(c.s); t = CT_BOOL; }
        else if (strcmp(nm, "callOnce") == 0 && n->nargs >= 3 &&
                 n->args[0]->kind == N_STR && n->args[1]->kind == N_STR &&
                 n->args[2]->kind == N_STR) {
            const char *file = n->args[0]->str;
            const char *sym = n->args[1]->str;
            const char *sig = n->args[2]->str;
            CmcType rt, at[16]; int na = 0;
            cmc_ffi_parse_sig(sig, &rt, at, 16, &na);
            const char *fn = tmp_name(em, "nat");
            cmc_ffi_emit_decl(em, fn, sig);
            Buf st; b_init(&st);
            cmc_ffi_emit_bind_stmts(em, &st, fn, file, sym);
            e_preline(em, st.s); free(st.s);
            b_putf(&b, "%s(", fn);
            cmc_ffi_emit_args(em, &b, sig, args + 3, n->nargs - 3);
            b_put(&b, ")");
            t = rt;
        }
        else if (strcmp(nm, "ffi") == 0 && n->nargs >= 3 &&
                 n->args[0]->kind == N_STR && n->args[1]->kind == N_STR &&
                 n->args[2]->kind == N_STR) {
            const char *fn = tmp_name(em, "nat");
            cmc_ffi_emit_decl(em, fn, n->args[2]->str);
            Buf st; b_init(&st);
            cmc_ffi_emit_bind_stmts(em, &st, fn, n->args[0]->str, n->args[1]->str);
            e_preline(em, st.s); free(st.s);
            b_putf(&b, "%s", fn);
            t = CT_STR;
        }
        else if (strcmp(nm, "ffiGet") == 0 && n->nargs >= 3 &&
                 n->args[0]->kind == N_STR && n->args[1]->kind == N_STR &&
                 n->args[2]->kind == N_STR) {
            CmcType vt = CT_INT;
            cmc_ffi_parse_type(n->args[2]->str, &vt);
            const char *vp = tmp_name(em, "natvar");
            cmc_ffi_emit_var_decl(em, vp, vt);
            Buf st; b_init(&st);
            cmc_ffi_emit_var_bind_stmts(em, &st, vp, n->args[0]->str,
                                        n->args[1]->str, vt);
            e_preline(em, st.s); free(st.s);
            b_putf(&b, "(*%s)", vp);
            t = vt;
        }
        else if (strcmp(nm, "ffiSet") == 0 && n->nargs >= 4 &&
                 n->args[0]->kind == N_STR && n->args[1]->kind == N_STR &&
                 n->args[2]->kind == N_STR) {
            CmcType vt = CT_INT;
            cmc_ffi_parse_type(n->args[2]->str, &vt);
            const char *vp = tmp_name(em, "natvar");
            cmc_ffi_emit_var_decl(em, vp, vt);
            Buf st; b_init(&st);
            cmc_ffi_emit_var_bind_stmts(em, &st, vp, n->args[0]->str,
                                        n->args[1]->str, vt);
            e_preline(em, st.s); free(st.s);
            Buf val; b_init(&val);
            cmc_ffi_emit_value(em, &val, vt, args[3]);
            Buf as; b_init(&as);
            b_putf(&as, "*%s = %s;", vp, val.s);
            e_preline(em, as.s);
            free(as.s); free(val.s);
            b_putf(&b, "(*%s)", vp);
            t = vt;
        }

        else {
            CmcSym *s = cmc_env_lookup(&em->env, nm);
            if (s && s->native_sig) {
                CmcType rt, at[16]; int na = 0;
                cmc_ffi_parse_sig(s->native_sig, &rt, at, 16, &na);
                b_putf(&b, "%s(", s->cname);
                cmc_ffi_emit_args(em, &b, s->native_sig, args, n->nargs);
                b_put(&b, ")");
                t = rt;
            } else if (s && s->kind == SYM_FUNC) {
                b_putf(&b, "%s(", s->cname);
                CmcNode *fn = s->func_node;
                /* dynamic-arity call: materialize all args into a mochi_array */
                int spread = has_call_spread(n);
                const char *cargs = spread ? build_call_arg_array(em, n, args) : NULL;
                if (fn && fn->kind == N_ARROW && fn->nparams > 0) {
                    /* nullish-guarded arrow: pass has_X, value for each param */
                    int np = fn->nparams;
                    for (int i = 0; i < np; i++) {
                        if (i) b_put(&b, ", ");
                        if (fn->params[i]->is_rest) {
                            if (spread)
                                b_putf(&b, "mochi_array_slice(%s, %d, (%s)->len)", cargs, i, cargs);
                            else
                                b_putf(&b, "%s", build_rest_array(em, args, i, n->nargs));
                            continue;
                        }
                        CmcType pt = CT_DOUBLE;
                        CmcNode *pn = fn->params[i];
                        if (pn && pn->kind == N_IDENT) pt = infer_param_type_lite(em, fn, pn->name);
                        else if (pn && pn->kind == N_ASSIGN && pn->lhs) pt = cmc_type_of(em->ctx, &em->env, pn->rhs);
                        if (spread) {
                            emit_cargs_has(&b, cargs, i);
                            b_put(&b, ", ");
                            emit_cargs_arg(&b, cargs, i, pt);
                        } else if (i < n->nargs) {
                            Buf h; b_init(&h);
                            arg_has(em, n->args[i], &h);
                            b_putf(&b, "%s, ", h.s);
                            free(h.s);
                            if (pt == CT_MOCHI_VAL) {
                                if (args[i].type == CT_MOCHI_VAL) b_put(&b, args[i].code);
                                else { Buf bx; b_init(&bx); co_box(&bx, args[i]); b_put(&b, bx.s); free(bx.s); }
                            }
                            else if (args[i].type == CT_STR) co_str(em, &b, args[i]);
                            else co_num(em, &b, args[i]);
                        } else {
                            /* omitted arg: not present -> has=0, value undefined */
                            if (pt == CT_STR) b_put(&b, "0, NULL");
                            else if (pt == CT_MOCHI_VAL) b_put(&b, "0, mochi_undef()");
                            else if (pt == CT_ARR || pt == CT_OBJ) b_put(&b, "0, NULL");
                            else b_put(&b, "0, 0");
                        }
                    }
                } else {
                    int np = fn && fn->nparams > 0 ? fn->nparams : n->nargs;
                    for (int i = 0; i < np; i++) {
                        /* the parameter type decides how a MISSING argument is passed:
                         * JS gives `undefined`, which is NaN in arithmetic. */
                        CmcType pt2 = CT_DOUBLE;
                        if (fn && i < fn->nparams && fn->params[i] && fn->params[i]->kind == N_IDENT) {
                            pt2 = infer_param_type_lite(em, fn, fn->params[i]->name);
                            CmcType ct2 = cmc_param_type(fn->fname, fn->params[i]->name);
                            if (ct2 != CT_UNKNOWN) pt2 = ct2;
                        }
                        if (i) b_put(&b, ", ");
                        if (fn && i < fn->nparams && fn->params[i]->is_rest) {
                            if (spread)
                                b_putf(&b, "mochi_array_slice(%s, %d, (%s)->len)", cargs, i, cargs);
                            else
                                b_putf(&b, "%s", build_rest_array(em, args, i, n->nargs));
                        } else if (spread) {
                            /* arity is runtime: read position i, bounds-guarded */
                            emit_cargs_arg(&b, cargs, i, pt2);
                        } else if (i < n->nargs) {
                            const char *psh2 = (fn && i < fn->nparams && fn->params[i] && fn->params[i]->kind == N_IDENT)
                                ? cmc_param_shape(fn->fname, fn->params[i]->name) : NULL;
                            if (pt2 == CT_MOCHI_VAL) {
                                if (args[i].type == CT_MOCHI_VAL) b_put(&b, args[i].code);
                                else { Buf bx; b_init(&bx); co_box(&bx, args[i]); b_put(&b, bx.s); free(bx.s); }
                            }
                            else if (psh2 || pt2 == CT_ARR) b_putf(&b, "%s", args[i].code);
                            else if (pt2 == CT_STR) co_str(em, &b, args[i]);
                            else if (pt2 == CT_BOOL) co_bool(em, &b, args[i]);
                            else co_num(em, &b, args[i]);
                        } else if (pt2 == CT_MOCHI_VAL) b_put(&b, "mochi_undef()");
                        else if (pt2 == CT_DOUBLE) b_put(&b, "NAN");
                        else b_put(&b, "0");
                    }
                }
                /* record call-site types so later passes type params from use */
                if (fn) for (int i = 0; i < n->nargs && i < fn->nparams; i++) {
                    if (n->args[i]->is_spread) continue; /* `f(...xs)` passes elements, not xs */
                    if (!fn->params[i] || fn->params[i]->kind != N_IDENT) continue;
                    if (args[i].type == CT_OBJ && args[i].struct_name)
                        cmc_record_param_shape(fn->fname, fn->params[i]->name, args[i].struct_name);
                    else
                        cmc_record_param_type(fn->fname, fn->params[i]->name, args[i].type);
                }
                b_put(&b, ")");
                t = s->type;
                rsh = fn_return_shape(em, fn);
            } else {
                /* a variable/param holding a boxed function value */
                if (s && s->type == CT_MOCHI_VAL) {
                    Buf cv; b_init(&cv); b_putf(&cv, "%s", s->cname);
                    emit_mochi_call(em, &b, cv.s, n, args);
                    free(cv.s);
                    free(args);
                    return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
                }
                b_putf(&b, "%s(", nm);
                for (int i = 0; i < n->nargs; i++) { if (i) b_put(&b, ", "); co_num(em, &b, args[i]); }
                b_put(&b, ")");
                t = CT_UNKNOWN;
            }
        }
        free(args);
        return estr(b.s, t, 0, t == CT_STR ? 1 : 0, rsh);
    }
    if (callee->kind == N_MEMBER) {
        CmcNode *m = callee;
        const char *prop = (m->prop && m->prop->name) ? m->prop->name : "";
        if (m->obj && m->obj->kind == N_IDENT && m->obj->name &&
                strcmp(m->obj->name, "Date") == 0 && strcmp(prop, "now") == 0 &&
                n->nargs == 0) {
            return estr("mochi_now_ms()", CT_DOUBLE, 0, 0, NULL);
        }
        EStr o = emit_expr(em, m->obj);
        /* a computed member call (arr[i](...)) is a call through the element
         * value, not a method call — handled as a stored-function call below */
        if (m->computed || !m->prop || !m->prop->name) {
            EStr elem = emit_member(em, m);
            return emit_stored_fn_call(em, n, elem);
        }
        /* inline higher-order array methods BEFORE the callback arrow is
         * emitted as a standalone boxed function with default int params. */
        if (o.type == CT_ARR && n->nargs >= 1 && n->args[0]->kind == N_ARROW &&
            (strcmp(prop, "map") == 0 || strcmp(prop, "filter") == 0 ||
             strcmp(prop, "reduce") == 0 || strcmp(prop, "forEach") == 0 ||
             strcmp(prop, "some") == 0 || strcmp(prop, "every") == 0 ||
             strcmp(prop, "find") == 0 || strcmp(prop, "sort") == 0 ||
             strcmp(prop, "findLast") == 0 || strcmp(prop, "reduceRight") == 0 ||
             strcmp(prop, "flatMap") == 0)) {
            return emit_arr_higher(em, n, prop, o);
        }
        if (m->obj && m->obj->kind == N_IDENT && m->obj->name &&
                strcmp(m->obj->name, "JSON") == 0 && strcmp(prop, "stringify") == 0 &&
                n->nargs == 1) {
                EStr a = emit_expr(em, n->args[0]);
                if (a.type == CT_OBJ && a.struct_name) {
                    Buf jb; b_init(&jb);
                    b_putf(&jb, "%s_json(%s)", a.struct_name, a.code);
                    return estr(jb.s, CT_STR, 1, 1, NULL);
                }
                fprintf(stderr, "cmochi: warning: JSON.stringify needs an object\n");
                return estr("\"\"", CT_STR, 1, 1, NULL);
            }
        /* Object.keys(obj) / Object.values(obj): the shape's runtime key list */
        if (m->obj && m->obj->kind == N_IDENT && m->obj->name &&
            strcmp(m->obj->name, "Object") == 0 && n->nargs >= 1) {
            if (strcmp(prop, "assign") == 0 && n->nargs == 2) {
                EStr tgt = emit_expr(em, n->args[0]);
                EStr src = emit_expr(em, n->args[1]);
                if (tgt.type == CT_OBJ && src.type == CT_OBJ && tgt.struct_name && src.struct_name) {
                    emit_assign_helper(em, src.struct_name, tgt.struct_name);
                    Buf ab; b_init(&ab);
                    b_putf(&ab, "%s_into_%s(%s, %s)", src.struct_name, tgt.struct_name, tgt.code, src.code);
                    return estr(ab.s, CT_ARR, 0, 1, NULL);
                }
                fprintf(stderr, "cmochi: warning: Object.assign needs two shaped objects\n");
                return estr("0", CT_UNKNOWN, 0, 0, NULL);
            }
            if (strcmp(prop, "keys") == 0 || strcmp(prop, "values") == 0 ||
                strcmp(prop, "entries") == 0) {
                EStr a = emit_expr(em, n->args[0]);
                if (a.struct_name) {
                    ensure_keys_helpers(em, a.struct_name);
                    Buf kb; b_init(&kb);
                    b_putf(&kb, "%s_%s(%s)", a.struct_name, prop, a.code);
                    return estr(kb.s, CT_ARR, 0, 1, NULL);
                }
                if (a.type == CT_ARR) {
                    Buf kb; b_init(&kb);
                    b_putf(&kb, "mochi_array_entries(%s)", a.code);
                    return estr(kb.s, CT_ARR, 0, 1, NULL);
                }
            }
        }
        /* object shorthand method call: inline the lifted static fn */
        if (o.struct_name) {
            for (int mi = 0; mi < em->m_n; mi++) {
                if (strcmp(em->m_shape[mi], o.struct_name) == 0 && strcmp(em->m_field[mi], prop) == 0) {
                    Buf mb; b_init(&mb);
                    if (!em->m_guarded[mi]) {
                        /* class method: `this` (the object) is the first argument */
                        b_putf(&mb, "%s(%s", em->m_fn[mi], o.code);
                        int mspread = has_call_spread(n);
                        const char *mcargs = NULL;
                        if (mspread) {
                            EStr *margs = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
                            for (int i = 0; i < n->nargs; i++) margs[i] = emit_expr(em, n->args[i]);
                            mcargs = build_call_arg_array(em, n, margs);
                            free(margs);
                        }
                        int np_ = em->m_nparams[mi];
                        for (int i = 0; i < np_; i++) {
                            b_put(&mb, ", ");
                            if (mspread) {
                                CmcType pt = CT_DOUBLE;
                                CmcNode *mn = em->m_node[mi];
                                if (mn && i < mn->nparams && mn->params[i])
                                    pt = infer_param_type_lite(em, mn, mn->params[i]->name);
                                emit_cargs_arg(&mb, mcargs, i, pt);
                            } else if (i < n->nargs) {
                                EStr ae = emit_expr(em, n->args[i]);
                                if (ae.type == CT_STR) co_str(em, &mb, ae);
                                else co_num(em, &mb, ae);
                            } else b_put(&mb, "0");
                        }
                        b_put(&mb, ")");
                        EStr r = estr(mb.s, em->m_ret[mi], 0, 0,
                                      em->m_ret[mi] == CT_OBJ ? em->m_shape[mi] : NULL);
                        return r;
                    }
                    b_putf(&mb, "%s(", em->m_fn[mi]);
                    CmcNode *mfn = em->m_node[mi];
                    int np_ = mfn && mfn->nparams ? mfn->nparams : 0;
                    for (int i = 0; i < np_; i++) {
                        if (i) b_put(&mb, ", ");
                        if (i < n->nargs) {
                            EStr ae = emit_expr(em, n->args[i]);
                            b_put(&mb, "1, "); /* arg present -> has_X=1 */
                            if (ae.type == CT_STR) co_str(em, &mb, ae);
                            else co_num(em, &mb, ae);
                        } else {
                            b_put(&mb, "0, 0"); /* omitted -> has_X=0, value 0 */
                        }
                    }
                    b_put(&mb, ")");
                    EStr r = estr(mb.s, CT_INT, 0, 0, NULL);
                    return r;
                }
            }
        }
        if (m->obj->kind == N_IDENT && strcmp(m->obj->name, "console") == 0) {
            int stderr_ = strcmp(prop, "error") == 0 || strcmp(prop, "warn") == 0;
            emit_console(em, n->args, n->nargs, stderr_);
            return estr("0", CT_UNDEF, 0, 0, NULL);
        }
        if (m->obj->kind == N_IDENT && strcmp(m->obj->name, "Array") == 0) {
            if (strcmp(prop, "isArray") == 0) {
                EStr a = emit_expr(em, n->args[0]);
                Buf b; b_init(&b);
                if (a.type == CT_ARR) b_put(&b, "1");
                else if (a.type == CT_MOCHI_VAL) b_putf(&b, "((%s).t == 4)", a.code);
                else b_put(&b, "0");
                return estr(b.s, CT_BOOL, 0, 0, NULL);
            }
            if (strcmp(prop, "from") == 0) {
                EStr a = emit_expr(em, n->args[0]);
                if (a.type == CT_ARR) {
                    Buf b; b_init(&b);
                    b_putf(&b, "mochi_array_slice(%s, 0, (%s)->len)", a.code, a.code);
                    return estr(b.s, CT_ARR, 0, 1, NULL);
                }
                fprintf(stderr, "cmochi: warning: Array.from over this value is unsupported\n");
                return estr("0", CT_UNKNOWN, 0, 0, NULL);
            }
        }
        if (m->obj->kind == N_IDENT && strcmp(m->obj->name, "Number") == 0) {
            /* Number.parseInt / parseFloat / isInteger / isFinite / isNaN */
            EStr *args = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
            for (int i = 0; i < n->nargs; i++) args[i] = emit_expr(em, n->args[i]);
            Buf b; b_init(&b);
            CmcType t = CT_DOUBLE;
            if (strcmp(prop, "parseInt") == 0) {
                Buf s0; b_init(&s0); co_str(em, &s0, args[0]);
                t = CT_INT;
                if (n->nargs > 1) { Buf r; b_init(&r); co_num(em, &r, args[1]); b_putf(&b, "(int)strtol(%s, NULL, %s)", s0.s, r.s); free(r.s); }
                else b_putf(&b, "(int)strtol(%s, NULL, 10)", s0.s);
                free(s0.s);
            } else if (strcmp(prop, "parseFloat") == 0) {
                Buf s0; b_init(&s0); co_str(em, &s0, args[0]);
                b_putf(&b, "atof(%s)", s0.s); free(s0.s);
            } else if (strcmp(prop, "isInteger") == 0) {
                Buf v; b_init(&v); co_num(em, &v, args[0]); t = CT_BOOL;
                b_putf(&b, "mochi_num_is_integer(%s)", v.s); free(v.s);
            } else if (strcmp(prop, "isFinite") == 0) {
                Buf v; b_init(&v); co_num(em, &v, args[0]); t = CT_BOOL;
                b_putf(&b, "isfinite(%s)", v.s); free(v.s);
            } else if (strcmp(prop, "isNaN") == 0) {
                Buf v; b_init(&v); co_num(em, &v, args[0]); t = CT_BOOL;
                b_putf(&b, "isnan(%s)", v.s); free(v.s);
            } else b_put(&b, "0");
            free(args);
            return estr(b.s, t, 0, 0, NULL);
        }
        if (m->obj->kind == N_IDENT && strcmp(m->obj->name, "Math") == 0) {
            EStr *args = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
            for (int i = 0; i < n->nargs; i++) args[i] = emit_expr(em, n->args[i]);
            Buf b; b_init(&b);
            CmcType t = CT_DOUBLE;
            if (strcmp(prop, "abs") == 0) b_putf(&b, "fabs(%s)", args[0].code);
            else if (strcmp(prop, "floor") == 0) b_putf(&b, "floor(%s)", args[0].code);
            else if (strcmp(prop, "ceil") == 0) b_putf(&b, "ceil(%s)", args[0].code);
            else if (strcmp(prop, "round") == 0) b_putf(&b, "round(%s)", args[0].code);
            else if (strcmp(prop, "sqrt") == 0) b_putf(&b, "sqrt(%s)", args[0].code);
            else if (strcmp(prop, "pow") == 0) b_putf(&b, "pow(%s, %s)", args[0].code, args[1].code);
            else if (strcmp(prop, "min") == 0) b_putf(&b, "fmin(%s, %s)", args[0].code, args[1].code);
            else if (strcmp(prop, "max") == 0) b_putf(&b, "fmax(%s, %s)", args[0].code, args[1].code);
            else if (strcmp(prop, "random") == 0) b_put(&b, "mochi_rand01()");
            else if (strcmp(prop, "sign") == 0) { t = CT_INT; b_putf(&b, "(((%s) > 0) - ((%s) < 0))", args[0].code, args[0].code); }
            else if (strcmp(prop, "trunc") == 0) b_putf(&b, "trunc(%s)", args[0].code);
            else b_putf(&b, "0");
            free(args);
            return estr(b.s, t, 0, 0, NULL);
        }
        /* process.stdout.write(x): print without trailing newline */
        if (m->obj->kind == N_MEMBER && m->obj->obj &&
            m->obj->obj->kind == N_IDENT && strcmp(m->obj->obj->name, "process") == 0 &&
            m->obj->prop && m->obj->prop->kind == N_IDENT && strcmp(m->obj->prop->name, "stdout") == 0 &&
            strcmp(prop, "write") == 0) {
            EStr *args = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
            for (int i = 0; i < n->nargs; i++) args[i] = emit_expr(em, n->args[i]);
            Buf b; b_init(&b);
            b_put(&b, "printf(\"%s\"");
            for (int i = 0; i < n->nargs; i++) {
                if (args[i].type == CT_STR) { b_put(&b, ", "); b_put(&b, args[i].code); }
                else if (args[i].type == CT_DOUBLE || args[i].type == CT_INT) { b_put(&b, ", \"%g\""); b_put(&b, ", "); b_put(&b, args[i].code); }
                else b_putf(&b, ", mochi_val_str_js(%s)", args[i].code);
            }
            b_put(&b, ")");
            return estr(b.s, CT_INT, 0, 0, NULL);
        }
        if (o.type == CT_MOCHI_VAL) {
            /* A dynamic value (array element, map value) can be a string or an
             * array at runtime — pick the family by method name. */
            static const char *arr_methods[] = {"push","pop","shift","unshift","splice",
                "sort","fill","flat","reverse","map","filter","reduce","forEach",
                "some","every","find","findIndex","join","toString",NULL};
            static const char *str_methods[] = {"trim","toUpperCase","toLowerCase",
                "charAt","charCodeAt","substring","substr","replace","replaceAll",
                "split","padStart","padEnd","repeat","startsWith","endsWith",NULL};
            static const char *ambig[] = {"slice","indexOf","lastIndexOf","includes",
                "concat","at",NULL};
            const char *o_code = o.code;
            int is_arr = 0, is_str = 0, is_amb = 0;
            for (int i = 0; arr_methods[i]; i++) if (!strcmp(prop, arr_methods[i])) is_arr = 1;
            for (int i = 0; str_methods[i]; i++) if (!strcmp(prop, str_methods[i])) is_str = 1;
            for (int i = 0; ambig[i]; i++) if (!strcmp(prop, ambig[i])) is_amb = 1;
            if (is_arr || (is_amb && 0)) {
                char *ub = (char *)malloc(strlen(o_code) + 32);
                sprintf(ub, "mochi_arr_or_empty(%s)", o_code);
                o.code = ub; o.type = CT_ARR;
            } else if (is_str) {
                char *ub = (char *)malloc(strlen(o_code) + 32);
                sprintf(ub, "mochi_str_or_empty(%s)", o_code);
                o.code = ub; o.type = CT_STR;
            } else if (is_amb) {
                /* runtime dispatch: the receiver decides string vs array */
                Buf b; b_init(&b);
                EStr *a = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
                for (int i = 0; i < n->nargs; i++) a[i] = emit_expr(em, n->args[i]);
                if (!strcmp(prop, "slice")) {
                    Buf s0, e0; b_init(&s0); b_init(&e0);
                    co_num(em, &s0, n->nargs > 0 ? a[0] : estr("0", CT_INT, 0, 0, NULL));
                    b_putf(&e0, "mochi_val_length(%s)", o_code);
                    b_putf(&b, "mochi_dyn_slice(%s, %s, %s)", o_code, s0.s, e0.s);
                    free(s0.s); free(e0.s);
                } else if (!strcmp(prop, "indexOf")) {
                    Buf s0; b_init(&s0); co_str(em, &s0, a[0]);
                    b_putf(&b, "mochi_dyn_index_of(%s, %s)", o_code, s0.s); free(s0.s);
                    free(a);
                    return estr(b.s, CT_INT, 0, 0, NULL);
                } else if (!strcmp(prop, "lastIndexOf")) {
                    Buf s0; b_init(&s0); co_str(em, &s0, a[0]);
                    b_putf(&b, "mochi_dyn_last_index_of(%s, %s)", o_code, s0.s); free(s0.s);
                    free(a);
                    return estr(b.s, CT_INT, 0, 0, NULL);
                } else if (!strcmp(prop, "includes")) {
                    Buf s0; b_init(&s0); co_str(em, &s0, a[0]);
                    b_putf(&b, "mochi_dyn_includes(%s, %s)", o_code, s0.s); free(s0.s);
                    free(a);
                    return estr(b.s, CT_BOOL, 0, 0, NULL);
                } else if (!strcmp(prop, "at")) {
                    Buf i0; b_init(&i0); co_num(em, &i0, a[0]);
                    b_putf(&b, "mochi_dyn_at(%s, %s)", o_code, i0.s); free(i0.s);
                } else if (!strcmp(prop, "concat")) {
                    Buf oth; b_init(&oth); co_box(&oth, a[0]);
                    b_putf(&b, "mochi_dyn_concat(%s, %s)", o_code, oth.s); free(oth.s);
                }
                free(a);
                return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
            }
        }
        if (o.type == CT_ARR) {
            EStr *args = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
            for (int i = 0; i < n->nargs; i++) args[i] = emit_expr(em, n->args[i]);
            Buf b; b_init(&b);
            CmcType t = CT_INT;
            if (strcmp(prop, "push") == 0) {
                b_putf(&b, "mochi_array_push(%s, ", o.code);
                for (int i = 0; i < n->nargs; i++) {
                    if (i) b_put(&b, ", ");
                    Buf v; b_init(&v); co_box(&v, args[i]);
                    b_put(&b, v.s);
                    free(v.s);
                }
                b_put(&b, ")");
            } else if (strcmp(prop, "pop") == 0) {
                b_putf(&b, "mochi_array_pop(%s)", o.code);
                t = CT_MOCHI_VAL;
            } else if (strcmp(prop, "join") == 0) {
                Buf s; b_init(&s);
                if (n->nargs) co_str(em, &s, args[0]);
                else b_put(&s, "\",\"");
                b_putf(&b, "mochi_array_join(%s, %s)", o.code, s.s);
                free(s.s);
                t = CT_STR;
            } else if (strcmp(prop, "length") == 0) {
                b_putf(&b, "(int)(%s%slen)", o.code, o.ptr ? "->" : ".");
            } else if (strcmp(prop, "indexOf") == 0) {
                Buf v; b_init(&v); co_num(em, &v, args[0]);
                b_putf(&b, "mochi_array_index_of(%s, %s)", o.code, v.s);
                free(v.s);
            } else if (strcmp(prop, "includes") == 0) {
                Buf v; b_init(&v); co_num(em, &v, args[0]);
                b_putf(&b, "mochi_array_includes(%s, %s)", o.code, v.s);
                free(v.s);
                t = CT_BOOL;
            } else if (strcmp(prop, "slice") == 0) {
                Buf stv; b_init(&stv);
                if (n->nargs > 0) co_int(&stv, args[0]); else b_put(&stv, "0");
                Buf endv; b_init(&endv);
                if (n->nargs > 1) b_putf(&endv, "%s", args[1].code);
                else b_putf(&endv, "(%s)->len", o.code);
                b_putf(&b, "mochi_array_slice(%s, %s, %s)", o.code, stv.s, endv.s);
                free(stv.s); free(endv.s);
                t = CT_ARR;
            } else if (strcmp(prop, "splice") == 0) {
                Buf stv; b_init(&stv);
                if (n->nargs > 0) co_int(&stv, args[0]); else b_put(&stv, "0");
                Buf delv; b_init(&delv);
                if (n->nargs > 1) co_int(&delv, args[1]);
                else b_putf(&delv, "(%s)->len - (%s)", o.code, stv.s);
                if (n->nargs > 2) {
                    const char *ins = tmp_name(em, "ins");
                    Buf mk; b_init(&mk);
                    b_putf(&mk, "mochi_array *%s = mochi_array_new();", ins);
                    e_preline(em, mk.s); free(mk.s);
                    for (int i = 2; i < n->nargs; i++) {
                        Buf v; b_init(&v); co_box(&v, args[i]);
                        Buf push; b_init(&push);
                        b_putf(&push, "mochi_array_push(%s, %s);", ins, v.s);
                        e_preline(em, push.s); free(push.s); free(v.s);
                    }
                    b_putf(&b, "mochi_array_splice(%s, %s, %s, %s)", o.code, stv.s, delv.s, ins);
                } else {
                    b_putf(&b, "mochi_array_splice(%s, %s, %s, NULL)", o.code, stv.s, delv.s);
                }
                free(stv.s); free(delv.s);
                t = CT_ARR;
            } else if (strcmp(prop, "shift") == 0) {
                b_putf(&b, "mochi_array_shift(%s)", o.code);
                t = CT_MOCHI_VAL;
            } else if (strcmp(prop, "unshift") == 0 && n->nargs == 1) {
                Buf v; b_init(&v); co_box(&v, args[0]);
                b_putf(&b, "mochi_array_unshift(%s, %s)", o.code, v.s);
                free(v.s);
                t = CT_ARR;
            } else if (strcmp(prop, "concat") == 0) {
                b_putf(&b, "mochi_array_concat(%s, %s)", o.code, args[0].code);
                t = CT_ARR;
            } else if (strcmp(prop, "sort") == 0) {
                b_putf(&b, "mochi_array_sort(%s)", o.code);
                t = CT_ARR;
            } else if (strcmp(prop, "fill") == 0) {
                Buf v; b_init(&v); co_box(&v, args[0]);
                Buf st; b_init(&st);
                if (n->nargs > 1) { co_int(&st, args[1]); } else b_put(&st, "0");
                Buf en; b_init(&en);
                if (n->nargs > 2) { co_int(&en, args[2]); } else b_putf(&en, "(%s)->len", o.code);
                b_putf(&b, "mochi_array_fill(%s, %s, %s, %s)", o.code, v.s, st.s, en.s);
                free(v.s); free(st.s); free(en.s);
                t = CT_ARR;
            } else if (strcmp(prop, "at") == 0) {
                Buf i; b_init(&i); co_int(&i, args[0]);
                b_putf(&b, "mochi_array_at(%s, %s)", o.code, i.s);
                free(i.s);
                t = CT_MOCHI_VAL;
            } else if (strcmp(prop, "flat") == 0) {
                b_putf(&b, "mochi_array_flat(%s)", o.code);
                t = CT_ARR;
            } else if (strcmp(prop, "toSorted") == 0 || strcmp(prop, "toReversed") == 0) {
                /* ES2023 copy-on-write: the receiver must survive */
                if (strcmp(prop, "toReversed") == 0)
                    b_putf(&b, "mochi_array_reverse(mochi_array_slice(%s, 0, (%s)->len))",
                           o.code, o.code);
                else
                    b_putf(&b, "mochi_array_to_sorted(%s)", o.code);
                t = CT_ARR;
            } else if (strcmp(prop, "with") == 0 && n->nargs == 2) {
                /* JS: with(index, value) */
                Buf wi; b_init(&wi); co_int(&wi, args[0]);
                Buf wv; b_init(&wv); co_box(&wv, args[1]);
                b_putf(&b, "mochi_array_with(%s, %s, %s)", o.code, wi.s, wv.s);
                free(wv.s); free(wi.s);
                t = CT_ARR;
            } else if (strcmp(prop, "lastIndexOf") == 0) {
                Buf v; b_init(&v); co_num(em, &v, args[0]);
                b_putf(&b, "mochi_array_last_index_of(%s, %s)", o.code, v.s);
                free(v.s);
                t = CT_INT;
            } else if (strcmp(prop, "reverse") == 0) {
                b_putf(&b, "mochi_array_reverse(%s)", o.code);
                t = CT_ARR;
            } else if (strcmp(prop, "map") == 0 || strcmp(prop, "filter") == 0 ||
                       strcmp(prop, "reduce") == 0 || strcmp(prop, "forEach") == 0 ||
                       strcmp(prop, "some") == 0 || strcmp(prop, "every") == 0 ||
                       strcmp(prop, "find") == 0 || strcmp(prop, "flatMap") == 0) {
                EStr r = emit_arr_higher(em, n, prop, o);
                free(args);
                return r;
            } else b_putf(&b, "0");
            free(args);
            return estr(b.s, t, 0, t == CT_STR ? 1 : 0, NULL);
        }
        if (o.type == CT_MOCHI_VAL) {
            /* a string boxed in a dynamic value (array element, map value) */
            char *ub = (char *)malloc(strlen(o.code) + 32);
            sprintf(ub, "mochi_str_or_empty(%s)", o.code);
            o.code = ub; o.type = CT_STR;
        }
        if (o.type == CT_STR) {
            EStr *args = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
            for (int i = 0; i < n->nargs; i++) args[i] = emit_expr(em, n->args[i]);
            Buf b; b_init(&b);
            CmcType t = CT_STR;
            if (strcmp(prop, "toUpperCase") == 0) b_putf(&b, "mochi_toupper(%s)", o.code);
            else if (strcmp(prop, "toLowerCase") == 0) b_putf(&b, "mochi_tolower(%s)", o.code);
            else if (strcmp(prop, "charAt") == 0) b_putf(&b, "mochi_char_at(%s, %s)", o.code, args[0].code);
            else if (strcmp(prop, "substring") == 0)
                b_putf(&b, "mochi_substring(%s, %s, %s)", o.code, args[0].code,
                        n->nargs > 1 ? args[1].code : "(int)strlen(%s)");
            else if (strcmp(prop, "substr") == 0)
                b_putf(&b, "mochi_substr(%s, %s, %s)", o.code, args[0].code, n->nargs > 1 ? args[1].code : "-1");
            else if (strcmp(prop, "replaceAll") == 0)
                b_putf(&b, "mochi_replace_all(%s, %s, %s)", o.code, args[0].code, args[1].code);
            else if (strcmp(prop, "lastIndexOf") == 0) {
                b_putf(&b, "mochi_str_last_index_of(%s, %s)", o.code, args[0].code);
                t = CT_INT;
            } else if (strcmp(prop, "charCodeAt") == 0) {
                b_putf(&b, "mochi_char_code_at(%s, %s)", o.code, args[0].code);
                t = CT_INT;
            } else if (strcmp(prop, "at") == 0) {
                b_putf(&b, "mochi_str_at(%s, %s)", o.code, args[0].code);
            } else if (strcmp(prop, "concat") == 0) {
                /* variadic: fold left with concat2 */
                Buf acc; b_init(&acc); b_put(&acc, o.code);
                for (int i = 0; i < n->nargs; i++) {
                    Buf av; b_init(&av); co_str(em, &av, args[i]);
                    Buf nx; b_init(&nx);
                    b_putf(&nx, "mochi_str_concat2(%s, %s)", acc.s, av.s);
                    free(acc.s); acc = nx; free(av.s);
                }
                b_putf(&b, "%s", acc.s); free(acc.s);
            }
            else if (strcmp(prop, "indexOf") == 0) {
                b_putf(&b, "mochi_index_of(%s, %s, %s)", o.code, args[0].code, n->nargs > 1 ? args[1].code : "0");
                t = CT_INT;
            }
            else if (strcmp(prop, "trim") == 0) b_putf(&b, "mochi_trim(%s)", o.code);
            else if (strcmp(prop, "includes") == 0) { em->need_string = 1; b_putf(&b, "mochi_includes(%s, %s)", o.code, args[0].code); t = CT_BOOL; }
            else if (strcmp(prop, "startsWith") == 0) { b_putf(&b, "mochi_starts_with(%s, %s)", o.code, args[0].code); t = CT_BOOL; }
            else if (strcmp(prop, "endsWith") == 0) { b_putf(&b, "mochi_ends_with(%s, %s)", o.code, args[0].code); t = CT_BOOL; }
            else if (strcmp(prop, "slice") == 0) b_putf(&b, "mochi_slice(%s, %s, %s)", o.code, args[0].code, n->nargs > 1 ? args[1].code : "1000000");
            else if (strcmp(prop, "repeat") == 0) b_putf(&b, "mochi_repeat(%s, %s)", o.code, args[0].code);
            else if (strcmp(prop, "replace") == 0) b_putf(&b, "mochi_replace(%s, %s, %s)", o.code, args[0].code, args[1].code);
            else if (strcmp(prop, "split") == 0) {
                if (n->nargs > 1) {
                    Buf lim; b_init(&lim); co_num(em, &lim, args[1]);
                    b_putf(&b, "mochi_split_limit(%s, %s, (int)%s)", o.code, args[0].code, lim.s);
                    free(lim.s);
                } else b_putf(&b, "mochi_split(%s, %s)", o.code, args[0].code);
                t = CT_ARR;
            }
            else if (strcmp(prop, "padStart") == 0) {
            Buf ln, fl; b_init(&ln); b_init(&fl);
            co_num(em, &ln, args[0]);
            co_str(em, &fl, n->nargs > 1 ? args[1] : estr("0", CT_STR, 0, 1, NULL));
            b_putf(&b, "mochi_pad_start(%s, (int)%s, %s)", o.code, ln.s, fl.s);
            free(ln.s); free(fl.s);
            } else if (strcmp(prop, "padEnd") == 0) {
            Buf ln, fl; b_init(&ln); b_init(&fl);
            co_num(em, &ln, args[0]);
            co_str(em, &fl, n->nargs > 1 ? args[1] : estr("0", CT_STR, 0, 1, NULL));
            b_putf(&b, "mochi_pad_end(%s, (int)%s, %s)", o.code, ln.s, fl.s);
            free(ln.s); free(fl.s);
            } else b_putf(&b, "%s", o.code);
            free(args);
            return estr(b.s, t, 0, (t == CT_STR || t == CT_ARR) ? 1 : 0, NULL);
        }
        if (o.type == CT_OBJ && o.struct_name) {
            Buf b; b_init(&b);
            member_base(em, &b, o);
            b_put(&b, prop);
            b_put(&b, "(");
            for (int i = 0; i < n->nargs; i++) {
                EStr a = emit_expr(em, n->args[i]);
                if (i) b_put(&b, ", ");
                co_num(em, &b, a);
            }
            b_put(&b, ")");
            return estr(b.s, CT_UNKNOWN, 0, 0, NULL);
        }
        if (o.type == CT_DOUBLE || o.type == CT_INT || o.type == CT_INT64) {
            /* Number.prototype methods on a numeric receiver */
            EStr *nargs = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
            for (int i = 0; i < n->nargs; i++) nargs[i] = emit_expr(em, n->args[i]);
            Buf nb; b_init(&nb);
            Buf rx; b_init(&rx); co_num(em, &rx, o);
            CmcType t = CT_DOUBLE;
            if (strcmp(prop, "toString") == 0) {
                if (n->nargs > 0) { Buf r; b_init(&r); co_num(em, &r, nargs[0]); b_putf(&nb, "mochi_num_to_string(%s, (int)%s)", rx.s, r.s); free(r.s); }
                else b_putf(&nb, "mochi_num_to_string(%s, 10)", rx.s);
                t = CT_STR;
            } else if (strcmp(prop, "toFixed") == 0) {
                Buf d; b_init(&d); co_num(em, &d, nargs[0]);
                b_putf(&nb, "mochi_num_to_fixed(%s, (int)%s)", rx.s, d.s); free(d.s);
                t = CT_STR;
            } else if (strcmp(prop, "toExponential") == 0) {
                Buf d; b_init(&d);
                if (n->nargs > 0) co_num(em, &d, nargs[0]); else b_put(&d, "-1");
                b_putf(&nb, "mochi_num_to_exponential(%s, (int)%s)", rx.s, d.s); free(d.s);
                t = CT_STR;
            } else if (strcmp(prop, "toPrecision") == 0) {
                Buf d; b_init(&d); co_num(em, &d, nargs[0]);
                b_putf(&nb, "mochi_num_to_precision(%s, (int)%s)", rx.s, d.s); free(d.s);
                t = CT_STR;
            } else if (strcmp(prop, "valueOf") == 0 || strcmp(prop, "toLocaleString") == 0) {
                if (strcmp(prop, "toLocaleString") == 0) t = CT_STR;
                b_putf(&nb, "%s", rx.s);
            } else b_putf(&nb, "%s", rx.s);
            free(rx.s);
            free(nargs);
            return estr(nb.s, t, 0, (t == CT_STR) ? 1 : 0, NULL);
        }
        Buf b; b_init(&b);
        member_base(em, &b, o);
        b_putf(&b, "%s(", prop);
        for (int i = 0; i < n->nargs; i++) {
            EStr a = emit_expr(em, n->args[i]);
            if (i) b_put(&b, ", ");
            co_num(em, &b, a);
        }
        b_put(&b, ")");
        return estr(b.s, CT_UNKNOWN, 0, 0, NULL);
    }
    EStr c = emit_expr(em, callee);
    Buf b; b_init(&b);
    b_putf(&b, "%s(", c.code);
    for (int i = 0; i < n->nargs; i++) {
        EStr a = emit_expr(em, n->args[i]);
        if (i) b_put(&b, ", ");
        co_num(em, &b, a);
    }
    b_put(&b, ")");
    return estr(b.s, CT_UNKNOWN, 0, 0, NULL);
}
