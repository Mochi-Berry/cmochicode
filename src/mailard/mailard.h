/*
 * mailard.h — Mailard: the MLIR framework & mochi.c-- dialect for MochiBerry.
 *
 * (from the MochiTurboJ design, BAGIAN IX / §15)
 *
 * Mailard is the "Maillard reaction" of the toolchain: it takes the raw
 * .mbcc (C--/C99 hybrid) produced by cmochicode and *cooks* it — parses
 * the @mailard.* annotations, runs the optimization passes, and lowers
 * it either back to C99 (AOT, no LLVM) or into MLIR / LLVM IR for the
 * MochiLLVM backend (Tier 2/3 ReOPT).
 *
 * This header is the C API documented in §15.5. It has NO LLVM dependency
 * by default (MAILARD_WITH_LLVM=ON pulls the MLIR/LLVM bridge).
 */
#ifndef MAILARD_H
#define MAILARD_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MailardCtx    MailardCtx;
typedef struct MailardModule MailardModule;

/* ---- lifecycle ---- */
MailardCtx *mailard_ctx_create(void);
void        mailard_ctx_destroy(MailardCtx *ctx);

/* ---- parse ---- */
/* Parse a .mbcc (C--/C99 hybrid + @mailard.* annotations) into a module.
 * Returns NULL on error (err_out, if given, carries the message). */
MailardModule *mailard_parse_mbcc(MailardCtx *ctx, const char *src, size_t len,
                                  char **err_out);
/* Parse a Mailard MLIR text (from an external MLIR writer). */
MailardModule *mailard_parse_mlir(MailardCtx *ctx, const char *src, size_t len,
                                  char **err_out);

/* ---- passes ---- */
/* Run the named passes over the module. `names` may be NULL for the
 * default -O2 set. Returns number of passes applied, or -1 on error. */
int mailard_run_passes(MailardModule *m, const char **names, size_t n,
                       char **err_out);

/* ---- emit ---- */
int mailard_emit_mbcc(MailardModule *m, char **out, size_t *out_len);
int mailard_emit_mlir(MailardModule *m, char **out, size_t *out_len);
int mailard_emit_c99 (MailardModule *m, char **out, size_t *out_len);
int mailard_emit_llvm(MailardModule *m, char **out, size_t *out_len);

/* ---- verify ---- */
/* Re-check the module invariants (guard budget, valid guards). Returns 1
 * if valid, 0 if invalid. */
int mailard_verify(MailardModule *m, char **err_out);

/* ---- introspection ---- */
size_t      mailard_module_num_ops(MailardModule *m);
const char *mailard_op_name(MailardModule *m, size_t i);
/* metadata accessors for the parsed @mailard.* annotations */
const char *mailard_meta_get(MailardModule *m, const char *key);   /* NULL if absent */

#ifdef __cplusplus
}
#endif

#endif /* MAILARD_H */
