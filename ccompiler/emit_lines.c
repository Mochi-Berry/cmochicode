/*
 * emit_lines.c — emitter output helpers and C literals.
 *
 * Split out of the former monolithic emit_helpers.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_helpers_parts.h"

void e_line(Emit *em, const char *s) {
    for (int i = 0; i < em->indent; i++) b_put(&em->out, "    ");
    b_put(&em->out, s);
    b_put(&em->out, "\n");
}

void e_linef(Emit *em, const char *fmt, ...) {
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

void c_lit(Buf *b, const char *s) {
    b_put(b, "\"");
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '"') b_put(b, "\\\"");
        else if (*p == '\\') b_put(b, "\\\\");
        else if (*p == '\n') b_put(b, "\\n");
        else if (*p == '\r') b_put(b, "\\r");
        else if (*p == '\t') b_put(b, "\\t");
        else if (*p < 32 || *p > 126) b_putf(b, "\\x%02x", *p);
        else if (*p == '?') b_put(b, "\\x3f"); /* avoid C99 trigraphs (??= etc) */
        else b_putn(b, (const char *)p, 1);
    }
    b_put(b, "\"");
}

/* ---------------------- coercion ---------------------- */

/* split "mochi_array_get(A, I)" into A / I at the first top-level comma. */