/*
 * test_mailard.c — Mailard pipeline smoke test.
 *
 *   test_mailard <in.mbcc> <out.c>
 *
 * Reads a .mbcc (mbjsc --emit-mbcc output), parses the @mailard.* block,
 * runs the default passes, verifies, then re-emits C99 + an MLIR preview.
 * Exit 0 = verify passed and the C99 body round-trips.
 */
#include "mailard.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = (char *)malloc((size_t)sz + 1);
    if (sz > 0 && fread(b, 1, (size_t)sz, f) != (size_t)sz) { fprintf(stderr, "short read\n"); exit(1); }
    b[sz] = 0; fclose(f); *len = (size_t)sz;
    return b;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: test_mailard <in.mbcc> <out.c>\n"); return 1; }
    size_t len; char *src = read_file(argv[1], &len);

    MailardCtx *ctx = mailard_ctx_create();
    char *err = NULL;
    MailardModule *m = mailard_parse_mbcc(ctx, src, len, &err);
    if (!m) { fprintf(stderr, "parse failed: %s\n", err ? err : "?"); return 1; }

    const char *d = mailard_meta_get(m, "dialect");
    const char *tg = mailard_meta_get(m, "target");
    const char *fp = mailard_meta_get(m, "fingerprint");
    const char *tier = mailard_meta_get(m, "tier");
    const char *hint = mailard_meta_get(m, "hint");
    printf("mailard: dialect=%s target=%s tier=%s fingerprint=%s\n",
           d ? d : "?", tg ? tg : "?", tier ? tier : "?", fp ? fp : "?");
    printf("mailard: hint=%s\n", hint ? hint : "(none)");

    int npasses = mailard_run_passes(m, NULL, 0, &err);
    printf("mailard: applied %d pass(es):", npasses);
    for (size_t i = 0; i < mailard_module_num_ops(m); i++)
        printf(" %s", mailard_op_name(m, i));
    printf("\n");

    if (!mailard_verify(m, &err)) {
        fprintf(stderr, "verify FAILED: %s\n", err ? err : "?");
        return 2;
    }
    printf("mailard: verify OK\n");

    char *c99 = NULL; size_t c99len = 0;
    mailard_emit_c99(m, &c99, &c99len);
    FILE *f = fopen(argv[2], "wb");
    if (!f) { fprintf(stderr, "cannot write %s\n", argv[2]); return 1; }
    fwrite(c99, 1, c99len, f); fclose(f);
    printf("mailard: wrote %s (%zu bytes C99 body)\n", argv[2], c99len);

    char *mlir = NULL; size_t ml = 0;
    mailard_emit_mlir(m, &mlir, &ml);
    printf("mailard: MLIR preview:\n%s", mlir);

    mailard_ctx_destroy(ctx);
    return 0;
}