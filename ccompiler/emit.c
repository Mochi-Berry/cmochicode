/* emit.c — stage 4 driver: assemble structs, hoist functions/classes, emit main().
 * See emit_internal.h for shared state; per-concern code lives in
 * emit_helpers.c / emit_expr.c / emit_stmt.c / emit_class.c. */
#include "emit_internal.h"

/* One full emission pass over the program into em->out (and em->structs /
 * em->fn_extra). The global shape registry is mutated as a side effect, so a
 * first "dry" pass can discover type conflicts and widen fields BEFORE the
 * real pass emits reads that must already use the final (possibly dynamic)
 * field type. */
static void decl_topvar_global(Emit *em, const char *name, const char **seen, int *ns) {
    if (!name || !*name) return;
    for (int i = 0; i < *ns; i++) if (!strcmp(seen[i], name)) return;
    if (*ns < 256) seen[(*ns)++] = name;
    CmcSym *s = cmc_env_lookup(&em->env, name);
    if (s && s->native_sig) return;
    CmcType t = (s && s->storage_type != CT_UNKNOWN) ? s->storage_type : (s ? s->type : CT_MOCHI_VAL);
    const char *tn = cmc_type_name(t);
    if (t == CT_STR) tn = "const char *";
    else if (t == CT_OBJ && s && s->struct_name) {
        Buf sb; b_init(&sb);
        b_putf(&sb, "struct %s *", s->struct_name);
        tn = cmc_arena_strndup(em->ctx->arena, sb.s, strlen(sb.s));
        free(sb.s);
    }
    b_putf(&em->fn_extra, "static %s %s;\n", tn, cmc_c_ident(name));
}

static void decl_topvar_globals(Emit *em, CmcNode **body, int n) {
    const char *seen[256]; int ns = 0;
    for (int i = 0; i < n; i++) {
        CmcNode *nd = body[i];
        if (!nd || nd->kind != N_VAR) continue;
        for (int j = 0; j < nd->nstmts; j++) {
            CmcNode *d = nd->stmts[j];
            CmcNode *rhs = d->rhs;
            if (cmc_ffi_call_parts(rhs, NULL, NULL, NULL)) continue;
            CmcNode *t = d->lhs;
            if (!t) continue;
            if (t->kind == N_IDENT) decl_topvar_global(em, t->name, seen, &ns);
            else if (t->kind == N_DESTRUCT_OBJ) {
                for (int k = 0; k < t->ndpat; k++) {
                    CmcNode *v = t->dpat_vals[k];
                    if (v && v->kind == N_ASSIGN) v = v->lhs;
                    if (v && v->kind == N_IDENT) decl_topvar_global(em, v->name, seen, &ns);
                }
            } else if (t->kind == N_DESTRUCT_ARR) {
                            for (int k = 0; k < t->nelems; k++) {
                                CmcNode *v = t->elems[k];
                                if (v && v->kind == N_ASSIGN) v = v->lhs;   /* `[a = 7]` default */
                                if (v && v->kind == N_IDENT) decl_topvar_global(em, v->name, seen, &ns);
                            }
                        }
        }
    }
}

