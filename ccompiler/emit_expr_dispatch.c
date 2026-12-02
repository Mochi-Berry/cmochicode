/*
 * emit_expr_dispatch.c — dispatcher, type inference and function bodies.
 *
 * Split out of the former monolithic emit_expr.c; behaviour is
 * unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_expr_parts.h"

EStr emit_expr(Emit *em, CmcNode *n) {
    if (!n) return estr("0", CT_NULL, 0, 0, NULL);
    switch (n->kind) {
        case N_NUM: case N_BIGINT: case N_STR: case N_BOOL:
        case N_NULL: case N_UNDEF: return emit_literal(em, n);
        case N_IDENT: return emit_ident(em, n);
        case N_MEMBER: return emit_member(em, n);
        case N_BIN: return emit_bin(em, n);
        case N_UNARY: return emit_unary(em, n);
        case N_ASSIGN: return emit_assign(em, n);
        case N_UPDATE: return emit_update(em, n);
        case N_COND: return emit_cond(em, n);
        case N_ARR: return emit_array(em, n);
        case N_OBJ: return emit_object(em, n);
        case N_TEMPLATE: return emit_template(em, n);
        case N_CALL: return emit_call(em, n);
        case N_ARROW: return emit_arrow(em, n);
        case N_SEQ: return n->nstmts ? emit_expr(em, n->stmts[n->nstmts - 1]) : estr("0", CT_UNDEF, 0, 0, NULL);
        case N_THIS: {
        /* inside a lifted class method: the enclosing struct pointer */
        CmcSym *s = cmc_env_lookup(&em->env, "this");
        if (em->this_name && s) return estr(em->this_name, CT_OBJ, 0, 1, s->struct_name);
        if (em->this_name) return estr(em->this_name, CT_OBJ, 0, 1, NULL);
        return estr("0", CT_UNKNOWN, 0, 0, NULL);
    }
        default: return estr("0", CT_UNKNOWN, 0, 0, NULL);
    }
}

/* ---------------------- deferred-type pre-pass ----------------------
   `var x;` (declarator with no init) gets its C type from the FIRST
   assignment `x = <expr>` in the program. JS hoists `var` to function
   scope, so we record across the whole main body, then resolve from the
   first assignment we meet (string -> const char*, number -> double). */

/* env-free: is this expression a string (literal, template, or concat)? */
static int is_str_expr(CmcNode *a) {
    if (!a) return 0;
    if (a->kind == N_STR || a->kind == N_TEMPLATE) return 1;
    if (a->kind == N_BIN && a->op == TK_PLUS)
        return is_str_expr(a->lhs) || is_str_expr(a->rhs);
    return 0;
}
/* The shape of the object literal a function returns. Lets object spread and
 * polymorphic dispatch know the source's real fields instead of guessing
 * (a call used to lose the shape, so `{...mk()}` could not copy anything). */
