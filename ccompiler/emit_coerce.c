/*
 * emit_coerce.c — coercion: number/string/bool/box, array element access.
 *
 * Split out of the former monolithic emit_helpers.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_helpers_parts.h"

static int arrget_split(const char *c, char *A, size_t alen, char *I, size_t ilen) {
    if (strncmp(c, "mochi_array_get(", 16) != 0) return 0;
    const char *p = c + 16;
    const char *end = c + strlen(c);
    if (end > p && end[-1] == ')') end--;   /* the call's own closing paren */
    int depth = 0; const char *comma = NULL;
    for (const char *q = p; q < end; q++) {
        if (*q == '(' || *q == '[' || *q == '{') depth++;
        else if (*q == ')' || *q == ']' || *q == '}') depth--;
        else if (*q == ',' && depth == 0) { comma = q; break; }
    }
    if (!comma) return 0;
    size_t al = (size_t)(comma - p);
    while (al && (p[al-1] == ' ')) al--;
    const char *ip = comma + 1; while (*ip == ' ') ip++;
    size_t il = (size_t)(end - ip);   /* end points at the call's ')' */
    if (al >= alen || il >= ilen) return 0;
    memcpy(A, p, al); A[al] = 0;
    memcpy(I, ip, il); I[il] = 0;
    return 1;
}

void co_num(Emit *em, Buf *b, EStr e) {
    if (e.type == CT_MOCHI_VAL) {
        /* Tahap 1.1: a[i] in a numeric context -> direct .items[i] field access
         * (bounds-checked, element type checked by mochi_val_num). Eliminates the
         * mochi_array_get call + double bounds check in hot numeric loops. */
        char A[256], I[256];
        if (arrget_split(e.code, A, sizeof A, I, sizeof I))
            b_putf(b, "((size_t)(%s) < (%s)->len ? mochi_val_num((%s)->items[(size_t)(%s)]) : mochi_val_num(mochi_array_get(%s, %s)))",
                   I, A, A, I, A, I);
        else
            b_putf(b, "mochi_val_num(%s)", e.code);
    }
    else if (e.type == CT_STR) b_putf(b, "atof(%s)", e.code);
    else if (cmc_is_numeric(e.type)) b_put(b, e.code);
    else if (e.type == CT_UNDEF) b_put(b, "NAN");   /* Number(undefined) = NaN */
    else if (e.type == CT_NULL) b_put(b, "0");      /* Number(null) = 0 */
    else b_putf(b, "(double)(%s)", e.code);
}

void co_int(Buf *b, EStr e) {
    if (e.type == CT_MOCHI_VAL) b_putf(b, "(int)mochi_val_num(%s)", e.code);
    else if (e.type == CT_INT || e.type == CT_INT64) b_put(b, e.code);
    else b_putf(b, "(int)(%s)", e.code);
}

void co_str(Emit *em, Buf *b, EStr e) {
    /* JS prints `undefined` for a null/undefined string binding, not (null) */
    if (e.type == CT_STR) b_putf(b, "(%s ? %s : \"undefined\")", e.code, e.code);
    else if (e.type == CT_MOCHI_VAL) b_putf(b, "mochi_val_str(%s)", e.code);
    else if (cmc_is_numeric(e.type)) b_putf(b, "mochi_num_to_str(%s)", e.code);
    else if (e.type == CT_BOOL) b_putf(b, "(%s ? \"true\" : \"false\")", e.code);
    else if (e.type == CT_UNDEF) b_put(b, "\"undefined\"");   /* String(undefined) */
    else if (e.type == CT_NULL) b_put(b, "\"null\"");       /* String(null) */
    else b_put(b, e.code);
}

void co_bool(Emit *em, Buf *b, EStr e) {
    if (e.type == CT_STR) b_putf(b, "(%s[0] != 0)", e.code);
    else if (e.type == CT_MOCHI_VAL) b_putf(b, "mochi_val_bool(%s)", e.code);
    else if (e.type == CT_ARR) b_putf(b, "((%s)->len > 0)", e.code);
    else if (e.type == CT_OBJ) b_putf(b, "(%s != NULL)", e.code);
    else b_putf(b, "(%s != 0)", e.code);
}

void co_box(Buf *b, EStr e) {
    if (e.type == CT_MOCHI_VAL) b_put(b, e.code);
    else if (e.type == CT_STR) b_putf(b, "mochi_str(%s)", e.code);
    else if (cmc_is_numeric(e.type)) b_putf(b, "mochi_num((double)(%s))", e.code);
    else if (e.type == CT_BOOL) b_putf(b, "mochi_bool(%s)", e.code);
    else if (e.type == CT_NULL) b_put(b, "mochi_null()");
    else if (e.type == CT_UNDEF) b_put(b, "mochi_undef()");
    else if (e.type == CT_ARR) b_putf(b, "mochi_arr_box(%s)", e.code);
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
    if (v == (long long)v) {
        long long iv = (long long)v;
        if (iv >= INT32_MIN && iv <= INT32_MAX) b_putf(b, "%d", (int)iv);
        else b_putf(b, "%lldLL", iv);
    } else b_putf(b, "%.17g", v);
}

/* ---------------------- console.log folding ---------------------- */
/* Append a value argument with a ", " separator between values. */