static void decl_topvar_names(Emit *em, CmcNode *nd) {
    if (!nd || nd->kind != N_VAR) return;
    for (int i = 0; i < nd->nstmts; i++) {
        CmcNode *d = nd->stmts[i];
        CmcNode *target = d->lhs;
        if (!target) continue;
        if (target->kind == N_IDENT && target->name) {
            const char *ffile, *fsym, *fsig;
            if (cmc_ffi_call_parts(d->rhs, &ffile, &fsym, &fsig)) {
                cmc_ffi_declare_named(em, target->name, ffile, fsym, fsig);
                continue;
            }
            CmcType t = CT_MOCHI_VAL;
            const char *sn = NULL;
            if (d->rhs && d->rhs->kind == N_CALL && d->rhs->obj &&
                d->rhs->obj->kind == N_IDENT && d->rhs->obj->name &&
                !strcmp(d->rhs->obj->name, "require")) {
                t = CT_OBJ; sn = "CmcModule";
            } else if (d->rhs && d->rhs->kind == N_CALL && d->rhs->is_new &&
                       d->rhs->obj && d->rhs->obj->kind == N_IDENT && d->rhs->obj->name) {
                /* `var c = new Counter(...)`: the class symbol already exists
                 * (classes are emitted first), so keep the concrete struct. */
                CmcSym *cs = cmc_env_lookup(&em->env, d->rhs->obj->name);
                                if (getenv("CMC_DEBUG_ARR"))
                                    fprintf(stderr, "newvar: %s is_new=1 cs=%p cs_type=%d cs_sn=%s\n",
                                            d->rhs->obj->name, (void*)cs, cs ? cs->type : -1,
                                            (cs && cs->struct_name) ? cs->struct_name : "?");
                                if (cs && cs->struct_name) { t = CT_OBJ; sn = cs->struct_name; }
                                                                else {
                                                                    /* builtin constructors produce a boxed runtime
                                                                     * value (Map/Set/Error/...), never a plain double */
                                                                    static const char *boxed_new[] = {"Map","Set","ArrayBuffer",
                                                                        "Uint8Array","Proxy","Error","Function",NULL};
                                                                    t = CT_MOCHI_VAL; sn = NULL;
                                                                    for (int bi = 0; boxed_new[bi]; bi++)
                                                                        if (!strcmp(d->rhs->obj->name, boxed_new[bi])) { t = CT_MOCHI_VAL; break; }
                                                                    if (t != CT_MOCHI_VAL) t = cmc_type_of(em->ctx, &em->env, d->rhs);
                                                                }
            } else if (d->rhs && d->rhs->kind == N_OBJ) {
                            t = CT_OBJ; sn = cmc_register_shape(em->ctx->arena, d->rhs);
                        } else if (d->rhs && d->rhs->kind == N_STR && d->rhs->is_regex) {
                            /* a /pattern/flags literal is a boxed runtime value (like the
                             * builtin constructors); keep the RegExp struct_name so the
                             * method dispatch (.test/.match/.replace) sees it. */
                            t = CT_MOCHI_VAL; sn = "RegExp";
                                                    } else if (d->rhs) {
                t = cmc_type_of(em->ctx, &em->env, d->rhs);
                if (t == CT_UNKNOWN || t == CT_NULL || t == CT_UNDEF || t == CT_VOID)
                    t = CT_MOCHI_VAL;
            }
            CmcSym *s = cmc_env_decl(&em->env, target->name, t, SYM_GLOBAL);
                        s->storage_type = t;
                        s->struct_name = sn;
                        if (t == CT_ARR && d->rhs)
                            s->elem_type = cmc_expr_elem_type(em, d->rhs);
        }
        else if (target->kind == N_DESTRUCT_OBJ) {
            for (int j = 0; j < target->ndpat; j++) {
                CmcNode *v = target->dpat_vals[j];
                if (v && v->kind == N_ASSIGN) v = v->lhs;
                if (v && v->kind == N_IDENT && v->name) {
                    CmcSym *g = cmc_env_decl(&em->env, v->name, CT_MOCHI_VAL, SYM_GLOBAL);
                    g->storage_type = CT_MOCHI_VAL;
                }
            }
        } else if (target->kind == N_DESTRUCT_ARR) {
                    for (int j = 0; j < target->nelems; j++) {
                        CmcNode *v = target->elems[j];
                        if (v && v->kind == N_ASSIGN) v = v->lhs;   /* `[a = 7]` default */
                        if (v && v->kind == N_IDENT && v->name) {
                            CmcSym *g = cmc_env_decl(&em->env, v->name, CT_MOCHI_VAL, SYM_GLOBAL);
                            g->storage_type = CT_MOCHI_VAL;
                        }
                    }
                }

    }
}

