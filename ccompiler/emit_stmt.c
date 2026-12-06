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
        case N_TRY: uninit_collect(em, s->stmt); uninit_collect(em, s->alt); break;
        default: break;
    }
}

void uninit_resolve(Emit *em, CmcNode *s) {
    if (!s) return;
    if (s->kind == N_EXPRSTMT && s->lhs && s->lhs->kind == N_ASSIGN &&
        s->lhs->lhs && s->lhs->lhs->kind == N_IDENT && s->lhs->rhs)
        uninit_set(em, s->lhs->lhs->name, cmc_type_of(em->ctx, &em->env, s->lhs->rhs));
    switch (s->kind) {
        case N_IF:  uninit_resolve(em, s->cons); uninit_resolve(em, s->alt); break;
        case N_WHILE: case N_DOWHILE: uninit_resolve(em, s->stmt); break;
        case N_FOR: uninit_resolve(em, s->init); uninit_resolve(em, s->test); uninit_resolve(em, s->update); uninit_resolve(em, s->stmt); break;
        case N_FOROF: uninit_resolve(em, s->stmt); break;
        case N_BLOCK: for (int i = 0; i < s->nstmts; i++) uninit_resolve(em, s->stmts[i]); break;
        case N_SWITCH: for (int i = 0; i < s->ncases; i++) uninit_resolve(em, s->cases[i]); break;
        case N_TRY: uninit_resolve(em, s->stmt); uninit_resolve(em, s->alt); break;
        default: break;
    }
}

void uninit_prepass(Emit *em, CmcNode *block) {
    em->u_n = 0;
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

static int dyn_assign_scan(CmcNode *n, const char *name) {
    if (!n) return 0;
    if (n->kind == N_ASSIGN && n->lhs && n->lhs->kind == N_IDENT &&
        n->lhs->name && !strcmp(n->lhs->name, name) && n->rhs &&
        n->rhs->kind == N_CALL && n->rhs->obj && n->rhs->obj->kind == N_MEMBER)
        return 1;
    if (dyn_assign_scan(n->lhs, name) || dyn_assign_scan(n->rhs, name) ||
        dyn_assign_scan(n->obj, name) || dyn_assign_scan(n->prop, name) ||
        dyn_assign_scan(n->cons, name) || dyn_assign_scan(n->alt, name) ||
        dyn_assign_scan(n->kind == N_UPDATE ? NULL : n->third, name) || dyn_assign_scan(n->init, name) ||
        dyn_assign_scan(n->test, name) || dyn_assign_scan(n->update, name) ||
        dyn_assign_scan(n->stmt, name) || dyn_assign_scan(n->body, name) ||
        dyn_assign_scan(n->left, name)) return 1;
    for (int i = 0; i < n->nargs; i++) if (dyn_assign_scan(n->args[i], name)) return 1;
    for (int i = 0; i < n->nstmts; i++) if (dyn_assign_scan(n->stmts[i], name)) return 1;
    for (int i = 0; i < n->nelems; i++) if (dyn_assign_scan(n->elems[i], name)) return 1;
    for (int i = 0; i < n->nprops; i++) if (dyn_assign_scan(n->props[i].value, name)) return 1;
    for (int i = 0; i < n->nexprs; i++) if (dyn_assign_scan(n->exprs[i], name)) return 1;
    for (int i = 0; i < n->ncases; i++) {
        if (dyn_assign_scan(n->case_tests ? n->case_tests[i] : NULL, name)) return 1;
        if (dyn_assign_scan(n->cases[i], name)) return 1;
    }
    return 0;
}

static int var_needs_mochi(Emit *em, const char *name) {
    return em->cur_fn && em->cur_fn->body && dyn_assign_scan(em->cur_fn->body, name);
}

/* Does this destructuring pattern contain a nested object/array pattern? */
static int destruct_has_nested(CmcNode *pat) {
    if (pat->kind == N_DESTRUCT_OBJ) {
        for (int j = 0; j < pat->ndpat; j++) {
            CmcNode *val = pat->dpat_vals[j];
            if (val && val->kind == N_ASSIGN) val = val->lhs;
            if (val && (val->kind == N_DESTRUCT_OBJ || val->kind == N_DESTRUCT_ARR)) return 1;
        }
    } else if (pat->kind == N_DESTRUCT_ARR) {
        for (int j = 0; j < pat->nelems; j++) {
            CmcNode *el = pat->elems[j];
            if (el && (el->kind == N_DESTRUCT_OBJ || el->kind == N_DESTRUCT_ARR)) return 1;
        }
    }
    return 0;
}

/* Extract `src[key]` as a boxed mochi_val, mirroring the flat destructure
 * field-type dispatch (numeric/str/bool fields are boxed directly). */
static EStr destruct_extract(Emit *em, EStr src, const char *key) {
    if (src.struct_name && !strcmp(src.struct_name, "CmcModule")) {
        Buf b; b_init(&b);
        b_putf(&b, "mochi_module_get(%s, \"%s\")", src.code, key);
        return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
    }
    if (src.struct_name) {
        const char *ft = cmc_struct_field_type(src.struct_name, key);
        if (ft && (!strcmp(ft, "int") || !strcmp(ft, "int64_t") || !strcmp(ft, "double") ||
                   !strcmp(ft, "short") || !strcmp(ft, "long"))) {
            Buf b; b_init(&b);
            b_putf(&b, "mochi_num((double)(%s->%s))", src.code, cmc_field_ident(key));
            return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
        }
        if (ft && !strcmp(ft, "const char *")) {
            Buf b; b_init(&b);
            b_putf(&b, "mochi_str(%s->%s)", src.code, cmc_field_ident(key));
            return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
        }
        Buf b; b_init(&b);
        b_putf(&b, "mochi_val_get(mochi_obj_box(%s), \"%s\")", src.code, key);
        return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
    }
    Buf b; b_init(&b);
    b_putf(&b, "mochi_val_get(%s, \"%s\")", src.code, key);
    return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
}

/* Object rest element: `const {a, ...rest} = src` — `rest` is a NEW object
 * holding every own key of src except the pattern's named keys. When src has
 * a static struct shape, the rest is a real struct too (typedef + str/json/
 * keys helpers are emitted by the shape flush); otherwise fall back to an
 * empty dynamic object with a loud warning. */
static void emit_obj_rest(Emit *em, CmcNode *pat, EStr src, CmcNode *id, int global_sym) {
    CmcArena *ar = em->ctx->arena;
    const char *excl[32]; int ne = 0;
    for (int j = 0; j < pat->ndpat && ne < 32; j++) {
        CmcNode *v = pat->dpat_vals[j];
        if (v && v->kind == N_ASSIGN) v = v->lhs;
        if (v && v->is_rest) continue;
        if (pat->dpat_keys[j] && pat->dpat_keys[j]->str)
            excl[ne++] = pat->dpat_keys[j]->str;
    }
    int is_static = (src.struct_name && strcmp(src.struct_name, "CmcModule") != 0);
    CmcSym *s = cmc_env_lookup(&em->env, id->name);
    if (!is_static) {
        if (!s) e_linef(em, "mochi_val %s;", id->name);
        cmc_env_decl(&em->env, id->name, CT_MOCHI_VAL, global_sym ? SYM_GLOBAL : SYM_LOCAL);
        if (!em->dry)
            fprintf(stderr, "cmochi:%d:%d: warning: object rest on a non-static source "
                            "(rest bound to an empty object)\n", pat->line, pat->col);
        e_linef(em, "%s = mochi_obj_box(mochi_module_new());", id->name);
        return;
    }
    /* fabricate `{ f: <placeholder>, ... }` over src's remaining fields and let
     * cmc_register_shape create the shape; placeholder kinds are chosen so the
     * generated C field type matches the source field's type */
    CmcNode *obj = (CmcNode *)cmc_arena_alloc(ar, sizeof(CmcNode));
    memset(obj, 0, sizeof *obj);
    obj->kind = N_OBJ; obj->line = pat->line; obj->col = pat->col;
    CmcProp *props = (CmcProp *)cmc_arena_alloc(ar, sizeof(CmcProp) * 33);
    int on = 0;
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(src.struct_name, f);
        if (!fn) break;
        int skip = 0;
        for (int e = 0; e < ne; e++) if (strcmp(excl[e], fn) == 0) { skip = 1; break; }
        if (skip || on >= 32) continue;
        CmcType k = cmc_struct_field_kind(src.struct_name, fn);
        CmcNode *v = (CmcNode *)cmc_arena_alloc(ar, sizeof(CmcNode));
        memset(v, 0, sizeof *v);
        switch (k) {
        case CT_STR:  v->kind = N_STR;  v->str = "s"; break;
        case CT_BOOL: v->kind = N_BOOL; v->num = 0; break;
        case CT_ARR:  v->kind = N_ARR;  break;
        case CT_OBJ:  v->kind = N_NULL; break;   /* boxed at copy time */
        case CT_MOCHI_VAL: case CT_UNKNOWN: v->kind = N_NULL; break;
        default:      v->kind = N_NUM;  v->num = 0; break;
        }
        props[on].key = cmc_arena_strndup(ar, fn, strlen(fn));
        props[on].value = v;
        props[on].spread = 0;
        on++;
    }
    obj->props = props; obj->nprops = on;
        const char *sn = cmc_register_shape(ar, obj);
        const char *ov = tmp_name(em, "__rest");
        e_linef(em, "struct %s *%s = (struct %s *)CMC_ALLOC(sizeof(struct %s));", sn, ov, sn, sn);
        if (cmc_dk_is(sn)) e_linef(em, "%s->extra = NULL;", ov);
        for (int f = 0; f < on; f++) {
            const char *fi = cmc_field_ident(props[f].key);
            if (cmc_struct_field_kind(src.struct_name, props[f].key) == CT_OBJ)
                e_linef(em, "%s->%s = mochi_obj_box(%s->%s);", ov, fi, src.code, fi);
            else
                e_linef(em, "%s->%s = %s->%s;", ov, fi, src.code, fi);
        }
        /* re-type the binding to the struct: a mochi_val binding would read
         * `rest.b` through the dynamic adapter, which cannot see static fields */
        if (global_sym) {
            Buf db; b_init(&db);
            b_putf(&db, "static struct %s *%s;\n", sn, cmc_c_ident(id->name));
            b_put(&em->fn_extra, db.s);
            free(db.s);
        } else if (!s) e_linef(em, "struct %s *%s;", sn, id->name);
        s = cmc_env_decl(&em->env, id->name, CT_OBJ, global_sym ? SYM_GLOBAL : SYM_LOCAL);
        s->struct_name = sn; s->storage_type = CT_OBJ;
        e_linef(em, "%s = %s;", id->name, ov);
    }

