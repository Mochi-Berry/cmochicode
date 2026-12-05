/* emit_helpers.c — growable buffers, string/number coercion, console folding.
 * Part of the stage-4 C99 emitter (see emit_internal.h). */
#include "emit_internal.h"
#include <math.h>

void b_init(Buf *b) { b->cap = 256; b->s = (char *)malloc(b->cap); b->s[0] = 0; b->len = 0; }

void b_ensure(Buf *b, size_t n) {
    if (b->len + n + 1 > b->cap) {
        while (b->len + n + 1 > b->cap) b->cap *= 2;
        b->s = (char *)realloc(b->s, b->cap);
    }
}

void b_put(Buf *b, const char *s) { size_t n = strlen(s); b_ensure(b, n); memcpy(b->s + b->len, s, n + 1); b->len += n; }

void b_putn(Buf *b, const char *s, size_t n) { b_ensure(b, n); memcpy(b->s + b->len, s, n); b->s[b->len + n] = 0; b->len += n; }

void b_putf(Buf *b, const char *fmt, ...) {
    va_list ap, cp;
    va_start(ap, fmt);
    va_copy(cp, ap);
    int n = vsnprintf(NULL, 0, fmt, cp);
    va_end(cp);
    if (n < 0) { va_end(ap); return; }
    char *tmp = (char *)malloc((size_t)n + 1);
    vsnprintf(tmp, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b_put(b, tmp);
    free(tmp);
}


EStr estr(const char *code, CmcType t, int esc, int ptr, const char *sn) {
    EStr e; e.code = (char *)code; e.type = t; e.escapes = esc; e.ptr = ptr; e.struct_name = sn; return e;
}

void e_line(Emit *em, const char *s) {
    for (int i = 0; i < em->indent; i++) b_put(&em->out, "    ");
    b_put(&em->out, s);
    b_put(&em->out, "\n");
}

void e_linef(Emit *em, const char *fmt, ...) {
    va_list ap, cp;
    va_start(ap, fmt);
    va_copy(cp, ap);
    int n = vsnprintf(NULL, 0, fmt, cp);
    va_end(cp);
    if (n < 0) { va_end(ap); return; }
    char *tmp = (char *)malloc((size_t)n + 1);
    vsnprintf(tmp, (size_t)n + 1, fmt, ap);
    va_end(ap);
    e_line(em, tmp);
    free(tmp);
}

void e_preline(Emit *em, const char *s) { if (s) { b_put(&em->pre, s); b_put(&em->pre, "\n"); } }

void flush_pre(Emit *em) {
    if (em->pre.len) { b_put(&em->out, em->pre.s); em->pre.len = 0; em->pre.s[0] = 0; }
}

const char *tmp_name(Emit *em, const char *base) {
    char buf[64];
    snprintf(buf, sizeof buf, "__%s_%d", base, em->tmp++);
    return cmc_arena_strndup(em->ctx->arena, buf, strlen(buf));
}

void c_lit_n(Buf *b, const char *s, size_t n) {
    b_put(b, "\"");
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"') b_put(b, "\\\"");
        else if (c == '\\') b_put(b, "\\\\");
        else if (c == '\n') b_put(b, "\\n");
        else if (c == '\r') b_put(b, "\\r");
        else if (c == '\t') b_put(b, "\\t");
        else if (c < 32 || c > 126) b_putf(b, "\\x%02x", c);
        else if (c == '?') b_put(b, "\\x3f"); /* avoid C99 trigraphs (??= etc) */
        else b_putn(b, (const char *)&c, 1);
    }
    b_put(b, "\"");
}

void c_lit(Buf *b, const char *s) {
    c_lit_n(b, s, strlen(s));
}

/* ---------------------- coercion ---------------------- */

int cmc_is_val_code(const char *s) {
    if (!s) return 0;
    return !strncmp(s, "mochi_val_call_method(", 22) ||
           !strncmp(s, "mochi_call(", 11) ||
           !strncmp(s, "mochi_val_get(", 14) ||
           !strncmp(s, "cmochi_undefined(", 17) ||
           !strncmp(s, "mochi_arr_box(", 14);
}