static void emit_pass(Emit *em, CmcCtx *ctx, CmcNode *program) {
    cstr_count_pass(em, program);   /* assignment counts first (invariance) */
    collect_cstr(em, program);

    /* ES imports are file-scope declarations: hoist them above functions so
     * imported bindings resolve inside hoisted function bodies as well. */
    for (int i = 0; i < program->nstmts; i++)
        if (program->stmts[i]->kind == N_IMPORT) emit_import(em, program->stmts[i]);

    int nfns = 0, nmain = 0, ncls = 0;
    CmcNode **fns = (CmcNode **)malloc(sizeof(CmcNode *) * (program->nstmts ? program->nstmts : 1));
    CmcNode **classes = (CmcNode **)malloc(sizeof(CmcNode *) * (program->nstmts ? program->nstmts : 1));
    CmcNode **main_body = (CmcNode **)malloc(sizeof(CmcNode *) * (program->nstmts ? program->nstmts : 1));
    for (int i = 0; i < program->nstmts; i++) {
        CmcNodeKind k = program->stmts[i]->kind;
        if (k == N_EXPORT && program->stmts[i]->stmt &&
            program->stmts[i]->stmt->kind == N_FUNC) {
            fns[nfns++] = program->stmts[i]->stmt;
            main_body[nmain++] = program->stmts[i];
        } else if (k == N_FUNC) fns[nfns++] = program->stmts[i];
        else if (k == N_CLASS) classes[ncls++] = program->stmts[i];
        else main_body[nmain++] = program->stmts[i];
    }

    /* classes first: their methods must exist before any function that uses
     * `new`, and before top-level var types are derived from `new X(...)` */
    for (int i = 0; i < ncls; i++) emit_class(em, classes[i]);

    /* top-level bindings must be visible to hoisted functions/methods so their
     * capture analysis can resolve names before main() emits the declarations.
     * Classes are already emitted, so `var c = new Counter(...)` can copy the
     * concrete struct name here instead of falling back to mochi_val. */
    for (int i = 0; i < nmain; i++) decl_topvar_names(em, main_body[i]);
    decl_topvar_globals(em, main_body, nmain);

    /* hoist function symbols so recursion/forward calls resolve */
    for (int i = 0; i < nfns; i++) {
        CmcType ret = fns[i] && fns[i]->is_generator ? CT_MOCHI_VAL : fn_return_type(fns[i]);
        if (ret == CT_VOID) ret = CT_INT;
        const char *jsname = fns[i]->name ? fns[i]->name : fns[i]->fname;
        CmcSym *s = cmc_env_decl(&em->env, jsname, ret, SYM_FUNC);
        s->cname = fns[i]->fname;
        s->func_node = fns[i];
    }

    for (int i = 0; i < nfns; i++) {
        em->cur_fn = fns[i];
        emit_function(em, fns[i]);
        em->cur_fn = NULL;
    }

    em->cur_fn = NULL;
    /* deferred-type pre-pass: `var x;` gets its type from first assignment */
    {
        CmcNode mb; memset(&mb, 0, sizeof(mb));
        mb.kind = N_BLOCK; mb.stmts = main_body; mb.nstmts = nmain;
        uninit_prepass(em, &mb);
    }
    /* setjmp rule: names assigned inside a try/catch must be volatile in main */
    {
        CmcNode vb; memset(&vb, 0, sizeof(vb));
        vb.kind = N_BLOCK; vb.stmts = main_body; vb.nstmts = nmain;
        vol_pass(em, &vb);
    }
    if (ctx->module_name) {
        char iname[256];
        size_t k, w = 0;
        snprintf(iname, sizeof iname, "cmc_init_%s", ctx->module_name);
        for (k = 0; iname[k]; k++) {
            char ch = iname[k];
            if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                (ch >= '0' && ch <= '9') || ch == '_') iname[w++] = ch;
            else iname[w++] = '_';
        }
        iname[w] = 0;
        e_linef(em, "void %s(void) {", iname);
    } else e_line(em, "int main(void) {");
    em->indent++;
    if (em->mod_init.s) b_put(&em->out, em->mod_init.s);
    if (nmain == 0) e_line(em, "(void)0;");
    em->top_level = 1;
    for (int i = 0; i < nmain; i++) emit_stmt(em, main_body[i]);
    em->top_level = 0;
    em->indent--;
    if (!ctx->module_name) e_line(em, "return 0;");
    e_line(em, "}");

    free(fns); free(classes); free(main_body);
}

/* Minimal module-object runtime used by require/import/module.exports lowering.
 * It is emitted only when the source actually touches the module system. */
static void emit_module_prelude(Buf *out) {
    b_put(out,
        "static CmcModule *cmochi_module_root(void) { return cmc_runtime_current(); }\n"
        "static CmcModule *cmochi_require(const char *id) { return cmc_runtime_require(id); }\n"
        "static mochi_val cmochi_undefined(const char *name) {\n"
        "    CmcModule *m = mochi_module_new();\n"
        "    mochi_module_set(m, \"__name\", mochi_str(name));\n"
        "    return mochi_obj_box(m);\n"
        "}\n\n");
}

