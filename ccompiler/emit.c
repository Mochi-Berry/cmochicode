/* emit.c — stage 4 driver: assemble structs, hoist functions/classes, emit main().
 * See emit_internal.h for shared state; per-concern code lives in
 * emit_helpers.c / emit_expr.c / emit_stmt.c / emit_class.c. */
#include "emit_internal.h"

/* One full emission pass over the program into em->out (and em->structs /
 * em->fn_extra). The global shape registry is mutated as a side effect, so a
 * first "dry" pass can discover type conflicts and widen fields BEFORE the
 * real pass emits reads that must already use the final (possibly dynamic)
 * field type. */
static void emit_pass(Emit *em, CmcCtx *ctx, CmcNode *program) {
    cstr_count_pass(em, program);   /* assignment counts first (invariance) */
    collect_cstr(em, program);

    int nfns = 0, nmain = 0, ncls = 0;
    CmcNode **fns = (CmcNode **)malloc(sizeof(CmcNode *) * (program->nstmts ? program->nstmts : 1));
    CmcNode **classes = (CmcNode **)malloc(sizeof(CmcNode *) * (program->nstmts ? program->nstmts : 1));
    CmcNode **main_body = (CmcNode **)malloc(sizeof(CmcNode *) * (program->nstmts ? program->nstmts : 1));
    for (int i = 0; i < program->nstmts; i++) {
        CmcNodeKind k = program->stmts[i]->kind;
        if (k == N_FUNC) fns[nfns++] = program->stmts[i];
        else if (k == N_CLASS) classes[ncls++] = program->stmts[i];
        else main_body[nmain++] = program->stmts[i];
    }

    /* classes first: their methods must exist before any function that uses `new` */
    for (int i = 0; i < ncls; i++) emit_class(em, classes[i]);

    /* hoist function symbols so recursion/forward calls resolve */
    for (int i = 0; i < nfns; i++) {
        CmcType ret = fn_return_type(fns[i]);
        if (ret == CT_VOID) ret = CT_INT;
        CmcSym *s = cmc_env_decl(&em->env, fns[i]->fname, ret, SYM_FUNC);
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
    e_line(em, "int main(void) {");
    em->indent++;
    if (em->ctx->enable_turboj) {
        e_line(em, "mochi_tj_init();");
        if (em->ctx->turboj_cache)
            e_linef(em, "mochi_tj_cache_attach(\"%s\");", em->ctx->turboj_cache);
        e_line(em, "mochi_tj_call_enter_n(\"main\", -1);");
    }
    if (nmain == 0) e_line(em, "(void)0;");
    for (int i = 0; i < nmain; i++) emit_stmt(em, main_body[i]);
    if (em->ctx->enable_turboj) {
        if (em->ctx->turboj_stats) e_line(em, "mochi_tj_stats_print();");
        if (em->ctx->turboj_cache) e_line(em, "mochi_tj_cache_flush();");
    }
    em->indent--;
    e_line(em, "return 0;");
    e_line(em, "}");

    free(fns); free(classes); free(main_body);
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
    emit_pass(&dry, ctx, program);
    free(dry.out.s); free(dry.structs.s); free(dry.pre.s); free(dry.fn_extra.s);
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
    emit_pass(&dry2, ctx, program);
    free(dry2.out.s); free(dry2.structs.s); free(dry2.pre.s); free(dry2.fn_extra.s);

    /* A shape that turned out to use a dynamic overflow map must not keep its
     * member-assign-promoted fields as static struct fields: those keys belong
     * in the map so JS insertion order (and the S_get/S_set dispatch) holds. */
    cmc_shape_flush_promotions();

    /* pass 2 (real): the shapes are final; emit the actual program. */
    Emit em;
    memset(&em, 0, sizeof(em));
    em.ctx = ctx;
    cmc_env_init(&em.env, ctx->arena);
    b_init(&em.out);
    b_init(&em.structs);
    b_init(&em.pre);
    b_init(&em.fn_extra);   /* file-scope helper slot (per-shape dispatch) */
    emit_pass(&em, ctx, program);

    Buf out; b_init(&out);
    b_put(&out, "/* generated by cmochicode (JS -> C99) — do not edit by hand */\n");
    b_put(&out, "#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n");
    if (em.need_stdint) b_put(&out, "#include <stdint.h>\n");
    if (em.need_math) b_put(&out, "#include <math.h>\n");
    b_put(&out, "#include \"cmochicode_rt.h\"\n");
    if (em.need_ffi) b_put(&out, "#include \"cmochi_ffi.h\"\n");
    if (ctx->enable_turboj) b_put(&out, "#include \"mochitj.h\"\n");
    b_put(&out, "\n");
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
            if (sn) b_putf(&decls, "static const char *%s_str(const struct %s *o);\n", sn, sn);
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
    if (em.fn_extra.len) { b_put(&out, em.fn_extra.s); b_put(&out, "\n"); }
    b_put(&out, em.out.s);
    free(em.out.s); free(em.structs.s); free(em.pre.s); free(em.fn_extra.s);
    return out.s;
}