int cmc_is_str_code(const char *s) {
    if (!s) return 0;
    return !strncmp(s, "mochi_val_str(", 14) ||
           !strncmp(s, "mochi_map_strdup(", 17) ||
           !strncmp(s, "mochi_num_to_str(", 17);
}
void co_num(Emit *em, Buf *b, EStr e) {
    if (e.type == CT_MOCHI_VAL || cmc_is_val_code(e.code)) b_putf(b, "mochi_val_num(%s)", e.code);
    else if (e.type == CT_STR || cmc_is_str_code(e.code)) b_putf(b, "mochi_str_to_num(%s)", e.code);  /* JS Number(str): "abc" => NaN, not atof's 0/"12ab"=>12 */
    else if (cmc_is_numeric(e.type)) b_put(b, e.code);
    else if (e.type == CT_UNDEF) b_put(b, "NAN");   /* Number(undefined) = NaN */
    else if (e.type == CT_NULL) b_put(b, "0");      /* Number(null) = 0 */
    /* an array/object is a POINTER: `(double)(ptr)` is garbage, so box it and
     * apply JS ToNumber (Number([]) = 0, Number([3]) = 3, Number({}) = NaN) */
    else if (e.type == CT_ARR) b_putf(b, "mochi_to_number(mochi_arr_box(%s))", e.code);
    else if (e.type == CT_OBJ) b_putf(b, "mochi_to_number(mochi_obj_box(%s))", e.code);
    else b_putf(b, "(double)(%s)", e.code);
}

void co_int(Buf *b, EStr e) {
    if (e.type == CT_MOCHI_VAL) b_putf(b, "(int)mochi_val_num(%s)", e.code);
    else if (e.type == CT_INT || e.type == CT_INT64) b_put(b, e.code);
    else b_putf(b, "(int)(%s)", e.code);
}

void co_str(Emit *em, Buf *b, EStr e) {
    if (e.type == CT_STR && !cmc_is_val_code(e.code)) b_put(b, e.code);
    else if (e.type == CT_MOCHI_VAL || cmc_is_val_code(e.code)) b_putf(b, "mochi_val_str(%s)", e.code);
    else if (cmc_is_numeric(e.type)) b_putf(b, "mochi_num_to_str(%s)", e.code);
    else if (e.type == CT_BOOL) b_putf(b, "(%s ? \"true\" : \"false\")", e.code);
    else if (e.type == CT_UNDEF) b_put(b, "\"undefined\"");   /* String(undefined) */
    else if (e.type == CT_NULL) b_put(b, "\"null\"");       /* String(null) */
    /* an array/object is a POINTER, not a C string: stringifying it must go
     * through the runtime (array -> "1,2", object -> "[object Object]") */
    else if (e.type == CT_ARR) b_putf(b, "mochi_val_str(mochi_arr_box(%s))", e.code);
        /* a RegExp literal/boxed value is already a mochi_val (module-backed);
         * mochi_obj_box would double-box it into a plain object */
        else if (e.type == CT_OBJ && e.struct_name && !strcmp(e.struct_name, "RegExp"))
            b_putf(b, "mochi_val_str(%s)", e.code);
        else if (e.type == CT_OBJ) b_putf(b, "mochi_val_str(mochi_obj_box(%s))", e.code);
        else b_put(b, e.code);
    }

void co_bool(Emit *em, Buf *b, EStr e) {
    if (e.type == CT_MOCHI_VAL || cmc_is_val_code(e.code)) b_putf(b, "mochi_val_bool(%s)", e.code);
    else if (e.type == CT_STR) b_putf(b, "(%s[0] != 0)", e.code);
    else if (e.type == CT_ARR) b_putf(b, "((%s) != NULL)", e.code);
    else if (e.type == CT_OBJ) b_putf(b, "(%s != NULL)", e.code);
    else if (e.type == CT_DOUBLE)
        /* A double can be NaN, which is falsy in JS but `NaN != 0` is true in
         * C. Box it so mochi_val_bool applies the real ToBoolean (0 or NaN ->
         * false) with a single evaluation — no temp is available inline. */
        b_putf(b, "mochi_val_bool(mochi_num(%s))", e.code);
    else b_putf(b, "(%s != 0)", e.code);
}