char *cmc_emit(CmcCtx *ctx, CmcNode *program) {
    /* pass 1 (dry): discovers shape type conflicts and widens fields so that
     * the real pass already sees the final field types on every read. The
     * generated text is discarded; only the global shape registry persists. */
    cmc_param_shapes_reset();
    /* pass 1 (dry): discovers shape type conflicts, widens fields, and
     * records call-site shapes for polymorphic object params. */
    Emit dry;
    memset(&dry, 0, sizeof(dry));
    dry.ctx = ctx;
    cmc_env_init(&dry.env, ctx->arena);
    b_init(&dry.out);
    b_init(&dry.structs);
    b_init(&dry.pre);
    b_init(&dry.fn_extra);
    b_init(&dry.fn_fwd);
    b_init(&dry.mod_init);
    emit_pass(&dry, ctx, program);
    free(dry.out.s); free(dry.structs.s); free(dry.pre.s); free(dry.fn_extra.s); free(dry.fn_fwd.s); free(dry.mod_init.s);
    /* pass 1b (dry again): the param shapes from pass 1 let function bodies
     * record the shapes they pass on (transitive object params). */
    Emit dry2;
    memset(&dry2, 0, sizeof(dry2));
    dry2.ctx = ctx;
    cmc_env_init(&dry2.env, ctx->arena);
    b_init(&dry2.out);
    b_init(&dry2.structs);
    b_init(&dry2.pre);
    b_init(&dry2.fn_extra);
    b_init(&dry2.fn_fwd);
    b_init(&dry2.mod_init);
    emit_pass(&dry2, ctx, program);
    free(dry2.out.s); free(dry2.structs.s); free(dry2.pre.s); free(dry2.fn_extra.s); free(dry2.fn_fwd.s); free(dry2.mod_init.s);

    /* A shape that turned out to use a dynamic overflow map must not keep its
     * member-assign-promoted fields as static struct fields: those keys belong
     * in the map so JS insertion order (and the S_get/S_set dispatch) holds. */
    cmc_shape_flush_promotions();

    /* pass 2 (real): the shapes are final; emit the actual program. */
    Emit em;
    memset(&em, 0, sizeof(em));
    em.pending_lbl = -1;
    em.ctx = ctx;
    cmc_env_init(&em.env, ctx->arena);
    b_init(&em.out);
    b_init(&em.structs);
    b_init(&em.pre);
    b_init(&em.fn_extra);   /* file-scope helper slot (per-shape dispatch) */
    b_init(&em.fn_fwd);
    b_init(&em.mod_init);
    emit_pass(&em, ctx, program);

    Buf out; b_init(&out);
    b_put(&out, "/* generated by cmochicode (JS -> C99) — do not edit by hand */\n");
    b_put(&out, "#ifndef MOCHI_HOT\n");
    b_put(&out, "# if defined(__GNUC__) || defined(__clang__)\n");
    b_put(&out, "#  define MOCHI_HOT __attribute__((hot))\n");
    b_put(&out, "# else\n");
    b_put(&out, "#  define MOCHI_HOT\n");
    b_put(&out, "# endif\n");
    b_put(&out, "#endif\n");
    b_put(&out, "#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n");
    if (em.need_stdint) b_put(&out, "#include <stdint.h>\n");
    if (em.need_math) b_put(&out, "#include <math.h>\n");
    b_put(&out, "#include \"cmochicode_rt.h\"\n");
    if (em.need_ffi) b_put(&out, "#include \"cmochi_ffi.h\"\n");
    b_put(&out, "\n");
    if (em.need_modules) emit_module_prelude(&out);
    /* emit concrete struct definitions for every registered object shape */
    for (int si = 0; si < cmc_shape_count(); si++) {
        const char *sn = cmc_shape_name(si);
        if (!sn) continue;
        b_putf(&em.structs, "typedef struct %s {\n", sn);
        int fc = cmc_shape_field_count(si);
        for (int j = 0; j < fc; j++) {
            const char *fn = cmc_shape_field_name(si, j);
            const char *ft = cmc_shape_field_type(si, j);
            if (!fn || !ft) continue;
            b_putf(&em.structs, "    %s %s;\n", ft, fn);
        }
        if (cmc_dk_is(sn)) b_putf(&em.structs, "    mochi_map *extra;\n");
        b_putf(&em.structs, "} %s;\n\n", sn);
    }
    if (em.structs.len) { b_put(&out, em.structs.s); b_put(&out, "\n"); }
    /* every shape gets a _str formatter (nested objects recurse through it);
     * forward-declare first so mutually-referencing shapes compile */
    {
        Buf decls; b_init(&decls);
        for (int si = 0; si < cmc_shape_count(); si++) {
            const char *sn = cmc_shape_name(si);
            if (sn) {
                b_putf(&decls, "static const char *%s_str(const struct %s *o);\n", sn, sn);
                b_putf(&decls, "static const char *%s_json(const struct %s *o);\n", sn, sn);
            }
        }
        if (decls.len) { b_put(&out, decls.s); b_put(&out, "\n"); }
        free(decls.s);
        for (int si = 0; si < cmc_shape_count(); si++) {
            const char *sn = cmc_shape_name(si);
            if (sn) cmc_emit_str_helper(&em, sn);
        }
        /* and JSON.stringify formatters */
        for (int si = 0; si < cmc_shape_count(); si++) {
            const char *sn = cmc_shape_name(si);
            if (sn) cmc_emit_json_helper(&em, sn);
        }
    }
    if (em.fn_fwd.len) { b_put(&out, em.fn_fwd.s); b_put(&out, "\n"); }
    if (em.fn_extra.len) { b_put(&out, em.fn_extra.s); b_put(&out, "\n"); }
    b_put(&out, em.out.s);
    free(em.out.s); free(em.structs.s); free(em.pre.s); free(em.fn_extra.s); free(em.fn_fwd.s);
    return out.s;
}
