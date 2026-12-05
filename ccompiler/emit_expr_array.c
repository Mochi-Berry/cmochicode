/*
 * emit_expr_array.c — array methods (higher-order), rest/spread call args.
 *
 * Split out of the former monolithic emit_expr.c; behaviour is
 * unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_expr_parts.h"

void arg_has(Emit *em, CmcNode *arg, Buf *out)
{
    if (!arg) { b_put(out, "0"); return; }
    switch (arg->kind) {
        case N_NULL: case N_UNDEF: b_put(out, "0"); return;
        case N_IDENT: {
            CmcSym *s = cmc_env_lookup(&em->env, arg->name);
            b_put(out, (s && s->has_name) ? s->has_name : "1");
            return;
        }
        case N_MEMBER:
            if (arg->optional && arg->obj) {
                EStr o = emit_expr(em, arg->obj);
                b_putf(out, "(%s != NULL)", o.code);
                return;
            }
            b_put(out, "1"); return;
        default: b_put(out, "1"); return;
    }
}

/* Higher-order array methods (map/filter/reduce/forEach) with an inline arrow.
   The callback is not a C function pointer — the arrow body is INLINED into a
   C loop, so no closure/indirect-call machinery is needed. Only simple arrows
   with a single numeric (or two for reduce) ident parameter are supported;
   anything else degrades to a no-op `0` so the generated C still compiles. */

/* A callback body can emit statements of its own: array and object literals are
 * built as pre-lines, and those reference the per-iteration element variable, so
 * they must land INSIDE the loop. emit_arr_higher marks the loop-body position
 * with this marker; this helper splices the captured text in there. */
#define CMC_BODY_MARK "/*BODY*/"
static void splice_body(Buf *out, Buf *stmts, Buf *pre) {
    if ((!stmts->len) && (!pre->len)) return;
    char *p = out->s ? strstr(out->s, CMC_BODY_MARK) : NULL;
    if (!p) {  /* no marker: append (still inside the loop) */
        if (stmts->len) b_put(out, stmts->s);
        if (pre->len)   b_put(out, pre->s);
        return;
    }
    size_t head = (size_t)(p - out->s);
    Buf nb; b_init(&nb);
    b_putn(&nb, out->s, head);
    if (stmts->len) b_put(&nb, stmts->s);
    if (pre->len)   b_put(&nb, pre->s);
    b_put(&nb, out->s + head + strlen(CMC_BODY_MARK));
    free(out->s);
    *out = nb;
}