void co_box(Buf *b, EStr e) {
    if (e.type == CT_MOCHI_VAL || cmc_is_val_code(e.code)) b_put(b, e.code);
    else if (e.type == CT_STR || cmc_is_str_code(e.code)) b_putf(b, "mochi_str(%s)", e.code);
    else if (cmc_is_numeric(e.type)) b_putf(b, "mochi_num((double)(%s))", e.code);
    else if (e.type == CT_BOOL) b_putf(b, "mochi_bool(%s)", e.code);
    else if (e.type == CT_NULL) b_put(b, "mochi_null()");
    else if (e.type == CT_UNDEF) b_put(b, "mochi_undef()");
    else if (e.type == CT_ARR) b_putf(b, "mochi_arr_box(%s)", e.code);
        /* RegExp is module-backed: already a mochi_val (like the builtins) */
        else if (e.type == CT_OBJ && e.struct_name && !strcmp(e.struct_name, "RegExp"))
            b_put(b, e.code);
        else if (e.type == CT_OBJ) b_putf(b, "mochi_obj_box(%s)", e.code);
    else b_putf(b, "mochi_num(0)");
}

/* ---------------------- forward decls ---------------------- */
EStr emit_expr(Emit *em, CmcNode *n);
void emit_stmt(Emit *em, CmcNode *n);
CmcType fn_return_type(CmcNode *fn);
CmcType infer_param_type_lite(Emit *em, CmcNode *fn, const char *pname);

void member_base(Emit *em, Buf *b, EStr o) {
    b_put(b, o.code);
    if (o.type == CT_OBJ || o.type == CT_ARR) {
        if (o.ptr) b_put(b, "->"); else b_put(b, ".");
    } else b_put(b, "->");
}

void num_lit(Buf *b, double v) {
    if (v == 0.0 && signbit(v)) b_put(b, "-0.0");   /* keep the sign of -0.0 */
    else if (v == (long long)v) {
        long long iv = (long long)v;
        if (iv >= INT32_MIN && iv <= INT32_MAX) b_putf(b, "%d", (int)iv);
        else b_putf(b, "%lldLL", iv);
    } else b_putf(b, "%.17g", v);
}

/* ---------------------- console.log folding ---------------------- */
/* Append a value argument with a ", " separator between values. */

void farg_push(Buf *fargs, const char *code) {
    if (fargs->len) b_put(fargs, ", ");
    b_put(fargs, code);
}

/* Build a wrapper string with a growable buffer. The fixed `char t[128]`
 * buffers used to truncate long expressions (e.g. `o.b?.c ?? "x"` is ~140
 * chars), silently corrupting the generated C; callers must free the result. */
