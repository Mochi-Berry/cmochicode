/*
 * emit_print.c — console.log folding and argument formatting.
 *
 * Split out of the former monolithic emit_helpers.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_helpers_parts.h"

void farg_push(Buf *fargs, const char *code) {
    if (fargs->len) b_put(fargs, ", ");
    b_put(fargs, code);
}

/* Like farg_push but formats dynamically (no fixed-size truncation).
 * Long expression codes (nested ternaries, chains) must never be cut. */
void farg_pushf(Buf *fargs, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0) { va_end(ap2); return; }
    char *tmp = (char *)malloc((size_t)need + 1);
    if (!tmp) { va_end(ap2); return; }
    vsnprintf(tmp, (size_t)need + 1, fmt, ap2);
    va_end(ap2);
    if (fargs->len) b_put(fargs, ", ");
    b_put(fargs, tmp);
    free(tmp);
}

void append_print_arg(Emit *em, CmcNode *node, EStr e, Buf *fmt, Buf *fargs) {
    if (node && node->kind == N_STR) {
        for (const char *p = node->str; *p; p++) {
            if (*p == '%') b_put(fmt, "%%");
            else if (*p == '?') b_put(fmt, "\\x3f"); /* avoid C99 trigraphs */
            else b_putn(fmt, p, 1);
        }
        return;
    }
    if (node && node->kind == N_TEMPLATE) {
        for (int i = 0; i < node->nquasis; i++) {
            if (node->quasis[i]) {
                for (const char *p = node->quasis[i]->str; *p; p++) {
                    if (*p == '%') b_put(fmt, "%%");
                    else if (*p == '?') b_put(fmt, "\\x3f");
                    else b_putn(fmt, p, 1);
                }
            }
            if (i < node->nexprs) {
                EStr ev = emit_expr(em, node->exprs[i]);
                if (ev.type == CT_INT) { b_put(fmt, "%d"); farg_push(fargs, ev.code); }
                else if (ev.type == CT_INT64) { b_put(fmt, "%lld"); farg_push(fargs, ev.code); }
                else if (ev.type == CT_DOUBLE) { b_put(fmt, "%s"); farg_pushf(fargs, "mochi_fmt_num_js(%s)", ev.code); }
                else if (ev.type == CT_STR) { b_put(fmt, "%s"); farg_pushf(fargs, "(%s ? %s : \"undefined\")", ev.code, ev.code); }
                else if (ev.type == CT_MOCHI_VAL) { b_put(fmt, "%s"); farg_pushf(fargs, "mochi_val_str(%s)", ev.code); }
                else if (ev.type == CT_BOOL) { b_put(fmt, "%s"); farg_pushf(fargs, "(%s ? \"true\" : \"false\")", ev.code); }
                else { b_put(fmt, "%s"); Buf s; b_init(&s); co_str(em, &s, ev); farg_push(fargs, s.s); free(s.s); }
            }
        }
        return;
    }
    if (e.type == CT_INT) { b_put(fmt, "%d"); farg_push(fargs, e.code); }
    else if (e.type == CT_INT64) { b_put(fmt, "%lld"); farg_push(fargs, e.code); }
    else if (e.type == CT_DOUBLE) { b_put(fmt, "%s"); farg_pushf(fargs, "mochi_fmt_num_js(%s)", e.code); }
    else if (e.type == CT_STR) { b_put(fmt, "%s"); farg_pushf(fargs, "(%s ? %s : \"undefined\")", e.code, e.code); }
    else if (e.type == CT_BOOL) { b_put(fmt, "%s"); farg_pushf(fargs, "(%s ? \"true\" : \"false\")", e.code); }
    else if (e.type == CT_MOCHI_VAL) { b_put(fmt, "%s"); farg_pushf(fargs, "mochi_val_str(%s)", e.code); }
    else if (e.type == CT_NULL) { b_put(fmt, "null"); }
    else if (e.type == CT_UNDEF) { b_put(fmt, "undefined"); }
    else if (e.type == CT_ARR) {
        b_put(fmt, "%s");
        Buf j; b_init(&j);
        b_putf(&j, "mochi_array_inspect(%s)", e.code);
        farg_push(fargs, j.s);
        free(j.s);
    }
    else if (e.type == CT_OBJ && e.struct_name) {
        /* every shape has a generated <sn>_str formatter (static fields, then
         * the overflow map for dk shapes; nested objects/arrays recurse), so
         * console.log(o) matches node including dynamic keys */
        b_put(fmt, "%s");
        farg_pushf(fargs, "%s_str(%s)", e.struct_name, e.code);
    }
    else { b_put(fmt, "%s"); Buf s; b_init(&s); co_str(em, &s, e); farg_push(fargs, s.s); free(s.s); }
}

