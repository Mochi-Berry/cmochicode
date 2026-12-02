/*
 * emit_helpers_parts.h — shared declarations for the split modules.
 *
 * Helpers used by more than one module live here; helpers that were
 * `static` in the monolith are promoted to normal symbols.
 */
#ifndef EMIT_HELPERS_PARTS_H_
#define EMIT_HELPERS_PARTS_H_

void b_init(Buf *b);
void b_put(Buf *b, const char *s);
void b_putf(Buf *b, const char *fmt, ...);
void b_putn(Buf *b, const char *s, size_t n);
void c_lit(Buf *b, const char *s);
void co_str(Emit *em, Buf *b, EStr e);
void e_line(Emit *em, const char *s);
void e_linef(Emit *em, const char *fmt, ...);
void e_preline(Emit *em, const char *s);
EStr estr(const char *code, CmcType t, int esc, int ptr, const char *sn);
void flush_pre(Emit *em);

#endif /* EMIT_HELPERS_PARTS_H_ */