/* Recursive destructuring binding: emit statements that bind every identifier
 * leaf of `pat` from `src`. Nested object/array patterns recurse via a temp. */
static void emit_destruct_pattern(Emit *em, CmcNode *pat, EStr src) {
    if (pat->kind == N_DESTRUCT_OBJ) {
        for (int j = 0; j < pat->ndpat; j++) {
            const char *key = pat->dpat_keys[j]->str;
            CmcNode *val = pat->dpat_vals[j];
            CmcNode *dv = NULL;
            if (val && val->kind == N_ASSIGN) { dv = val->rhs; val = val->lhs; }
            if (!val) continue;
            if (val->is_rest && val->kind == N_IDENT) {
                emit_obj_rest(em, pat, src, val, 0);
                continue;
            }
            if (val->kind == N_IDENT) {
                EStr ex = destruct_extract(em, src, key);
                /* the decl pre-pass does not walk nested patterns, so declare
                 * the binding here (boxed) before assigning it */
                if (!cmc_env_lookup(&em->env, val->name))
                    e_linef(em, "mochi_val %s;", val->name);
                cmc_env_decl(&em->env, val->name, CT_MOCHI_VAL, SYM_LOCAL);
                e_linef(em, "%s = %s;", val->name, ex.code);
                if (dv) {
                    EStr dvv = emit_expr(em, dv);
                    Buf db; b_init(&db); co_box(&db, dvv);
                    e_linef(em, "if (mochi_val_is_undef(%s)) %s = %s;", val->name, val->name, db.s);
                    free(db.s);
                }
            } else if (val->kind == N_DESTRUCT_OBJ || val->kind == N_DESTRUCT_ARR) {
                EStr ex = destruct_extract(em, src, key);
                const char *tn = tmp_name(em, "__nst");
                e_linef(em, "mochi_val %s = %s;", tn, ex.code);
                emit_destruct_pattern(em, val, estr(tn, CT_MOCHI_VAL, 0, 0, NULL));
            }
        }
    } else if (pat->kind == N_DESTRUCT_ARR) {
            for (int j = 0; j < pat->nelems; j++) {
                CmcNode *el = pat->elems[j];
                if (!el) continue;
                /* `[a, ...rest]` — the rest binding collects every element from j on,
                 * not element j alone */
                if (el->is_rest && el->kind == N_IDENT) {
                    if (!cmc_env_lookup(&em->env, el->name))
                        e_linef(em, "mochi_val %s;", el->name);
                    cmc_env_decl(&em->env, el->name, CT_MOCHI_VAL, SYM_LOCAL);
                    e_linef(em, "%s = mochi_arr_box(mochi_array_slice(mochi_arr_or_empty(%s), %d, mochi_arr_or_empty(%s)->len));",
                                            el->name, src.code, j, src.code);
                    continue;
                }
                /* `[a, b = 7]` — default applies only when the element is undefined */
                if (el->kind == N_ASSIGN && el->lhs && el->lhs->kind == N_IDENT) {
                    CmcNode *id = el->lhs;
                    if (!cmc_env_lookup(&em->env, id->name))
                        e_linef(em, "mochi_val %s;", id->name);
                    cmc_env_decl(&em->env, id->name, CT_MOCHI_VAL, SYM_LOCAL);
                    const char *tn = tmp_name(em, "__dfl");
                    e_linef(em, "mochi_val %s = mochi_array_get(mochi_arr_or_empty(%s), %d);", tn, src.code, j);
                    EStr dfl = emit_expr(em, el->rhs);
                    flush_pre(em);
                    e_linef(em, "%s = (mochi_val_is_undef(%s) ? (%s) : %s);", id->name, tn, dfl.code, tn);
                    continue;
                }
                if (el->kind == N_IDENT) {
                                if (!cmc_env_lookup(&em->env, el->name))
                                    e_linef(em, "mochi_val %s;", el->name);
                                cmc_env_decl(&em->env, el->name, CT_MOCHI_VAL, SYM_LOCAL);
                                /* a nested array source may already be a mochi_array*, in which
                                 * case it is passed through directly rather than boxed */
                                if (src.type == CT_ARR)
                                    e_linef(em, "%s = mochi_array_get(%s, %d);", el->name, src.code, j);
                                else
                                    e_linef(em, "%s = mochi_array_get(mochi_arr_or_empty(%s), %d);", el->name, src.code, j);
                } else if (el->kind == N_DESTRUCT_OBJ || el->kind == N_DESTRUCT_ARR) {
                const char *tn = tmp_name(em, "__nst");
                e_linef(em, "mochi_val %s = mochi_array_get(%s, %d);", tn, src.code, j);
                emit_destruct_pattern(em, el, estr(tn, CT_MOCHI_VAL, 0, 0, NULL));
            }
        }
    }
}

