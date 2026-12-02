/*
 * emit_buf.c — growable buffers.
 *
 * Split out of the former monolithic emit_helpers.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_helpers_parts.h"

/* emit_helpers.c — growable buffers, string/number coercion, console folding.
 * Part of the stage-4 C99 emitter (see emit_internal.h). */
#include "emit_internal.h"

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
    b_put(b, tmp);
    free(tmp);
}


EStr estr(const char *code, CmcType t, int esc, int ptr, const char *sn) {
    EStr e; e.code = (char *)code; e.type = t; e.escapes = esc; e.ptr = ptr; e.struct_name = sn; return e;
}