/* does evaluating this expression have an observable side effect?
   (calls, assignments, updates). Pure literals/idents/field reads are safe
   to fold into a single printf; side-effecting args must be sequenced. */

int expr_has_side_effect(CmcNode *n) {
    if (!n) return 0;
    switch (n->kind) {
    case N_CALL: return 1;
    case N_ASSIGN: return 1;
    case N_UPDATE: return 1;
    case N_SEQ: return 1;
    default: break;
    }
    if (n->kind == N_MEMBER && n->obj && expr_has_side_effect(n->obj)) return 1;
    if (expr_has_side_effect(n->obj)) return 1;
    if (expr_has_side_effect(n->prop)) return 1;
    if (expr_has_side_effect(n->lhs)) return 1;
    if (expr_has_side_effect(n->rhs)) return 1;
    if (expr_has_side_effect(n->third)) return 1;
    for (int i = 0; i < n->nargs; i++) if (expr_has_side_effect(n->args[i])) return 1;
    for (int i = 0; i < n->nelems; i++) if (expr_has_side_effect(n->elems[i])) return 1;
    for (int i = 0; i < n->nprops; i++) if (expr_has_side_effect(n->props[i].value)) return 1;
    return 0;
}

void emit_console(Emit *em, CmcNode **args, int nargs, int to_stderr) {
    if (nargs == 1 && args[0]->kind == N_STR) {
        Buf lit; b_init(&lit);
        c_lit(&lit, args[0]->str);
        if (to_stderr) e_linef(em, "(fputs(%s, stderr));", lit.s);
        else e_linef(em, "(puts(%s));", lit.s);
        free(lit.s);
        return;
    }
    if (nargs == 0) {
        e_line(em, to_stderr ? "(fputs(\"\\n\", stderr));" : "(puts(\"\"));");
        return;
    }
    Buf fmt; b_init(&fmt);
    Buf fargs; b_init(&fargs);
    for (int i = 0; i < nargs; i++) {
        /* console.log joins arguments with a single space (like node) */
        if (i > 0 && (fmt.len == 0 || fmt.s[fmt.len - 1] != ' ')) {
            b_put(&fmt, " ");
        }
        EStr e = emit_expr(em, args[i]);
        if (expr_has_side_effect(args[i])) {
            /* sequence side effects left-to-right: store in a typed temp first */
            char tname[32];
            snprintf(tname, sizeof tname, "__arg%d", em->tmp++);
            const char *ty = cmc_type_name(e.type);
            if (e.type == CT_VOID) ty = "int";
            Buf tl; b_init(&tl);
            b_putf(&tl, "%s %s = %s;", ty, tname, e.code);
            e_preline(em, tl.s);
            free(tl.s);
            e = estr(tname, e.type, 0, 0, e.struct_name);
        }
        append_print_arg(em, args[i], e, &fmt, &fargs);
    }
    flush_pre(em);
    if (fargs.len) e_linef(em, "(fprintf(%s, \"%s\\n\", %s));", to_stderr ? "stderr" : "stdout", fmt.s, fargs.s);
    else e_linef(em, "(fputs(\"%s\\n\", %s));", fmt.s, to_stderr ? "stderr" : "stdout");
    free(fmt.s); free(fargs.s);
}

/* ---------------------- expressions ---------------------- */

/* ---------------------- compile-time constant string folding ----------------------
 * Supports `obj[key]` / `{ [key]: v }` when the key is knowable at compile time:
 * a string literal, a const-string binding, a "a" + "b" concat, or a template
 * with fully static parts. Dynamic runtime keys stay unsupported (struct model).
 */