EStr emit_arr_higher(Emit *em, CmcNode *n, const char *prop, EStr o) {
    if (n->nargs < 1 || n->args[0]->kind != N_ARROW) return estr("0", CT_INT, 0, 0, NULL);
    CmcNode *fn = n->args[0];
    int np = fn->nparams ? fn->nparams : 0;
    if (np < 1 || fn->params[0]->kind != N_IDENT) return estr("0", CT_INT, 0, 0, NULL);
    const char *pname = fn->params[0]->name;
    const char *pname2 = (np > 1 && fn->params[1]->kind == N_IDENT) ? fn->params[1]->name : NULL;
    if (strcmp(prop, "reduce") == 0 && !pname2) return estr("0", CT_INT, 0, 0, NULL);

    /* the callback's first element comes from the receiver array, not from a
     * numeric default: string/object arrays must keep their element type. */
    CmcType et = CT_DOUBLE;
    CmcNode *arrn = (n->obj && n->obj->kind == N_MEMBER) ? n->obj->obj : NULL;
    if (arrn && arrn->kind == N_ARR && arrn->nelems > 0)
        et = cmc_type_of(em->ctx, &em->env, arrn->elems[0]);
    else if (arrn && arrn->kind == N_IDENT) {
        CmcSym *as = cmc_env_lookup(&em->env, arrn->name);
        if (as && as->elem_type != CT_UNKNOWN) et = as->elem_type;
    }
    if (et == CT_UNKNOWN || et == CT_VOID || et == CT_NULL || et == CT_UNDEF) et = CT_DOUBLE;
    Buf elem_init; b_init(&elem_init);
    b_put(&elem_init, "%s    ");
    if (et == CT_STR)
        b_put(&elem_init, "const char *%s = mochi_str_or_empty((%s)->items[%s]);\n");
    else if (et == CT_MOCHI_VAL)
        b_put(&elem_init, "mochi_val %s = (%s)->items[%s];\n");
    else if (et == CT_INT)
        /* the C type MUST match the symbol type: the printer picks %d/%lld/%g
         * from the symbol type, and printf with a mismatched vararg type is
         * undefined behaviour (a double read as int prints garbage/0). */
        b_put(&elem_init, "int %s = (int)mochi_val_num((%s)->items[%s]);\n");
    else if (et == CT_INT64)
        b_put(&elem_init, "int64_t %s = (int64_t)mochi_val_num((%s)->items[%s]);\n");
    else if (et == CT_BOOL)
        b_put(&elem_init, "int %s = mochi_val_bool((%s)->items[%s]);\n");
    else
        b_put(&elem_init, "double %s = mochi_val_num((%s)->items[%s]);\n");

    char li[32]; snprintf(li, sizeof li, "__i%d", em->tmp); em->tmp++;
    char ind[16]; for (int i = 0; i < em->indent; i++) ind[i] = ' '; ind[em->indent] = 0;
    Buf out_loop; b_init(&out_loop);
    /* statements/pre-lines the callback body itself emits (kept inside the loop) */
    Buf cap_stmts; b_init(&cap_stmts);
    Buf cap_pre;  b_init(&cap_pre);
    const char *result_name = NULL;
    int result_is_bool = 0;

    cmc_env_push(&em->env, em->ctx->arena);
    CmcType acc_t = (strcmp(prop, "reduce") == 0 || strcmp(prop, "reduceRight") == 0)
                     ? ((et == CT_STR || et == CT_MOCHI_VAL) ? et : CT_DOUBLE) : et;
    cmc_env_decl(&em->env, pname, acc_t, SYM_LOCAL);
    if (pname2) cmc_env_decl(&em->env, pname2, et, SYM_LOCAL);

    CmcNode *body_node = fn->body;
    if (body_node && body_node->kind == N_BLOCK && body_node->nstmts == 1)
        body_node = body_node->stmts[0];
    if (body_node && body_node->kind == N_EXPRSTMT && body_node->lhs) body_node = body_node->lhs;

    if (strcmp(prop, "forEach") == 0) {
        b_putf(&out_loop, "%sfor (size_t %s = 0; %s < (%s)->len; %s++) {\n", ind, li, li, o.code, li);
        b_putf(&out_loop, elem_init.s, ind, pname, o.code, li);
        b_put(&out_loop, "/*BODY*/");
        Buf bodys; b_init(&bodys);
        if (body_node) {
            Buf saved = em->out; Buf sp = em->pre;
            em->out = bodys; b_init(&em->pre);
            EStr be = emit_expr(em, body_node);
            cap_pre = em->pre;
            em->out = saved; em->pre = sp;
            if (be.type != CT_VOID && be.type != CT_UNDEF) b_putf(&bodys, "%s    (void)(%s);\n", ind, be.code);
        }
        b_put(&out_loop, bodys.s);
        b_putf(&out_loop, "%s}\n", ind);
        free(bodys.s);
    } else if (strcmp(prop, "some") == 0 || strcmp(prop, "every") == 0 || strcmp(prop, "find") == 0) {
        char res[32]; snprintf(res, sizeof res, "__r%d", em->tmp); em->tmp++;
        b_putf(&out_loop, "%sdouble %s = %s;\n", ind, res, (strcmp(prop, "every") == 0) ? "1" : "0");
        b_putf(&out_loop, "%sfor (size_t %s = 0; %s < (%s)->len; %s++) {\n", ind, li, li, o.code, li);
        b_putf(&out_loop, elem_init.s, ind, pname, o.code, li);
        b_put(&out_loop, "/*BODY*/");
        Buf bodyc; b_init(&bodyc);
        if (body_node) {
            Buf saved = em->out; Buf sp = em->pre;
            em->out = bodyc; b_init(&em->pre);
            EStr be = emit_expr(em, body_node);
            cap_stmts = em->out; cap_pre = em->pre;
            em->out = saved; em->pre = sp;
            b_put(&bodyc, be.code);
        }
        const char *bc = bodyc.len ? bodyc.s : "0";
        if (strcmp(prop, "some") == 0)
            b_putf(&out_loop, "%s    if (%s) { %s = 1; break; }\n", ind, bc, res);
        else if (strcmp(prop, "every") == 0)
            b_putf(&out_loop, "%s    if (!(%s)) { %s = 0; break; }\n", ind, bc, res);
        else
            b_putf(&out_loop, "%s    if (%s) { %s = %s; break; }\n", ind, bc, res, pname);
        b_putf(&out_loop, "%s}\n", ind);
        free(bodyc.s);
        result_name = cmc_arena_strndup(em->ctx->arena, res, strlen(res));
        if (strcmp(prop, "some") == 0 || strcmp(prop, "every") == 0) result_is_bool = 1;
    } else if (strcmp(prop, "findLast") == 0) {
        char res[32]; snprintf(res, sizeof res, "__r%d", em->tmp); em->tmp++;
        b_putf(&out_loop, "%sdouble %s = 0;\n", ind, res);
        b_putf(&out_loop, "%sfor (size_t %s = (%s)->len; %s-- > 0; ) {\n", ind, li, o.code, li);
        b_putf(&out_loop, elem_init.s, ind, pname, o.code, li);
        Buf bodyc; b_init(&bodyc);
        if (body_node) {
            Buf saved = em->out; Buf sp = em->pre;
            em->out = bodyc; b_init(&em->pre);
            EStr be = emit_expr(em, body_node);
            cap_stmts = em->out; cap_pre = em->pre;
            em->out = saved; em->pre = sp;
            b_put(&bodyc, be.code);
        }
        const char *bc = bodyc.len ? bodyc.s : "0";
        b_putf(&out_loop, "%s    if (%s) { %s = %s; break; }\n", ind, bc, res, pname);
        b_putf(&out_loop, "%s}\n", ind);
        free(bodyc.s);
        result_name = cmc_arena_strndup(em->ctx->arena, res, strlen(res));
    } else if (strcmp(prop, "sort") == 0) {
        if (!pname2) { b_putf(&out_loop, "%s(void)mochi_array_sort(%s);\n", ind, o.code); }
        else {
            char i1[32], j1[32];
            snprintf(i1, sizeof i1, "__si%d", em->tmp); em->tmp++;
            snprintf(j1, sizeof j1, "__sj%d", em->tmp); em->tmp++;
            b_putf(&out_loop, "%sfor (size_t %s = 0; %s + 1 < (%s)->len; %s++) {\n", ind, i1, i1, o.code, i1);
            b_putf(&out_loop, "%s    for (size_t %s = %s + 1; %s < (%s)->len; %s++) {\n", ind, j1, i1, j1, o.code, j1);
            b_putf(&out_loop, elem_init.s, ind, pname, o.code, i1);
            b_putf(&out_loop, elem_init.s, ind, pname2, o.code, j1);
            b_put(&out_loop, "/*BODY*/");
            Buf bodyc; b_init(&bodyc);
            if (body_node) {
                Buf saved = em->out; em->out = bodyc;
                EStr be = emit_expr(em, body_node);
                em->out = saved;
                b_put(&bodyc, be.code);
            }
            const char *bc = bodyc.len ? bodyc.s : "0";
            b_putf(&out_loop, "%s        if ((double)(%s) > 0) { mochi_val __sw = (%s)->items[%s]; (%s)->items[%s] = (%s)->items[%s]; (%s)->items[%s] = __sw; }\n",
                ind, bc, o.code, i1, o.code, i1, o.code, j1, o.code, j1, o.code, i1);
            b_putf(&out_loop, "%s    }\n%s}\n", ind, ind);
            free(bodyc.s);
        }
        result_name = cmc_arena_strndup(em->ctx->arena, o.code, strlen(o.code));
    } else if (strcmp(prop, "reduceRight") == 0) {
        char acc[32];  snprintf(acc,  sizeof acc,  "__acc%d", em->tmp); em->tmp++;
        int str_acc = (et == CT_STR || et == CT_MOCHI_VAL);
        int has_init = (n->nargs >= 2);
        /* JS reduceRight with no init starts acc at the LAST element and walks
         * down from len-2; with an init it walks from the last element. */
        if (str_acc) {
            if (has_init) { Buf iv; b_init(&iv); co_str(em, &iv, emit_expr(em, n->args[1]));
                           b_putf(&out_loop, "%sconst char *%s = %s;\n", ind, acc, iv.s); free(iv.s); }
            else { char idx[96]; snprintf(idx, sizeof idx, "(size_t)((%s)->len - 1)", o.code);
                   b_putf(&out_loop, "%sconst char *%s = (%s)->items[%s].s;\n", ind, acc, o.code, idx); }
        } else {
            if (has_init) { Buf iv; b_init(&iv); co_num(em, &iv, emit_expr(em, n->args[1]));
                           b_putf(&out_loop, "%sdouble %s = %s;\n", ind, acc, iv.s); free(iv.s); }
            else { char idx[96]; snprintf(idx, sizeof idx, "(size_t)((%s)->len - 1)", o.code);
                   b_putf(&out_loop, "%sdouble %s = mochi_val_num((%s)->items[%s]);\n", ind, acc, o.code, idx); }
        }
        /* with init: walk all elements (acc = init). Without: acc already holds
         * the last element, so walk from len-1 down (indices len-2..0). */
        if (has_init) b_putf(&out_loop, "%sfor (size_t %s = (%s)->len; %s-- > 0; ) {\n", ind, li, o.code, li);
        else          b_putf(&out_loop, "%sfor (size_t %s = (%s)->len - 1; %s-- > 0; ) {\n", ind, li, o.code, li);
        if (str_acc) b_putf(&out_loop, "%s    const char *%s = %s;\n", ind, pname, acc);
        else         b_putf(&out_loop, "%s    double %s = %s;\n", ind, pname, acc);
        b_put(&out_loop, "/*BODY*/");
        b_putf(&out_loop, elem_init.s, ind, pname2, o.code, li);
        Buf bodyc; b_init(&bodyc);
        if (body_node) {
            Buf saved = em->out; Buf sp = em->pre;
            em->out = bodyc; b_init(&em->pre);
            EStr be = emit_expr(em, body_node);
            cap_stmts = em->out; cap_pre = em->pre;
            em->out = saved; em->pre = sp;
            b_put(&bodyc, be.code);
        }
        if (str_acc) b_putf(&out_loop, "%s    %s = (const char *)(%s);\n", ind, acc, bodyc.len ? bodyc.s : "\"\"");
        else         b_putf(&out_loop, "%s    %s = (%s);\n", ind, acc, bodyc.len ? bodyc.s : "0");
        b_putf(&out_loop, "%s}\n", ind);
        free(bodyc.s);
        result_name = cmc_arena_strndup(em->ctx->arena, acc, strlen(acc));
    } else {
        char outv[32]; snprintf(outv, sizeof outv, "__out%d", em->tmp);
        char acc[32];  snprintf(acc,  sizeof acc,  "__acc%d", em->tmp);
        int idx_param = (strcmp(prop, "map") == 0 || strcmp(prop, "filter") == 0 ||
                         strcmp(prop, "flatMap") == 0);
        if (idx_param) {
            b_putf(&out_loop, "%smochi_array *%s = mochi_array_new();\n", ind, outv);
            b_putf(&out_loop, "%sfor (size_t %s = 0; %s < (%s)->len; %s++) {\n", ind, li, li, o.code, li);
            b_putf(&out_loop, elem_init.s, ind, pname, o.code, li);
            if (pname2)
                b_putf(&out_loop, "%s    int %s = (int)%s;\n", ind, pname2, li);
            b_put(&out_loop, "/*BODY*/");
        } else {
            b_putf(&out_loop, "%sdouble %s = 0;\n", ind, acc);
            b_putf(&out_loop, "%sfor (size_t %s = 0; %s < (%s)->len; %s++) {\n", ind, li, li, o.code, li);
            b_putf(&out_loop, "%s    double %s = %s;\n", ind, pname, acc);
            b_put(&out_loop, "/*BODY*/");
            b_putf(&out_loop, elem_init.s, ind, pname2, o.code, li);
        }
        Buf bodyc; b_init(&bodyc);
        CmcType btype = CT_UNKNOWN;
        if (body_node) {
            Buf saved = em->out; Buf sp = em->pre;
            em->out = bodyc; b_init(&em->pre);
            EStr be = emit_expr(em, body_node);
            cap_stmts = em->out; cap_pre = em->pre;
            em->out = saved; em->pre = sp;
            b_put(&bodyc, be.code);
            btype = be.type;
        }
        if (strcmp(prop, "flatMap") == 0) {
            /* the callback returns an array: box it, flatten once after the loop */
            const char *bcf = bodyc.len ? bodyc.s : "0";
            if (btype == CT_STR)
                b_putf(&out_loop, "%s    mochi_array_push(%s, mochi_str((%s)));\n", ind, outv, bcf);
            else if (btype == CT_ARR)
                b_putf(&out_loop, "%s    mochi_array_push(%s, mochi_arr_box((%s)));\n", ind, outv, bcf);
            else
                b_putf(&out_loop, "%s    mochi_array_push(%s, mochi_num((double)(%s)));\n", ind, outv, bcf);
        } else if (strcmp(prop, "map") == 0) {
            if (btype == CT_STR)
                b_putf(&out_loop, "%s    mochi_array_push(%s, mochi_str((%s)));\n", ind, outv, bodyc.len ? bodyc.s : "\"\"");
            else
                b_putf(&out_loop, "%s    mochi_array_push(%s, mochi_num((double)(%s)));\n", ind, outv, bodyc.len ? bodyc.s : "0");
        } else if (strcmp(prop, "filter") == 0) {
            b_putf(&out_loop, "%s    if (%s) mochi_array_push(%s, (%s)->items[%s]);\n", ind, bodyc.len ? bodyc.s : "0", outv, o.code, li);
        } else {
            b_putf(&out_loop, "%s    %s = (%s);\n", ind, acc, bodyc.len ? bodyc.s : "0");
        }
        b_putf(&out_loop, "%s}\n", ind);
        free(bodyc.s);
        if (idx_param)
            result_name = cmc_arena_strndup(em->ctx->arena, outv, strlen(outv));
        else
            result_name = cmc_arena_strndup(em->ctx->arena, acc, strlen(acc));
    }
    free(elem_init.s);
    cmc_env_pop(&em->env);
    splice_body(&out_loop, &cap_stmts, &cap_pre);
    /* the loop is a statement: push to pre-lines so it precedes the current stmt */
    b_put(&em->pre, out_loop.s);
    free(out_loop.s);
    if (result_name) {
        if (strcmp(prop, "flatMap") == 0) {
            char *flat = (char *)malloc(strlen(result_name) + 32);
            sprintf(flat, "mochi_array_flat(%s)", result_name);
            return estr(flat, CT_ARR, o.ptr, 0, NULL);
        }
        if (strcmp(prop, "map") == 0 || strcmp(prop, "filter") == 0 || strcmp(prop, "sort") == 0)
            return estr(result_name, CT_ARR, o.ptr, 0, NULL);
        if (result_is_bool) return estr(result_name, CT_BOOL, 0, 0, NULL);
        if (strcmp(prop, "reduceRight") == 0 &&
            (et == CT_STR || et == CT_MOCHI_VAL)) return estr(result_name, CT_STR, 0, 0, NULL);
        return estr(result_name, CT_DOUBLE, 0, 0, NULL);
    }
    return estr("0", CT_INT, 0, 0, NULL);
}