static char *wrapf(const char *fmt, ...) {
    va_list ap, cp;
    va_start(ap, fmt);
    va_copy(cp, ap);
    int n = vsnprintf(NULL, 0, fmt, cp);
    va_end(cp);
    if (n < 0) { va_end(ap); return strdup(""); }
    char *tmp = (char *)malloc((size_t)n + 1);
    vsnprintf(tmp, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return tmp;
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
                else if (ev.type == CT_DOUBLE) { b_put(fmt, "%s"); char *t = wrapf("mochi_fmt_num_js(%s)", ev.code); farg_push(fargs, t); free(t); }
                else if (ev.type == CT_STR) { b_put(fmt, "%s"); farg_push(fargs, ev.code); }
                else if (ev.type == CT_MOCHI_VAL) { b_put(fmt, "%s"); char *t = wrapf("mochi_val_str(%s)", ev.code); farg_push(fargs, t); free(t); }
                else if (ev.type == CT_BOOL) { b_put(fmt, "%s"); char *t = wrapf("(%s ? \"true\" : \"false\")", ev.code); farg_push(fargs, t); free(t); }
                else { b_put(fmt, "%s"); Buf s; b_init(&s); co_str(em, &s, ev); farg_push(fargs, s.s); free(s.s); }
            }
        }
        return;
    }
    if (e.type == CT_INT) { b_put(fmt, "%d"); farg_push(fargs, e.code); }
    else if (e.type == CT_INT64) { b_put(fmt, "%lld"); farg_push(fargs, e.code); }
    else if (e.type == CT_DOUBLE) { b_put(fmt, "%s"); char *t = wrapf("mochi_fmt_num_js(%s)", e.code); farg_push(fargs, t); free(t); }
    else if (e.type == CT_STR) { b_put(fmt, "%s"); farg_push(fargs, e.code); }
    else if (e.type == CT_BOOL) { b_put(fmt, "%s"); char *t = wrapf("(%s ? \"true\" : \"false\")", e.code); farg_push(fargs, t); free(t); }
    else if (e.type == CT_MOCHI_VAL) { b_put(fmt, "%s"); char *t = wrapf("mochi_val_str(%s)", e.code); farg_push(fargs, t); free(t); }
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
        char *t = wrapf("%s_str(%s)", e.struct_name, e.code);
        farg_push(fargs, t);
        free(t);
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
    case N_UNARY: return 0;
    default: break;
    }
    if (n->kind == N_MEMBER && n->obj && expr_has_side_effect(n->obj)) return 1;
    if (expr_has_side_effect(n->obj)) return 1;
    if (expr_has_side_effect(n->prop)) return 1;
    if (expr_has_side_effect(n->lhs)) return 1;
        if (expr_has_side_effect(n->rhs)) return 1;
        if (expr_has_side_effect(cmc_child(n->third))) return 1;  /* prefix sentinel */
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
        /* A spread (`console.log(...a)`) expands its elements into the log's
         * arguments. Emitting the array as one value printed "[ ... ]" instead.
         * Materialize the whole argument list into a runtime array and space-join
         * it the way node does. */
        int has_spread = 0;
        for (int i = 0; i < nargs; i++) if (args[i] && args[i]->is_spread) { has_spread = 1; break; }
        if (has_spread) {
            const char *nm = tmp_name(em, "logargs");
            e_linef(em, "mochi_array *%s = mochi_array_new();", nm);
            for (int i = 0; i < nargs; i++) {
                EStr e = emit_expr(em, args[i]);
                Buf pl; b_init(&pl);
                if (args[i]->is_spread && (e.type == CT_ARR || e.type == CT_MOCHI_VAL)) {
                    int idx = em->tmp++;
                    if (e.type == CT_ARR)
                        b_putf(&pl, "for (size_t __e%d = 0; __e%d < ((%s)->len); __e%d++) mochi_array_push(%s, (%s)->items[__e%d]);",
                               idx, idx, e.code, idx, nm, e.code, idx);
                    else
                        b_putf(&pl, "for (size_t __e%d = 0; __e%d < (mochi_arr_or_empty(%s))->len; __e%d++) mochi_array_push(%s, (mochi_arr_or_empty(%s))->items[__e%d]);",
                               idx, idx, e.code, idx, nm, e.code, idx);
                } else {
                    Buf vb; b_init(&vb);
                    co_box(&vb, e);
                    b_putf(&pl, "mochi_array_push(%s, %s);", nm, vb.s);
                    free(vb.s);
                }
                e_preline(em, pl.s);
                free(pl.s);
            }
            flush_pre(em);
            if (to_stderr) e_linef(em, "(fputs(mochi_array_log(%s), stderr)); (fputc('\\n', stderr));", nm);
            else e_linef(em, "(fprintf(stdout, \"%%s\\n\", mochi_array_log(%s)));", nm);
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
static void cstr_set(Emit *em, const char *name, const char *val) {
    for (int i = 0; i < em->cstr_n; i++) {
        if (strcmp(em->cstr_name[i], name) == 0) { em->cstr_val[i] = val; return; }
    }
    if (em->cstr_n >= 64) return;
    em->cstr_name[em->cstr_n] = name;
    em->cstr_val[em->cstr_n] = val;
    em->cstr_count[em->cstr_n] = 1;   /* a name the count pass missed: single set */
    em->cstr_n++;
}
/* count how many times each name is assigned (any value). A name is a
 * compile-time constant string ONLY if it is assigned exactly once — a
 * reassigned `var k = "a"; k = "b"` is NOT invariant, so it must not fold. */
static void cstr_bump(Emit *em, const char *name) {
    if (!name) return;
    for (int i = 0; i < em->cstr_n; i++) {
        if (strcmp(em->cstr_name[i], name) == 0) { em->cstr_count[i]++; return; }
    }
    if (em->cstr_n >= 64) return;
    em->cstr_name[em->cstr_n] = name;
    em->cstr_val[em->cstr_n] = NULL;
    em->cstr_count[em->cstr_n] = 1;
    em->cstr_n++;
}
void cstr_count_pass(Emit *em, CmcNode *n) {
    if (!n) return;
    if (n->kind == N_VAR) {
        for (int i = 0; i < n->nstmts; i++) {
            CmcNode *d = n->stmts[i];
            if (d && d->kind == N_ASSIGN && d->lhs && d->lhs->kind == N_IDENT)
                cstr_bump(em, d->lhs->name);
        }
    }
    if (n->kind == N_ASSIGN && n->lhs && n->lhs->kind == N_IDENT)
        cstr_bump(em, n->lhs->name);
    /* `n->third` is `(CmcNode *)1` on N_UPDATE (the prefix-operator sentinel) and
         * NULL elsewhere, so only the kinds that genuinely carry a third child may
         * be walked - dereferencing the sentinel segfaulted the compiler on
         * `return ++c`. */
        if (n->kind == N_COND || n->kind == N_TRY || n->kind == N_FOROF ||
            n->kind == N_FORIN || n->kind == N_CLASS)
            cstr_count_pass(em, n->third);
        cstr_count_pass(em, n->obj); cstr_count_pass(em, n->prop);
        cstr_count_pass(em, n->lhs); cstr_count_pass(em, n->rhs);
        cstr_count_pass(em, n->body); cstr_count_pass(em, n->init); cstr_count_pass(em, n->test);
    cstr_count_pass(em, n->update); cstr_count_pass(em, n->stmt);
    for (int i = 0; i < n->nargs; i++) cstr_count_pass(em, n->args[i]);
    for (int i = 0; i < n->nelems; i++) cstr_count_pass(em, n->elems[i]);
    for (int i = 0; i < n->nprops; i++) cstr_count_pass(em, n->props[i].value);
    for (int i = 0; i < n->nstmts; i++) cstr_count_pass(em, n->stmts[i]);
    for (int i = 0; i < n->nquasis; i++) cstr_count_pass(em, n->quasis[i]);
    for (int i = 0; i < n->nexprs; i++) cstr_count_pass(em, n->exprs[i]);
    for (int i = 0; i < n->nparams; i++) cstr_count_pass(em, n->params[i]);
}

const char *kfold(Emit *em, CmcNode *n) {
    if (!n) return NULL;
    switch (n->kind) {
        case N_STR:
            return n->str;
        case N_IDENT:
            for (int i = 0; i < em->cstr_n; i++)
                if (strcmp(em->cstr_name[i], n->name) == 0)
                    return (em->cstr_count[i] == 1) ? em->cstr_val[i] : NULL;
            return NULL;
        case N_BIN: {
            if (n->op != TK_PLUS) return NULL;
            const char *l = kfold(em, n->lhs);
            if (!l) return NULL;
            const char *r = kfold(em, n->rhs);
            if (!r) return NULL;
            size_t ln = strlen(l), rn = strlen(r);
            char *buf = (char *)cmc_arena_alloc(em->ctx->arena, ln + rn + 1);
            memcpy(buf, l, ln);
            memcpy(buf + ln, r, rn);
            buf[ln + rn] = 0;
            return buf;
        }
        case N_TEMPLATE: {
            /* only static quasis (no substitutions) fold */
            if (n->nexprs > 0) return NULL;
            size_t cap = 16, len = 0;
            char *buf = (char *)cmc_arena_alloc(em->ctx->arena, cap);
            for (int i = 0; i < n->nquasis; i++) {
                const char *q = n->quasis[i] ? n->quasis[i]->str : "";
                size_t ql = strlen(q);
                if (len + ql + 1 > cap) {
                    size_t nc = (len + ql + 1) * 2;
                    char *nb = (char *)cmc_arena_alloc(em->ctx->arena, nc);
                    memcpy(nb, buf, len);
                    buf = nb; cap = nc;
                }
                memcpy(buf + len, q, ql); len += ql;
            }
            buf[len] = 0;
            return buf;
        }
        default:
            return NULL;
    }
}

void collect_cstr(Emit *em, CmcNode *n) {
    if (!n) return;
    if (n->kind == N_VAR) {
        for (int i = 0; i < n->nstmts; i++) {
            CmcNode *d = n->stmts[i];
            if (!d || d->kind != N_ASSIGN || !d->lhs || d->lhs->kind != N_IDENT) continue;
            const char *v = kfold(em, d->rhs);
            if (v) cstr_set(em, d->lhs->name, v);
        }
    }
    if (n->kind == N_ASSIGN && n->lhs && n->lhs->kind == N_IDENT) {
        const char *v = kfold(em, n->rhs);
        if (v) cstr_set(em, n->lhs->name, v);
    }
    collect_cstr(em, n->obj); collect_cstr(em, n->prop);
        collect_cstr(em, n->lhs); collect_cstr(em, n->rhs);
        collect_cstr(em, cmc_child(n->third));   /* N_UPDATE prefix sentinel: not a child */
    collect_cstr(em, n->body); collect_cstr(em, n->init); collect_cstr(em, n->test);
    collect_cstr(em, n->update); collect_cstr(em, n->stmt);
    for (int i = 0; i < n->nargs; i++) collect_cstr(em, n->args[i]);
    for (int i = 0; i < n->nelems; i++) collect_cstr(em, n->elems[i]);
    for (int i = 0; i < n->nprops; i++) collect_cstr(em, n->props[i].value);
    for (int i = 0; i < n->nstmts; i++) collect_cstr(em, n->stmts[i]);
    for (int i = 0; i < n->nquasis; i++) collect_cstr(em, n->quasis[i]);
    for (int i = 0; i < n->nexprs; i++) collect_cstr(em, n->exprs[i]);
    for (int i = 0; i < n->nparams; i++) collect_cstr(em, n->params[i]);
}

/* JS fn.length: params before the first default (N_ASSIGN) or rest param. */
int cmc_fn_arity(const CmcNode *fn) {
    if (!fn || !fn->params) return 0;
    int n = 0;
    for (int i = 0; i < fn->nparams; i++) {
        const CmcNode *p = fn->params[i];
        if (p->is_rest || p->kind == N_ASSIGN) break;
        n++;
    }
    return n;
}

/* If `code` is a fn-box expression (`mochi_fn_box_n*(..., "OLD"[, arity])`),
   return a fresh malloc'd string identical except the trailing string-literal
   (the box's display name, i.e. the LAST quoted string in the expression) is
   replaced by `name`. Returns NULL when the shape doesn't match. Caller frees. */
char *cmc_rename_box_fn(const char *code, const char *name) {
    size_t len = strlen(code);
    if (!len || len < 4) return NULL;
    if (!strstr(code, "mochi_fn_box_n")) return NULL;
    size_t close = (size_t)-1;
    for (size_t i = len; i-- > 0;) { if (code[i] == '"') { close = i; break; } }
    if (close == (size_t)-1 || close == 0) return NULL;
    size_t open = (size_t)-1;
    for (size_t i = close; i-- > 0;) { if (code[i] == '"') { open = i; break; } }
    if (open == (size_t)-1) return NULL;
    size_t nl = strlen(name);
    char *out = (char *)malloc(open + 1 + nl + (len - close) + 1);
    if (!out) return NULL;
    memcpy(out, code, open + 1);
    memcpy(out + open + 1, name, nl);
    memcpy(out + open + 1 + nl, code + close, len - close + 1);
    return out;
}