const char *fn_return_shape(Emit *em, CmcNode *fn) {
    if (!fn || !fn->body) return NULL;
    CmcNode *stack[512]; int sp = 0;
    stack[sp++] = fn->body;
    while (sp) {
        CmcNode *cur = stack[--sp];
        if (!cur) continue;
        if (cur->kind == N_RETURN && cur->lhs && cur->lhs->kind == N_OBJ)
            return cmc_register_shape(em->ctx->arena, cur->lhs);
        if (cur->kind == N_BLOCK) for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i];
        else if (cur->kind == N_IF) { stack[sp++] = cur->test; stack[sp++] = cur->cons; stack[sp++] = cur->alt; }
        else if (cur->kind == N_WHILE || cur->kind == N_DOWHILE || cur->kind == N_FOROF) { stack[sp++] = cur->test; stack[sp++] = cur->stmt; }
        else if (cur->kind == N_FOR) { stack[sp++] = cur->init; stack[sp++] = cur->test; stack[sp++] = cur->update; stack[sp++] = cur->stmt; }
        else if (cur->kind == N_VAR) for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i];
        else if (cur->kind == N_EXPRSTMT) stack[sp++] = cur->lhs;
        else if (cur->kind == N_TRY) { stack[sp++] = cur->stmt; stack[sp++] = cur->alt; }
        else if (cur->kind == N_THROW) stack[sp++] = cur->lhs;
        else if (cur->kind == N_FUNC || cur->kind == N_CLASS) { /* nested scope */ }
        else if (cur->lhs) stack[sp++] = cur->lhs;
    }
    return NULL;
}
CmcType fn_return_type(CmcNode *fn) {
    CmcType ret = CT_VOID;
    int saw = 0;
    CmcNode *stack[512]; int sp = 0;
    stack[sp++] = fn->body;
    while (sp) {
        CmcNode *cur = stack[--sp];
        if (!cur) continue;
        if (cur->kind == N_RETURN && cur->lhs) {
            saw = 1;
            CmcType t = CT_DOUBLE;
            CmcNode *a = cur->lhs;
            if (a->kind == N_STR) t = CT_STR;
            else if (a->kind == N_BOOL) t = CT_BOOL;
            else if (a->kind == N_NUM) t = (a->num == (long long)a->num) ? CT_INT : CT_DOUBLE;
            else if (a->kind == N_BIGINT) t = CT_INT64;
            else if (a->kind == N_NULL) t = CT_NULL;
            else if (a->kind == N_ARR) t = CT_ARR;
            else if (a->kind == N_OBJ) t = CT_OBJ;
            else if (a->kind == N_ARROW || a->kind == N_FUNC) t = CT_MOCHI_VAL;
            else if (a->kind == N_CALL && a->obj && a->obj->kind == N_IDENT) {
                /* a call through a boxed callable (var/param callee) */
                const char *cn = a->obj->name;
                int isparam = 0;
                for (int i = 0; i < fn->nparams; i++)
                    if (fn->params[i]->kind == N_IDENT && fn->params[i]->name && !strcmp(fn->params[i]->name, cn)) { isparam = 1; break; }
                if (isparam) t = CT_MOCHI_VAL;
            }
            else if (is_str_expr(a)) t = CT_STR; /* concat / template */
            if (ret == CT_VOID) ret = t;
            else if (t == CT_STR || ret == CT_STR) ret = CT_STR;
            else if (t == CT_DOUBLE || ret == CT_DOUBLE) ret = CT_DOUBLE;
        }
        if (cur->kind == N_BLOCK) for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i];
        else if (cur->kind == N_IF) { stack[sp++] = cur->test; stack[sp++] = cur->cons; stack[sp++] = cur->alt; }
        else if (cur->kind == N_WHILE || cur->kind == N_DOWHILE || cur->kind == N_FOROF) { stack[sp++] = cur->test; stack[sp++] = cur->stmt; }
        else if (cur->kind == N_FOR) { stack[sp++] = cur->init; stack[sp++] = cur->test; stack[sp++] = cur->update; stack[sp++] = cur->stmt; }
        else if (cur->kind == N_VAR) for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i];
        else if (cur->kind == N_EXPRSTMT) stack[sp++] = cur->lhs;
        else if (cur->kind == N_RETURN) stack[sp++] = cur->lhs;
        else if (cur->kind == N_TRY) { stack[sp++] = cur->stmt; stack[sp++] = cur->alt; }
        else if (cur->kind == N_THROW) stack[sp++] = cur->lhs;
        else if (cur->kind == N_FUNC || cur->kind == N_CLASS) { /* nested: separate scope */ }
        else if (cur->lhs) stack[sp++] = cur->lhs;
    }
    /* expression-bodied arrow: infer from the body expression */
    if (!saw && fn->is_expr_body && fn->body) {
        CmcNode *b = fn->body;
        if (b->kind == N_EXPRSTMT && b->lhs) b = b->lhs;
        if (b->kind == N_NUM) return (b->num == (long long)b->num) ? CT_INT : CT_DOUBLE;
        if (b->kind == N_STR) return CT_STR;
        if (b->kind == N_BOOL) return CT_BOOL;
        if (b->kind == N_BIGINT) return CT_INT64;
        if (b->kind == N_NULL) return CT_NULL;
        if (b->kind == N_ARR) return CT_ARR;
        if (b->kind == N_OBJ) return CT_OBJ;
        if (b->kind == N_ARROW || b->kind == N_FUNC) return CT_MOCHI_VAL;
        if (b->kind == N_BIN) {
            if (b->op == TK_PLUS) {
                /* string concat if either side is a string literal */
                CmcNode *l = b->lhs, *r = b->rhs;
                if ((l->kind == N_STR && r->kind == N_STR) ||
                    (l->kind == N_STR) || (r->kind == N_STR)) return CT_STR;
            }
            if (b->op == TK_LT || b->op == TK_GT || b->op == TK_LE || b->op == TK_GE ||
                b->op == TK_EQEQ || b->op == TK_NE || b->op == TK_ANDAND || b->op == TK_OROR)
                return CT_BOOL;
            if (b->op == TK_SLASH) return CT_DOUBLE;
            /* arithmetic: emit_arrow resolves unknown params to CT_INT */
            return CT_INT;
        }
        if (b->kind == N_CALL) return CT_INT;
    }
    return saw ? ret : CT_VOID;
}