/* pack args[ri..] into a fresh mochi_array (emitted as pre-lines); returns the name */

const char *build_rest_array(Emit *em, EStr *args, int ri, int nargs) {
    const char *name = tmp_name(em, "rest");
    Buf l; b_init(&l);
    b_putf(&l, "mochi_array *%s = mochi_array_new();", name);
    e_preline(em, l.s);
    free(l.s);
    for (int i = ri; i < nargs; i++) {
        Buf pl; b_init(&pl);
        if (args[i].type == CT_STR)
            b_putf(&pl, "mochi_array_push(%s, mochi_str(%s));", name, args[i].code);
        else
            b_putf(&pl, "mochi_array_push(%s, mochi_num(%s));", name, args[i].code);
        e_preline(em, pl.s);
        free(pl.s);
    }
    return name;
}

/* ---- call spread: dynamic-arity argument materialization ----
 * A call with a `...expr` arg has a runtime-dependent arity, which cannot be
 * expressed as a fixed C argument list. We materialize the entire argument
 * sequence into a fresh mochi_array* (spread args expanded element-by-element),
 * then read each callee parameter position out of it with a bounds guard.
 * This is the dynamic-typing path: static calls (no spread) keep the fast
 * fixed-arity lowering above. */
int has_call_spread(CmcNode *n) {
    for (int i = 0; i < n->nargs; i++)
        if (n->args[i] && n->args[i]->is_spread) return 1;
    return 0;
}
const char *build_call_arg_array(Emit *em, CmcNode *n, EStr *args) {
    const char *name = tmp_name(em, "cargs");
    Buf l; b_init(&l);
    b_putf(&l, "mochi_array *%s = mochi_array_new();", name);
    e_preline(em, l.s);
    free(l.s);
    for (int i = 0; i < n->nargs; i++) {
        Buf pl; b_init(&pl);
        if (n->args[i]->is_spread)
            /* expand the runtime array's elements (mochi_val boxed) */
            b_putf(&pl, "for (int __s%d = 0; __s%d < (%s)->len; __s%d++) mochi_array_push(%s, (%s)->items[__s%d]);",
                   i, i, args[i].code, i, name, args[i].code, i);
        else if (args[i].type == CT_STR)
            b_putf(&pl, "mochi_array_push(%s, mochi_str(%s));", name, args[i].code);
        else
            b_putf(&pl, "mochi_array_push(%s, mochi_num(%s));", name, args[i].code);
        e_preline(em, pl.s);
        free(pl.s);
    }
    return name;
}
/* bounds-guarded read of parameter position `pos` from the materialized args */
void emit_cargs_arg(Buf *b, const char *cargs, int pos, CmcType pt) {
    if (pt == CT_STR)
        b_putf(b, "((%s)->len > %d ? mochi_val_str(mochi_array_get(%s, %d)) : (const char *)0)",
               cargs, pos, cargs, pos);
    else if (pt == CT_BOOL)
        b_putf(b, "((%s)->len > %d ? mochi_val_bool(mochi_array_get(%s, %d)) : 0)",
               cargs, pos, cargs, pos);
    else if (pt == CT_MOCHI_VAL)
        /* the element itself, no coercion; a missing one is `undefined` */
        b_putf(b, "((%s)->len > %d ? mochi_array_get(%s, %d) : mochi_undef())",
               cargs, pos, cargs, pos);
    else if (pt == CT_ARR || pt == CT_OBJ)
        b_putf(b, "((%s)->len > %d ? mochi_array_get(%s, %d).p : NULL)",
               cargs, pos, cargs, pos);
    else
        b_putf(b, "((%s)->len > %d ? mochi_val_num(mochi_array_get(%s, %d)) : NAN)",
               cargs, pos, cargs, pos);
}
void emit_cargs_has(Buf *b, const char *cargs, int pos) {
    b_putf(b, "((%s)->len > %d)", cargs, pos);
}

/* ---------------------- classes ---------------------- */

/* env-free literal type inference for class fields / returns */
/* collect field names used in a string context (`"..." + this.f` etc.).
   These fields must be const char * even if their init RHS is a bare param. */

/* Object.assign(tgt, src): a per-shape-pair helper copies src's fields into
 * tgt (shared fields directly, extra fields via the overflow map), so the
 * assignment follows JS semantics for both static and dynamic keys. */