/* Public entry: bind every leaf of `pat` from an already-emitted `src`. */
void emit_destruct_from(Emit *em, CmcNode *pat, EStr src) {
    flush_pre(em);
    emit_destruct_pattern(em, pat, src);
}

void emit_var_decl(Emit *em, CmcNode *n) {
    for (int i = 0; i < n->nstmts; i++) {
        CmcNode *d = n->stmts[i];
        CmcNode *target = d->lhs;
        if (em->top_level && target) {
            const char *ffile, *fsym, *fsig;
            if (target->kind == N_IDENT && target->name &&
                cmc_ffi_call_parts(d->rhs, &ffile, &fsym, &fsig)) {
                Buf st; b_init(&st);
                cmc_ffi_emit_bind_stmts(em, &st, target->name, ffile, fsym);
                e_linef(em, "%s", st.s);
                free(st.s);
                continue;
            }
            if (target->kind == N_IDENT && target->name) {
                            Buf r; b_init(&r);
                            EStr e = d->rhs ? emit_expr(em, d->rhs)
                                            : estr("mochi_null()", CT_UNKNOWN, 0, 0, NULL);
                            flush_pre(em);
                            /* arrow assigned to a named var: display the var name in
                             * `[Function: name]` instead of the internal __cmc_fn_N */
                            if (d->rhs && d->rhs->kind == N_ARROW && e.code &&
                                strstr(e.code, "mochi_fn_box_n(")) {
                                /* the box ends with:  ..., "shimname")  — swap that
                                 * final literal for the declared variable name */
                                size_t len = strlen(e.code);
                                if (len > 3 && e.code[len - 1] == ')' && e.code[len - 2] == '\"') {
                                    size_t close = len - 2;      /* the closing quote */
                                    size_t open = close;
                                    while (open > 0 && e.code[open - 1] != '\"') open--;
                                    if (open > 0) {
                                        size_t namelen = strlen(target->name);
                                        char *nc = (char *)malloc(open + namelen + 2 + (len - close) + 1);
                                        if (nc) {
                                            memcpy(nc, e.code, open);
                                            memcpy(nc + open, target->name, namelen);
                                            strcpy(nc + open + namelen, e.code + close);
                                            e.code = nc;
                                        }
                                    }
                                }
                            }
                            CmcSym *gs = cmc_env_lookup(&em->env, target->name);
                                            /* `new Map()/Set()/Error()/...` are boxed runtime values; the
                                             * static pre-pass types every `new` as double, which would
                                             * declare the global as a plain double and lose the object. */
                                            if (d->rhs && d->rhs->is_new && d->rhs->obj &&
                                                                d->rhs->obj->kind == N_IDENT) {
                                                static const char *boxed_new[] = {"Map","Set","ArrayBuffer","Uint8Array",
                                                                                  "Proxy","Error","Function",NULL};
                                                for (int bi = 0; boxed_new[bi]; bi++)
                                                    if (!strcmp(d->rhs->obj->name, boxed_new[bi])) {
                                                        e.type = CT_MOCHI_VAL;
                                                        e.struct_name = NULL; e.ptr = 0;
                                                        if (gs) { gs->storage_type = CT_MOCHI_VAL; gs->type = CT_MOCHI_VAL; }
                                                        break;
                                                    }
                                            }
                                            if (!gs) gs = cmc_env_decl(&em->env, target->name, e.type, SYM_GLOBAL);
                CmcType gt = (gs->storage_type != CT_UNKNOWN) ? gs->storage_type : gs->type;
                if (gt == CT_UNKNOWN || gt == CT_VOID) gt = e.type;
                if (gt == CT_STR) co_str(em, &r, e);
                else if (gt == CT_BOOL) co_bool(em, &r, e);
                else if (cmc_is_numeric(gt)) co_num(em, &r, e);
                else if (gt == CT_MOCHI_VAL) co_box(&r, e);
                else b_putf(&r, "(%s)", e.code);
                e_linef(em, "%s = %s;", (gs && gs->kind == SYM_GLOBAL) ? gs->cname : target->name, r.s);
                free(r.s);
                continue;
            }
            /* Recursive destructuring: `const { a: { b } } = o` binds nested
             * patterns by extracting the parent key into a temp and recursing.
             * Only used when the pattern actually contains a nested pattern;
             * flat patterns keep the existing typed fast path below. */
            if ((target->kind == N_DESTRUCT_OBJ || target->kind == N_DESTRUCT_ARR) &&
                destruct_has_nested(target)) {
                EStr src = d->rhs ? emit_expr(em, d->rhs) : estr("mochi_null()", CT_MOCHI_VAL, 0, 0, NULL);
                flush_pre(em);
                emit_destruct_pattern(em, target, src);
                continue;
            }
            if (target->kind == N_DESTRUCT_OBJ || target->kind == N_DESTRUCT_ARR) {
                EStr src = d->rhs ? emit_expr(em, d->rhs) : estr("mochi_null()", CT_MOCHI_VAL, 0, 0, NULL);
                flush_pre(em);
                if (target->kind == N_DESTRUCT_OBJ) {
                    for (int j = 0; j < target->ndpat; j++) {
                        CmcNode *val = target->dpat_vals[j];
                        CmcNode *dv = NULL;
                        if (val && val->kind == N_ASSIGN) { dv = val->rhs; val = val->lhs; }
                        if (!val) continue;
                        if (val->is_rest && val->kind == N_IDENT) {
                            emit_obj_rest(em, target, src, val, 1);
                            continue;
                        }
                        if (val->kind != N_IDENT) continue;
                        const char *key = target->dpat_keys[j]->str;
                        cmc_env_decl(&em->env, val->name, CT_MOCHI_VAL, SYM_GLOBAL);
                        if (src.struct_name && !strcmp(src.struct_name, "CmcModule")) {
                            e_linef(em, "%s = mochi_module_get(%s, \"%s\");", val->name, src.code, key);
                        } else if (src.struct_name) {
                            const char *ft = cmc_struct_field_type(src.struct_name, key);
                            if (ft && (!strcmp(ft, "int") || !strcmp(ft, "int64_t") ||
                                       !strcmp(ft, "double") || !strcmp(ft, "short") ||
                                       !strcmp(ft, "long")))
                                e_linef(em, "%s = mochi_num((double)(%s->%s));",
                                        val->name, src.code, cmc_field_ident(key));
                            else if (ft && !strcmp(ft, "const char *"))
                                e_linef(em, "%s = mochi_str(%s->%s);",
                                        val->name, src.code, cmc_field_ident(key));
                            else if (ft && !strcmp(ft, "int"))
                                e_linef(em, "%s = mochi_bool(%s->%s);",
                                        val->name, src.code, cmc_field_ident(key));
                            else
                                e_linef(em, "%s = mochi_val_get(mochi_obj_box(%s), \"%s\");",
                                        val->name, src.code, key);
                        } else {
                            e_linef(em, "%s = mochi_val_get(%s, \"%s\");", val->name, src.code, key);
                        }
                        if (dv) {
                            EStr dvv = emit_expr(em, dv);
                            Buf db; b_init(&db); co_box(&db, dvv);
                            e_linef(em, "if (mochi_val_is_undef(%s)) %s = %s;", val->name, val->name, db.s);
                                                        free(db.s);
                        }
                    }
                } else {
                                    const char *arr = src.code;
                                    Buf ab; b_init(&ab);
                                    if (src.type != CT_ARR) {
                                        b_putf(&ab, "mochi_arr_or_empty(%s)", src.code);
                                        arr = ab.s;
                                    }
                                    for (int j = 0; j < target->nelems; j++) {
                                        CmcNode *el = target->elems[j];
                                        if (!el) continue;
                                        /* `[..., ...rest]` collects every remaining element, not one */
                                        if (el->is_rest && el->kind == N_IDENT) {
                                            cmc_env_decl(&em->env, el->name, CT_MOCHI_VAL, SYM_GLOBAL);
                                            e_linef(em, "%s = mochi_arr_box(mochi_array_slice(%s, %d, %s->len));",
                                                    el->name, arr, j, arr);
                                            continue;
                                        }
                                        /* `[a, b = 7]` — default only when the element is undefined */
                                        if (el->kind == N_ASSIGN && el->lhs && el->lhs->kind == N_IDENT) {
                                            CmcNode *id = el->lhs;
                                            cmc_env_decl(&em->env, id->name, CT_MOCHI_VAL, SYM_GLOBAL);
                                            const char *tn = tmp_name(em, "__dfl");
                                                                        e_linef(em, "mochi_val %s = mochi_array_get(%s, %d);", tn, arr, j);
                                                                        EStr dfl = emit_expr(em, el->rhs);
                                                                        flush_pre(em);
                                                                        Buf db; b_init(&db); co_box(&db, dfl);   /* default may be a double */
                                                                        e_linef(em, "%s = (mochi_val_is_undef(%s) ? (%s) : %s);", id->name, tn, db.s, tn);
                                                                        free(db.s);
                                            continue;
                                        }
                                        if (el->kind != N_IDENT) continue;
                                        cmc_env_decl(&em->env, el->name, CT_MOCHI_VAL, SYM_GLOBAL);
                                        e_linef(em, "%s = mochi_array_get(%s, %d);", el->name, arr, j);
                                    }
                                    free(ab.s);
                                }
                continue;
            }
        }
        if (target->kind == N_DESTRUCT_OBJ || target->kind == N_DESTRUCT_ARR) {
            EStr src = d->rhs ? emit_expr(em, d->rhs) : estr("0", CT_NULL, 0, 0, NULL);
            flush_pre(em);
            if (target->kind == N_DESTRUCT_OBJ) {
                const char *sname = src.struct_name;
                if (sname && strcmp(sname, "CmcModule") == 0) {
                    for (int j = 0; j < target->ndpat; j++) {
                        const char *key = target->dpat_keys[j]->str;
                        CmcNode *val = target->dpat_vals[j];
                        if (val && val->kind == N_ASSIGN) val = val->lhs;
                        if (!val) continue;
                        if (val->is_rest && val->kind == N_IDENT) {
                            emit_obj_rest(em, target, src, val, 0);
                            continue;
                        }
                        if (val->kind != N_IDENT) continue;
                        cmc_env_decl(&em->env, val->name, CT_MOCHI_VAL, SYM_LOCAL);
                        e_linef(em, "mochi_val %s = mochi_module_get(%s, \"%s\");", val->name, src.code, key);
                    }
                    continue;
                }
                for (int j = 0; j < target->ndpat; j++) {
                    const char *key = target->dpat_keys[j]->str;
                    CmcNode *val = target->dpat_vals[j];
                    CmcNode *dv = NULL;
                    if (val->kind == N_ASSIGN) { dv = val->rhs; val = val->lhs; } /* default value */
                    if (val->is_rest && val->kind == N_IDENT) {
                        emit_obj_rest(em, target, src, val, 0);
                        continue;
                    }
                    if (val->kind != N_IDENT) continue;
                    const char *ft = sname ? cmc_struct_field_type(sname, key) : NULL;
                    int has_field = (ft != NULL);
                    if (!ft) ft = "double";
                    CmcType vt = CT_DOUBLE;
                    if (strcmp(ft, "int") == 0) vt = CT_INT;
                    else if (strcmp(ft, "int64_t") == 0) vt = CT_INT64;
                    else if (strcmp(ft, "double") == 0) vt = CT_DOUBLE;
                    else if (strcmp(ft, "const char *") == 0) vt = CT_STR;
                    else if (strcmp(ft, "mochi_array *") == 0) vt = CT_ARR;
                    cmc_env_decl(&em->env, val->name, vt, SYM_LOCAL);
                    if (has_field) {
                        /* SROA: read the field directly, value stays in a register */
                        e_linef(em, "%s %s = %s->%s;", ft, val->name, src.code, cmc_field_ident(key));
                    } else {
                        e_linef(em, "%s %s = %s;", ft, val->name, (vt == CT_STR) ? "NULL" :
                                ((vt == CT_ARR) ? "NULL" : "0"));
                    }
                    /* best-effort default: struct fields default to 0 / NULL */
                    if (dv) {
                        EStr dvv = emit_expr(em, dv);
                        if (vt == CT_STR)
                            e_linef(em, "if (!%s) %s = (const char *)%s;", val->name, val->name, dvv.code);
                        else
                            e_linef(em, "if (%s == 0) %s = %s;", val->name, val->name, dvv.code);
                    }
                }
            } else {
                for (int j = 0; j < target->nelems; j++) {
                    CmcNode *el = target->elems[j];
                    if (!el || el->kind != N_IDENT) continue;
                    cmc_env_decl(&em->env, el->name, CT_MOCHI_VAL, SYM_LOCAL);
                    e_linef(em, "mochi_val %s = mochi_array_get(%s, %d);", el->name, src.code, j);
                }
            }
            continue;
        }
        if (target->kind != N_IDENT) continue;
        const char *name = target->name;
        if (d->rhs == NULL) {
            CmcType t = uninit_type(em, name);
            if (t == CT_UNKNOWN || t == CT_NULL || t == CT_UNDEF) t = CT_MOCHI_VAL;
            cmc_env_decl(&em->env, name, t, SYM_LOCAL);
            char *va = vol_decl_type(em, name, t, NULL);
            const char *init = (t == CT_STR || t == CT_OBJ) ? "NULL" :
                               (t == CT_MOCHI_VAL) ? "mochi_null()" : "0";
            if (va) { e_linef(em, "%s %s = %s;", va, name, init); free(va); }
            else if (t == CT_STR) e_linef(em, "const char *%s = NULL;", name);
            else if (t == CT_MOCHI_VAL) e_linef(em, "mochi_val %s = mochi_null();", name);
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
            fs->cname = name;
            cmc_ffi_emit_decl(em, name, sig);
            Buf st; b_init(&st);
            cmc_ffi_emit_bind_stmts(em, &st, name, file, symnm);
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
        if (var_needs_mochi(em, name)) {
            Buf bx; b_init(&bx); co_box(&bx, e);
            e.code = cmc_arena_strndup(em->ctx->arena, bx.s, strlen(bx.s));
            e.type = CT_MOCHI_VAL; e.struct_name = NULL; e.ptr = 0;
            free(bx.s);
        }
        /* a closure-captured `let` lives in a shared heap cell: every closure
         * must see the same binding, not a snapshot. */
        const char *cell = ref_cell_for(em, name);
        CmcType t = e.type;
        if (t == CT_UNDEF || t == CT_VOID || t == CT_UNKNOWN || t == CT_NULL) t = CT_MOCHI_VAL;
        CmcSym *s = cmc_env_decl(&em->env, name, t, SYM_LOCAL);
        s->struct_name = e.struct_name;
        if (t == CT_ARR) {
                            CmcType et = cmc_expr_elem_type(em, d->rhs);
                            if (getenv("CMC_DEBUG_ARR")) fprintf(stderr, "decl: name=%s rhs_kind=%d et=%d\n", name, d->rhs ? d->rhs->kind : -1, et);
                            if (et != CT_UNKNOWN) s->elem_type = et;
                        }
                s->heap = (t == CT_OBJ || t == CT_ARR) ? 1 : 0;
                Buf r; b_init(&r);
                switch (t) {
                    case CT_STR: co_str(em, &r, e); break;
                    case CT_BOOL: co_bool(em, &r, e); break;
                    case CT_INT: case CT_INT64: case CT_DOUBLE: co_num(em, &r, e); break;
                    case CT_MOCHI_VAL: co_box(&r, e); break;
                    case CT_OBJ: b_putf(&r, "(%s)", e.code); break;
                    case CT_ARR: b_putf(&r, "(%s)", e.code); break;
                    default: b_put(&r, e.code);
                }
                if (cell) {
                    /* the cell itself is heap-allocated; the symbol reads/writes through it */
                    if (t == CT_STR)
                        e_linef(em, "volatile const char **%s = (const char **)CMC_ALLOC(sizeof(const char *)); *%s = %s;", cell, cell, r.s);
                    else if (t == CT_MOCHI_VAL)
                        e_linef(em, "volatile mochi_val *%s = (mochi_val *)CMC_ALLOC(sizeof(mochi_val)); *%s = %s;", cell, cell, r.s);
                    else if (t == CT_BOOL)
                        e_linef(em, "volatile int *%s = (int *)CMC_ALLOC(sizeof(int)); *%s = %s;", cell, cell, r.s);
                    else if (t == CT_INT)
                        e_linef(em, "volatile int *%s = (int *)CMC_ALLOC(sizeof(int)); *%s = %s;", cell, cell, r.s);
                    else if (t == CT_INT64)
                        e_linef(em, "volatile long long *%s = (long long *)CMC_ALLOC(sizeof(long long)); *%s = %s;", cell, cell, r.s);
                    else if (t == CT_OBJ || t == CT_ARR)
                        e_linef(em, "volatile void *%s = (void *)CMC_ALLOC(sizeof(void *)); *%s = %s;", cell, cell, r.s);
                    else
                        e_linef(em, "volatile double *%s = (double *)CMC_ALLOC(sizeof(double)); *%s = %s;", cell, cell, r.s);
                    char cb[96]; snprintf(cb, sizeof cb, "(*%s)", cell);
                    s->cname = cmc_arena_strndup(em->ctx->arena, cb, strlen(cb));
                    free(r.s);
                    continue;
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

/* A bare/compound `{ }` block statement introduces a lexical scope; emit it
 * as its own C block with a pushed env scope so a `let`/`const` inside
 * shadows same-named outer bindings correctly and does not leak past the
 * block. Function bodies bypass this (emit_function calls emit_block and owns
 * its scope), so there is no double-scoping there. */
void emit_scoped_block(Emit *em, CmcNode *n) {
    int save_top = em->top_level;
    em->top_level = 0;          /* `let`/`const` inside a block are block-local */
    cmc_env_push(&em->env, em->ctx->arena);
    e_line(em, "{");
    emit_block(em, n);
    e_line(em, "}");
    cmc_env_pop(&em->env);
    em->top_level = save_top;
}

void emit_while(Emit *em, CmcNode *n) {
    em->pending_lbl = -1;   /* a labelled while has no C continue target */
    if (em->ctx->aot_hints) e_line(em, "/* @mochi.hot_loop */");
    EStr c = emit_expr(em, n->test);
    Buf cond; b_init(&cond);
    co_bool(em, &cond, c);
    e_linef(em, "while (%s) {", cond.s);
    free(cond.s);
    em->indent++;
    int saved_top = em->top_level;
    em->top_level = 0;
    int saved_sw = em->sw_d; em->sw_d = 0;
    emit_stmt(em, n->stmt);
    em->sw_d = saved_sw;
    em->top_level = saved_top;
    em->indent--;
    e_line(em, "}");
}

void emit_for(Emit *em, CmcNode *n) {
    if (em->ctx->aot_hints) e_line(em, "/* @mochi.hot_loop */");
    Buf head; b_init(&head);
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
    /* A labelled `for` loop needs a real continue target: C's `continue` only
     * reaches the innermost loop, and `continue outer` must run the OUTER
     * loop's update clause. So the update is moved out of the header into the
     * body, prefixed by the loop's continue label. */
    int li = em->pending_lbl; em->pending_lbl = -1;
        int labelled = (li >= 0 && li < em->lbl_d);
        const char *cont_lbl = labelled ? em->lbl_cont[li] : NULL;
    Buf updbuf; b_init(&updbuf);
    if (n->update && !defer_update) {
        /* for-update: the value is discarded, so i++/i-- lower to i += 1 directly */
        if (n->update->kind == N_UPDATE && n->update->lhs->kind == N_IDENT) {
            CmcSym *s = cmc_env_lookup(&em->env, n->update->lhs->name);
            const char *t = s ? s->cname : n->update->lhs->name;
            if (labelled) b_putf(&updbuf, "%s %s= 1", t, n->update->op > 0 ? "+" : "-");
            else b_putf(&head, "%s %s= 1", t, n->update->op > 0 ? "+" : "-");
        } else {
            EStr u = emit_expr(em, n->update);
            if (labelled) b_put(&updbuf, u.code);
            else b_put(&head, u.code);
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
        int saved_sw_f = em->sw_d; em->sw_d = 0;
                if (cont_lbl && li >= 0) em->lbl_hascont[li] = 1;
                const char *saved_cc = em->cur_cont;
                em->cur_cont = cont_lbl;
                emit_stmt(em, n->stmt);
                em->cur_cont = saved_cc;
                em->sw_d = saved_sw_f;
        if (cellvar && !defer_update) {
        CmcSym *ls2 = cmc_env_lookup(&em->env, n->init->stmts[0]->lhs->name);
        e_linef(em, "*%s = %s;", cellvar, ls2 ? ls2->cname : n->init->stmts[0]->lhs->name);
    }
    if (cellvar && defer_update) {
        CmcSym *ls2 = cmc_env_lookup(&em->env, n->init->stmts[0]->lhs->name);
        /* publish this iteration's value, run the update, publish again: a
         * closure called after the loop sees the final value (JS `var`) */
        if (cont_lbl) e_linef(em, "%s: ;", cont_lbl);
        e_linef(em, "*%s = %s;", cellvar, ls2 ? ls2->cname : n->init->stmts[0]->lhs->name);
        e_linef(em, "%s;", upd_text);
        e_linef(em, "*%s = %s;", cellvar, ls2 ? ls2->cname : n->init->stmts[0]->lhs->name);
    }
    if (cont_lbl) {
        /* the update clause lives here now, so `continue` (this loop) and
         * `continue lbl` (from an inner loop) both land on it */
        if (updbuf.s && updbuf.s[0]) e_linef(em, "%s: %s;", cont_lbl, updbuf.s);
        else e_linef(em, "%s: ;", cont_lbl);
    }
    free(updbuf.s);
    em->indent--;
    e_line(em, "}");
    if (cellvar) em->ref_n--;
}

void emit_forof(Emit *em, CmcNode *n) {
    em->pending_lbl = -1;   /* for-of has no update clause to label */
    if (em->ctx->aot_hints) e_line(em, "/* @mochi.hot_loop */");
    EStr arr = emit_expr(em, n->test);
    flush_pre(em);
    cmc_env_decl(&em->env, n->left->name, CT_MOCHI_VAL, SYM_LOCAL);
    const char *idx = tmp_name(em, "i");
    /* a `break` inside this loop breaks the LOOP, not an enclosing switch,
     * and the loop counts towards the labelled-continue depth check */
    int saved_sw = em->sw_d; em->sw_d = 0;
    em->loop_d++;
    if (arr.type == CT_STR) {
        /* `for (const ch of "abc")`: a string iterates its characters */
        e_linef(em, "for (size_t %s = 0; %s < strlen(%s); %s++) {", idx, idx, arr.code, idx);
        em->indent++;
        e_linef(em, "char %s_c[2]; %s_c[0] = (%s)[%s]; %s_c[1] = 0;", idx, idx, arr.code, idx, idx);
        e_linef(em, "mochi_val %s = mochi_str(mochi_map_strdup(%s_c));", n->left->name, idx);
        emit_stmt(em, n->stmt);
        em->indent--;
        e_line(em, "}");
        em->sw_d = saved_sw; em->loop_d--;
        return;
    }
    if (arr.type == CT_MOCHI_VAL) {
        e_linef(em, "for (size_t %s = 0; %s < mochi_val_length(%s); %s++) {", idx, idx, arr.code, idx);
        em->indent++;
        e_linef(em, "mochi_val %s = mochi_array_get(mochi_arr_or_empty(%s), %s);", n->left->name, arr.code, idx);
    } else {
        e_linef(em, "for (size_t %s = 0; %s < (%s)->len; %s++) {", idx, idx, arr.code, idx);
        em->indent++;
        e_linef(em, "mochi_val %s = (%s)->items[%s];", n->left->name, arr.code, idx);
    }
    emit_stmt(em, n->stmt);
    em->indent--;
    e_line(em, "}");
    em->sw_d = saved_sw; em->loop_d--;
}

void emit_forin(Emit *em, CmcNode *n) {
    em->pending_lbl = -1;   /* for-in has no update clause to label */
    if (em->ctx->aot_hints) e_line(em, "/* @mochi.hot_loop */");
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

/* A JS `switch` falls through into the next case, C's `switch/case` does the
 * same but only for an integer discriminant and only with the "no statement
 * between label and case" restriction the emitter cannot guarantee. The chain
 * of `} else if` this emitted before silently DROPPED fall-through
 * (`case 1: a(); case 2: b();` ran only `a()`), so cases are emitted as a goto
 * chain instead: the dispatch jumps to the first matching case label, and the
 * bodies follow each other in source order so C's own fall-through is exactly
 * JS's. `break` inside a case jumps to the switch end label. */
void emit_switch(Emit *em, CmcNode *n) {
    EStr disc = emit_expr(em, n->test);
    flush_pre(em);
    int ncases = n->ncases;
    char **conds = (char **)calloc((size_t)(ncases ? ncases : 1), sizeof(char *));
    int *cbody = (int *)calloc((size_t)(ncases ? ncases : 1), sizeof(int));
    int def = -1;
    for (int i = 0; i < ncases; i++) {
        CmcNode *c = n->cases[i];
        CmcNode *t = n->case_tests[i];
        int hb = 0;
        if (c) for (int j = 0; j < c->nstmts; j++)
            if (c->stmts[j]->kind != N_BREAK) { hb = 1; break; }
        cbody[i] = hb;
        Buf cond; b_init(&cond);
        if (t) {
            EStr ce = emit_expr(em, t);
            flush_pre(em);
            if (disc.type == CT_MOCHI_VAL || ce.type == CT_MOCHI_VAL) {
                Buf dl, cl; b_init(&dl); b_init(&cl);
                co_box(&dl, disc); co_box(&cl, ce);
                b_putf(&cond, "mochi_val_strict_eq(%s, %s)", dl.s, cl.s);
                free(dl.s); free(cl.s);
            } else if (disc.type == CT_STR || ce.type == CT_STR) {
                em->need_string = 1;
                b_putf(&cond, "strcmp(%s, %s) == 0", disc.code, ce.code);
            } else {
                b_putf(&cond, "(%s == %s)", disc.code, ce.code);
            }
        } else { b_put(&cond, "1"); def = i; }
        conds[i] = cond.s;
    }
    int sw = em->sw_n++;
        if (em->sw_d < 32) em->sw_no[em->sw_d++] = sw;
        e_line(em, "{");
    em->indent++;
    for (int i = 0; i < ncases; i++)
        if (n->case_tests[i]) e_linef(em, "if (%s) goto __cmc_sw_%d_c%d;", conds[i], sw, i);
    if (def >= 0 && cbody[def]) e_linef(em, "goto __cmc_sw_%d_c%d;", sw, def);
    else e_linef(em, "goto __cmc_sw_%d_end;", sw);
    for (int i = 0; i < ncases; i++) {
            CmcNode *c = n->cases[i];
            /* The goto chain above targets EVERY case label, including an empty
             * fall-through body (`case 2: case 3:`) — a C label must be defined
             * for each goto target, so emit a bare no-op label that falls into the
             * next case. */
            if (!c || c->nstmts == 0) {
                e_linef(em, "__cmc_sw_%d_c%d: ;", sw, i);
                continue;
            }
            e_linef(em, "__cmc_sw_%d_c%d: {", sw, i);
            em->indent++;
            emit_stmt(em, c);          /* the case block: C fall-through == JS */
            em->indent--;
            e_line(em, "}");
        }
    e_linef(em, "__cmc_sw_%d_end: ;", sw);
    em->indent--;
    e_line(em, "}");
    em->sw_d--;
    for (int i = 0; i < ncases; i++) free(conds[i]);
    free(conds); free(cbody);
}

static void declare_import_binding(Emit *em, const char *local, const char *exported,
                                   const char *path_lit, int namespace) {
    if (!local || !*local || cmc_env_lookup(&em->env, local)) return;
    em->need_modules = 1;
    if (namespace) {
        CmcSym *s = cmc_env_decl(&em->env, local, CT_OBJ, SYM_GLOBAL);
        s->struct_name = "CmcModule";
        b_putf(&em->fn_extra, "static CmcModule *%s;\n", local);
        b_putf(&em->mod_init, "%s = cmochi_require(%s);\n", local, path_lit);
    } else {
        cmc_env_decl(&em->env, local, CT_MOCHI_VAL, SYM_GLOBAL);
        Buf key; b_init(&key); c_lit(&key, exported ? exported : "default");
        b_putf(&em->fn_extra, "static mochi_val %s;\n", local);
        b_putf(&em->mod_init, "%s = mochi_module_get(cmochi_require(%s), %s);\n",
               local, path_lit, key.s);
        free(key.s);
    }
}

void emit_import(Emit *em, CmcNode *n) {
    const char *spec = n->str ? n->str : "";
    const char *resolved = cmc_canon_module(em->ctx, spec);
    Buf lit; b_init(&lit); c_lit(&lit, resolved);
    if (n->name && n->computed) {
        declare_import_binding(em, n->name, NULL, lit.s, 1);
    } else {
        if (n->name) declare_import_binding(em, n->name, "default", lit.s, 0);
        for (int i = 0; i < n->ndpat; i++) {
            const char *exported = n->dpat_keys && n->dpat_keys[i] ? n->dpat_keys[i]->str : "";
            const char *local = n->dpat_vals && n->dpat_vals[i] ? n->dpat_vals[i]->name : exported;
            declare_import_binding(em, local, exported, lit.s, 0);
        }
    }
    if (!n->name && n->ndpat == 0) {
        char side[64];
        snprintf(side, sizeof side, "cmc_import_side_%d", em->fnid++);
        b_putf(&em->fn_extra, "static CmcModule *%s;\n", side);
        b_putf(&em->mod_init, "%s = cmochi_require(%s);\n", side, lit.s);
        em->need_modules = 1;
    }
    free(lit.s);
}

void emit_export(Emit *em, CmcNode *n) {
    em->need_modules = 1;
    if (n->stmt) {
        emit_stmt(em, n->stmt);
        if (n->stmt->kind == N_FUNC) {
            CmcNode *f = n->stmt;
            const char *nm = f->name ? f->name : f->fname;
            CmcSym *s = cmc_env_lookup(&em->env, nm);
            const char *cname = (s && s->cname) ? s->cname : f->fname;
            Buf key; b_init(&key); c_lit(&key, nm);
            e_linef(em, "mochi_module_set(cmochi_module_root(), %s, mochi_fn_box_n(__shim_%s, NULL, %s));",
                    key.s, cname, key.s);
            free(key.s);
            return;
        }
        if (n->stmt->kind == N_VAR) {
            for (int i = 0; i < n->stmt->nstmts; i++) {
                CmcNode *d = n->stmt->stmts[i];
                if (!d || !d->lhs || d->lhs->kind != N_IDENT || !d->lhs->name) continue;
                Buf key; b_init(&key); c_lit(&key, d->lhs->name);
                CmcSym *s = cmc_env_lookup(&em->env, d->lhs->name);
                Buf val; b_init(&val);
                if (s && s->type == CT_MOCHI_VAL) b_put(&val, s->cname);
                else if (s && s->type == CT_STR) b_putf(&val, "mochi_str(%s)", s->cname);
                else if (s && (s->type == CT_INT || s->type == CT_INT64 || s->type == CT_DOUBLE || s->type == CT_BOOL))
                    b_putf(&val, "mochi_num(%s)", s->cname);
                else if (s && s->type == CT_ARR) b_putf(&val, "mochi_arr_box(%s)", s->cname);
                else b_put(&val, "mochi_undef()");
                e_linef(em, "mochi_module_set(cmochi_module_root(), %s, %s);", key.s, val.s);
                free(key.s); free(val.s);
            }
        }
        return;
    }
    if (n->lhs) {
        EStr e = emit_expr(em, n->lhs);
        flush_pre(em);
        Buf key, val; b_init(&key); b_init(&val);
        c_lit(&key, "default"); co_box(&val, e);
        e_linef(em, "mochi_module_set(cmochi_module_root(), %s, %s);", key.s, val.s);
        free(key.s); free(val.s);
    }
}

void emit_stmt(Emit *em, CmcNode *n) {
    flush_pre(em);
    switch (n->kind) {
        case N_VAR: emit_var_decl(em, n); break;
        case N_IMPORT: break; /* hoisted to file scope by emit_pass */
        case N_EXPORT: emit_export(em, n); break;
        case N_FUNC: break; /* hoisted above main() */
        case N_CLASS: break; /* hoisted above main() */
        case N_IF: emit_if(em, n); break;
        case N_WHILE: emit_while(em, n); break;
        case N_DOWHILE: {
                    em->pending_lbl = -1;   /* no C continue target for do-while */
                    e_line(em, "do {");
                    em->indent++;
                    int saved_sw_dw = em->sw_d; em->sw_d = 0;
                    emit_stmt(em, n->stmt);
                    em->sw_d = saved_sw_dw;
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
                    /* JS runs every enclosing `finally` before the function returns.
                     * Walk the stack innermost-first and emit each finally body here;
                     * fin_d is cleared while emitting so a `return` INSIDE a finally
                     * does not re-enter this path and loop. */
                    if (em->fin_d > 0) {
                        int nfin = em->fin_d;
                        em->fin_d = 0;
                        for (int fi = nfin - 1; fi >= 0; fi--) emit_stmt(em, em->fin_stk[fi]);
                    }
                    CmcType rt = em->cur_fn ? fn_return_type(em->cur_fn) : CT_VOID;
            if (n->lhs) {
                EStr e = emit_expr(em, n->lhs);
                Buf r; b_init(&r);
                if (rt == CT_STR) co_str(em, &r, e);
                else if (rt == CT_MOCHI_VAL) co_box(&r, e);
                else if (rt == CT_BOOL) co_bool(em, &r, e);
                else if (cmc_is_numeric(rt)) co_num(em, &r, e);
                else if (e.type == CT_STR) co_str(em, &r, e);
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
                if (rt == CT_STR) e_line(em, "return NULL;");
                else if (rt == CT_MOCHI_VAL) e_line(em, "return mochi_undef();");
                else e_line(em, "return 0;");
            };
            break;
        }
        case N_LABELED: {
                    /* `lbl: stmt` — JS labels only matter for break/continue.
                     * When the labelled statement is a loop, `break lbl` exits it and
                     * `continue lbl` continues it; otherwise the label is inert. */
                    CmcNode *st = n->stmt;
                    int is_loop = st && (st->kind == N_FOR || st->kind == N_WHILE ||
                                         st->kind == N_DOWHILE || st->kind == N_FOROF ||
                                         st->kind == N_FORIN);
                    int pushed = 0;
                    if (is_loop && em->lbl_d < 16) {
                        em->lbl_js[em->lbl_d] = n->name;
                        snprintf(em->lbl_end[em->lbl_d], 48, "__cmc_lbl_end_%d", em->sw_n++);
                        snprintf(em->lbl_cont[em->lbl_d], 48, "__cmc_lbl_cont_%d", em->sw_n++);
                        em->lbl_hascont[em->lbl_d] = 0;
                        em->lbl_loopd[em->lbl_d] = em->loop_d;
                                                em->lbl_d++;
                                                /* the loop emitter right below consumes this to know it
                                                 * is the labelled loop (a `for` then owns a continue
                                                 * label for `continue lbl` from inner loops) */
                                                em->pending_lbl = em->lbl_d - 1;
                                                pushed = 1;
                    }
                    emit_stmt(em, st);
                    if (pushed) {
                        em->lbl_d--;
                        e_linef(em, "%s: ;", em->lbl_end[em->lbl_d]);
                    }
                    break;
                }
                case N_BREAK: {
                    int hit = -1;
                    if (n->name) {
                        for (int i = em->lbl_d - 1; i >= 0; i--)
                            if (em->lbl_js[i] && strcmp(em->lbl_js[i], n->name) == 0) { hit = i; break; }
                    }
                    if (hit >= 0) {
                        /* leaves the labelled statement wherever it is in the nesting */
                        e_linef(em, "goto %s;", em->lbl_end[hit]);
                    } else if (n->name) {
                        fprintf(stderr, "cmochi: error: '%s' is not an enclosing loop label "
                                        "(break %s is not supported here)\n", n->name, n->name);
                        e_line(em, "break;");
                    } else if (em->sw_d > 0) {
                        /* inside a switch: break exits the switch, not an outer loop */
                        e_linef(em, "goto __cmc_sw_%d_end;", em->sw_no[em->sw_d - 1]);
                    } else {
                        e_line(em, "break;");
                    }
                    break;
                }
                case N_CONTINUE: {
                    int hit = -1;
                    if (n->name) {
                        for (int i = em->lbl_d - 1; i >= 0; i--)
                            if (em->lbl_js[i] && strcmp(em->lbl_js[i], n->name) == 0) { hit = i; break; }
                    }
                    /* `continue lbl` must run the TARGET loop's update clause.
                     * C's `continue` only reaches the innermost loop, so a
                     * labelled `for` gets a real label at its update (see
                     * emit_for) and the jump targets that label. */
                    if (hit >= 0 && em->lbl_hascont[hit]) {
                        e_linef(em, "goto %s;", em->lbl_cont[hit]);
                    } else if (hit >= 0 && em->loop_d - em->lbl_loopd[hit] == 1) {
                        e_line(em, "continue;");
                    } else if (hit >= 0) {
                        fprintf(stderr, "cmochi: error: 'continue %s' targets a non-innermost "
                                        "loop, which C has no jump for\n", n->name);
                        e_line(em, "continue;");
                    } else if (em->cur_cont) {
                        /* plain `continue` inside a labelled for-loop: the
                         * update clause moved into the body, so jump to it */
                        e_linef(em, "goto %s;", em->cur_cont);
                    } else {
                        e_line(em, "continue;");
                    }
                    break;
                }
        case N_BLOCK: emit_scoped_block(em, n); break;
        case N_SWITCH: emit_switch(em, n); break;
        case N_THROW: {
            /* real unwinding: longjmp to the innermost live try frame */
            EStr e = emit_expr(em, n->lhs);
            Buf r; b_init(&r);
            co_box(&r, e);
            flush_pre(em);
            e_linef(em, "mochi_throw_value(%s);", r.s);
            free(r.s);
            break;
        }
        case N_TRY: {
                    /* try { ... } catch (e) { ... } finally { ... }
                     * setjmp MUST be inline here: a longjmp into a frame that has
                     * already returned is UB, so the buffer is a local of this very
                     * function and only registered with the runtime frame stack.
                     * n->stmt = try body, n->alt = catch body, n->cons = finally body. */
                    e_linef(em, "{");
                    const char *jb = tmp_name(em, "jb");
                    e_linef(em, "MochiJmpBuf %s;", jb);
                    e_linef(em, "int %s_hit = (cmc_setjmp(%s) != 0);", jb, jb);
                    e_linef(em, "if (!%s_hit) {", jb);
                    em->indent++;
                    e_linef(em, "mochi_try_push(&%s);", jb);
                    /* the finally must run on the way out of the try body AND of the
                     * catch body, so it stays on the stack until both are emitted */
                    if (n->cons && em->fin_d < 8) em->fin_stk[em->fin_d++] = n->cons;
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
                            cmc_env_decl(&em->env, n->third->name, CT_MOCHI_VAL, SYM_LOCAL);
                            e_linef(em, "mochi_val %s = mochi_last_thrown_value;", n->third->name);
                        }
                        emit_stmt(em, n->alt);
                    }
                    em->indent--;
                    e_line(em, "}");
                    if (n->cons) emit_stmt(em, n->cons);
                    /* a try WITHOUT a catch must rethrow once the finally has run:
                     * swallowing the exception here would break the enclosing handler */
                    if (n->cons && !n->alt)
                        e_linef(em, "if (%s_hit) mochi_throw_value(mochi_last_thrown_value);", jb);
                    if (n->cons && em->fin_d > 0) em->fin_d--;
                    e_line(em, "}");
                    break;
                }
        case N_EXPRSTMT: {
                    EStr e = emit_expr(em, n->lhs);
                    flush_pre(em);
                    /* A void/undefined typed expression can still be a call with side
                     * effects (super(n), a void method). Dropping it by type silently
                     * discarded the statement, so emit whenever the code is non-empty. */
                    if (e.code && e.code[0]) {
                        e_linef(em, "(void)(%s);", e.code);
                    }
                    break;
                }
        default: break;
    }
}

/* ---------------------- function analysis ---------------------- */