CmcType infer_param_type_lite(Emit *em, CmcNode *fn, const char *pname) {
    int has_double = 0, has_str = 0;
    CmcNode *stack[512]; int sp = 0;
    stack[sp++] = fn->body ? fn->body : fn;
    while (sp) {
        CmcNode *cur = stack[--sp];
        if (!cur) continue;
        if (cur->kind == N_BIN) {
            if (cur->op == TK_SLASH) has_double = 1;
            if (cur->lhs->kind == N_IDENT && strcmp(cur->lhs->name, pname) == 0) {
                if (is_str_expr(cur->rhs)) has_str = 1;
                else if (cur->rhs->kind == N_NUM && cur->rhs->num != (long long)cur->rhs->num) has_double = 1;
            }
            if (cur->rhs->kind == N_IDENT && strcmp(cur->rhs->name, pname) == 0) {
                if (is_str_expr(cur->lhs)) has_str = 1;
                else if (cur->lhs->kind == N_NUM && cur->lhs->num != (long long)cur->lhs->num) has_double = 1;
            }
            stack[sp++] = cur->lhs; stack[sp++] = cur->rhs;
        } else if (cur->kind == N_BLOCK) { for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i]; }
        else if (cur->kind == N_IF) { stack[sp++] = cur->test; stack[sp++] = cur->cons; stack[sp++] = cur->alt; }
        else if (cur->kind == N_WHILE || cur->kind == N_DOWHILE || cur->kind == N_FOROF) { stack[sp++] = cur->test; stack[sp++] = cur->stmt; }
        else if (cur->kind == N_FOR) { stack[sp++] = cur->init; stack[sp++] = cur->test; stack[sp++] = cur->update; stack[sp++] = cur->stmt; }
        else if (cur->kind == N_VAR) for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i];
        else if (cur->kind == N_EXPRSTMT) stack[sp++] = cur->lhs;
        else if (cur->kind == N_RETURN) stack[sp++] = cur->lhs;
        else if (cur->kind == N_CALL) {
            /* a param used as the callee of a call is a boxed callable */
            if (cur->obj && cur->obj->kind == N_IDENT && cur->obj->name &&
                !strcmp(cur->obj->name, pname)) return CT_MOCHI_VAL;
            stack[sp++] = cur->obj; for (int i = 0; i < cur->nargs; i++) stack[sp++] = cur->args[i];
        }
        else if (cur->kind == N_MEMBER) { stack[sp++] = cur->obj; stack[sp++] = cur->prop; }
        else if (cur->kind == N_ASSIGN) { stack[sp++] = cur->lhs; stack[sp++] = cur->rhs; }
        else if (cur->kind == N_UNARY) stack[sp++] = cur->lhs;
        else if (cur->kind == N_COND) { stack[sp++] = cur->lhs; stack[sp++] = cur->rhs; stack[sp++] = cur->third; }
    }
    if (has_str) return CT_STR;
    if (has_double) return CT_DOUBLE;
    return CT_INT;
}

/* ---------------------- function declaration emission ---------------------- */

void emit_function(Emit *em, CmcNode *fn) {
    CmcType ret = fn_return_type(fn);
    if (ret == CT_VOID) ret = CT_INT;
    const char *rshape = (ret == CT_OBJ) ? fn_return_shape(em, fn) : NULL;
    CmcType *pt = (CmcType *)malloc(sizeof(CmcType) * (fn->nparams ? fn->nparams : 1));
    for (int i = 0; i < fn->nparams; i++) {
        if (fn->params[i]->kind == N_IDENT) {
            const char *psh = cmc_param_shape(fn->fname, fn->params[i]->name);
            CmcType ct = cmc_param_type(fn->fname, fn->params[i]->name);
            pt[i] = psh ? CT_OBJ : (ct != CT_UNKNOWN ? ct : infer_param_type_lite(em, fn, fn->params[i]->name));
        } else pt[i] = CT_DOUBLE;
    }
    vol_pass(em, fn->body);
    cmc_env_push(&em->env, em->ctx->arena);
    Buf sig; b_init(&sig);
    if (rshape) b_putf(&sig, "static struct %s * %s(", rshape, fn->fname);
    else b_putf(&sig, "static %s %s(", cmc_type_name(ret), fn->fname);
    for (int i = 0; i < fn->nparams; i++) {
        if (i) b_put(&sig, ", ");
        if (fn->params[i]->is_rest && fn->params[i]->kind == N_IDENT) {
            b_putf(&sig, "mochi_array *%s", fn->params[i]->name);
            cmc_env_decl(&em->env, fn->params[i]->name, CT_ARR, SYM_PARAM);
        } else if (fn->params[i]->kind == N_IDENT) {
            const char *psh = cmc_param_shape(fn->fname, fn->params[i]->name);
            if (psh) {
                b_putf(&sig, "struct %s * %s", psh, fn->params[i]->name);
                CmcSym *ps = cmc_env_decl(&em->env, fn->params[i]->name, CT_OBJ, SYM_PARAM);
                ps->struct_name = psh;
            } else {
                b_putf(&sig, "%s %s", cmc_type_name(pt[i]), fn->params[i]->name);
                cmc_env_decl(&em->env, fn->params[i]->name, pt[i], SYM_PARAM);
            }
        } else b_put(&sig, "double p");
    }
    b_put(&sig, ") {");
    e_line(em, sig.s);
    if (em->ctx->enable_turboj)
        e_linef(em, "mochi_tj_call_enter_n(\"%s\", %d);", fn->fname, fn->nparams);
    free(sig.s);
    em->indent++;
    emit_block(em, fn->body);
    em->indent--;
    e_line(em, "}");
    /* first-class shim: uniform callable ABI for this function */
    {
        Buf sh; b_init(&sh);
        /* forward decl so the shim can call the (later-defined) function */
        if (rshape) b_putf(&sh, "static struct %s * %s(", rshape, fn->fname);
        else b_putf(&sh, "static %s %s(", cmc_type_name(ret == CT_VOID ? CT_INT : ret), fn->fname);
        for (int i = 0; i < fn->nparams; i++) {
            if (i) b_put(&sh, ", ");
            if (fn->params[i]->is_rest && fn->params[i]->kind == N_IDENT)
                b_putf(&sh, "mochi_array *%s", fn->params[i]->name);
            else if (fn->params[i]->kind == N_IDENT) {
                const char *psh = cmc_param_shape(fn->fname, fn->params[i]->name);
                if (psh) b_putf(&sh, "struct %s * %s", psh, fn->params[i]->name);
                else b_putf(&sh, "%s %s", cmc_type_name(pt[i]), fn->params[i]->name);
            } else b_put(&sh, "double p");
        }
        b_put(&sh, ");\n");
        b_putf(&sh, "static mochi_val __shim_%s(int argc, mochi_val *argv, void *env) {\n", fn->fname);
        b_put(&sh, "    (void)argc; (void)env;\n");
        b_put(&sh, "    ");
        if (rshape) b_putf(&sh, "struct %s *", rshape);
        else if (ret == CT_VOID) b_putf(&sh, "int");
        else b_putf(&sh, "%s", cmc_type_name(ret));
        b_putf(&sh, " __r = %s(", fn->fname);
        for (int i = 0; i < fn->nparams; i++) {
            if (i) b_put(&sh, ", ");
            const char *pn = (fn->params[i]->kind == N_IDENT) ? fn->params[i]->name : "p";
            if (fn->params[i]->is_rest) {
                b_putf(&sh, "(mochi_array_from_argv(argv, %d, argc))", i);
            } else if (pt[i] == CT_STR) {
                b_putf(&sh, "(argc > %d ? mochi_str_or_empty(argv[%d]) : \"\")", i, i);
            } else if (pt[i] == CT_ARR) {
                b_putf(&sh, "(argc > %d ? mochi_arr_or_empty(argv[%d]) : NULL)", i, i);
            } else if (pt[i] == CT_OBJ) {
                const char *psh = (fn->params[i]->kind == N_IDENT)
                    ? cmc_param_shape(fn->fname, pn) : NULL;
                b_putf(&sh, "(argc > %d && argv[%d].p ? (struct %s *)argv[%d].p : NULL)",
                       i, i, psh ? psh : "CmcStruct_1", i);
            } else if (pt[i] == CT_MOCHI_VAL) {
                b_putf(&sh, "(argc > %d ? argv[%d] : mochi_undef())", i, i);
            } else if (pt[i] == CT_BOOL) {
                b_putf(&sh, "(argc > %d ? mochi_val_bool(argv[%d]) : 0)", i, i);
            } else {
                b_putf(&sh, "(argc > %d ? mochi_val_num(argv[%d]) : 0)", i, i);
            }
        }
        b_put(&sh, ");\n");
        b_put(&sh, "    ");
        if (ret == CT_STR) b_put(&sh, "return mochi_str(__r);\n");
        else if (ret == CT_BOOL) b_put(&sh, "return mochi_bool(__r);\n");
        else if (ret == CT_ARR) b_put(&sh, "return mochi_arr_box(__r);\n");
        else if (ret == CT_OBJ && rshape) b_put(&sh, "return mochi_obj_box(__r);\n");
        else if (ret == CT_MOCHI_VAL) b_put(&sh, "return __r;\n");
        else b_put(&sh, "return mochi_num((double)__r);\n");
        b_put(&sh, "}\n");
        b_put(&em->fn_extra, sh.s);
        free(sh.s);
    }
    cmc_env_pop(&em->env);
    free(pt);
}

/* ---------------------- entry ---------------------- */
