/*
 * main.c — cmochi CLI driver for the C99 native pipeline.
 *
 *   cmochi in.js [-o out.c]
 *   cmochi in.js --emit-mbcc [-o out.mbcc]
 *   cmochi in.js --emit-mbc  [-o out.mbc]
 *
 * Lex + parse + IR + emit in one process, all C99. The default output is a
 * standalone C file (compiles with `gcc -O2 -s out.c -o app`), or a
 * MochiBerry-native module when built with -DCMC_WITH_MOCHIBERRY.
 */
#include "cmochi.h"
#include "aot.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) mkdir((p), 0755)
#endif

enum { FMT_C = 0, FMT_MBCC, FMT_MBC };

/* Create the parent directory of `path` (single level, best effort). */
static void ensure_dir(const char *path) {
    char buf[1024];
    size_t n = strlen(path);
    if (n >= sizeof buf) return;
    memcpy(buf, path, n + 1);
    for (size_t i = 0; i < n; i++) {
        if (buf[i] == '/' || buf[i] == '\\') {
            char c = buf[i]; buf[i] = 0;
            if (buf[0]) MKDIR(buf);
            buf[i] = c;
        }
    }
}

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cmochi: cannot open %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = (char *)malloc((size_t)sz + 1);
    if (sz > 0 && fread(b, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "cmochi: short read on %s\n", path); exit(1);
    }
    b[sz] = 0;
    fclose(f);
    *len = (size_t)sz;
    return b;
}

/* Best-effort directory of the input file, used as the module search root. */
static char *source_dir(const char *path) {
    size_t n = strlen(path);
    char *d = (char *)malloc(n + 2);
    memcpy(d, path, n + 1);
    while (n > 0 && d[n-1] != '/' && d[n-1] != '\\') n--;
    if (n == 0) { d[0] = '.'; d[1] = 0; return d; }
    if (d[n-1] == '/' || d[n-1] == '\\') d[--n] = 0;
    if (n == 0) { d[0] = '/'; d[1] = 0; }
    return d;
}

static char *default_output(const char *in, const char *ext) {
    const char *base = in;
    for (const char *p = in; *p; p++) if (*p == '/' || *p == '\\') base = p + 1;
    const char *dot = strrchr(base, '.');
    size_t stem = dot ? (size_t)(dot - base) : strlen(base);
    size_t n = strlen(base) + strlen(ext) + 1;
    char *out = (char *)malloc(n);
    memcpy(out, base, stem);
    strcpy(out + stem, ext);
    return out;
}

static int write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int ok = fputs(text, f) >= 0 ? 0 : -1;
    fclose(f);
    return ok;
}

int main(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "-o") == 0 || strcmp(argv[1], "--help") == 0) {
        fprintf(stderr, "usage: cmochi in.js [-o out] [--emit-mbcc|--emit-mbc] [--hints] "
                        "[--target T] [--source-name S] [--module-dir DIR] [--manifest FILE] "
                        "[--module-name ID] [--alias spec=id]\n");
        return 1;
    }
    const char *in = argv[1];
    const char *out = NULL;
    const char *module_dir = NULL;
    const char *manifest = NULL;
    const char *module_name = NULL;
    const char *target = NULL;
    const char *source_name = NULL;
    int fmt = FMT_C;
    int hints = 0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) out = argv[++i];
        else if (strcmp(argv[i], "--emit-mbcc") == 0) fmt = FMT_MBCC;
        else if (strcmp(argv[i], "--emit-mbc") == 0) fmt = FMT_MBC;
        else if (strncmp(argv[i], "--format=", 9) == 0) {
            const char *v = argv[i] + 9;
            if (!strcmp(v, "mbcc")) fmt = FMT_MBCC;
            else if (!strcmp(v, "mbc")) fmt = FMT_MBC;
            else fmt = FMT_C;
        }
        else if (strcmp(argv[i], "--hints") == 0) hints = 1;
        else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) target = argv[++i];
        else if (strcmp(argv[i], "--source-name") == 0 && i + 1 < argc) source_name = argv[++i];
        else if (strcmp(argv[i], "--module-dir") == 0 && i + 1 < argc) module_dir = argv[++i];
        else if (strcmp(argv[i], "--manifest") == 0 && i + 1 < argc) manifest = argv[++i];
        else if (strcmp(argv[i], "--module-name") == 0 && i + 1 < argc) module_name = argv[++i];
    }
    if (!out) {
        if (fmt == FMT_MBCC) out = default_output(in, ".mbcc");
        else if (fmt == FMT_MBC) out = default_output(in, ".mbc");
        else out = "out.c";
    }
    ensure_dir(out);

    size_t len;
    char *src = read_file(in, &len);

    CmcArena arena;
    cmc_arena_init(&arena);
    CmcCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.arena = &arena;
    ctx.module_dir = module_dir ? module_dir : source_dir(in);
    ctx.manifest = manifest;
    ctx.module_name = module_name;
    ctx.aot_hints = hints;
    for (int i = 2; i < argc && ctx.naliases < 128; i++) {
        if (strncmp(argv[i], "--alias=", 8) == 0) argv[i] += 8;
        else if (strcmp(argv[i], "--alias") == 0 && i + 1 < argc) argv[i] = argv[++i];
        else continue;
        char *eq = strchr(argv[i], '=');
        if (!eq || !eq[1]) continue;
        *eq = 0;
        ctx.aliases[ctx.naliases].spec = argv[i];
        ctx.aliases[ctx.naliases].id = eq + 1;
        ctx.naliases++;
    }
    ctx.allow_undefined = 1;

    CmcNode *prog = cmc_parse(&ctx, src, len);
    if (getenv("CMC_DEBUG")) {
        fprintf(stderr, "nstmts=%d\n", prog->nstmts);
        for (int i = 0; i < prog->nstmts; i++)
            fprintf(stderr, "  [%d] kind=%d%s\n", i, prog->stmts[i]->kind,
                    prog->stmts[i]->kind == N_FUNC ? " (func)" : "");
    }
    if (ctx.err_count) {
        fprintf(stderr, "%s\n", ctx.errbuf);
        return 1;
    }
    /* BerryReOPT: build-time constant folding + literal propagation.
     * Runs before emit and AOT bundling so both see the folded tree. The
     * pass is entirely AST-local and semantics-preserving; see opt.c. */
    cmc_optimize(&ctx, prog);
    char *code = cmc_emit(&ctx, prog);

    int rc = 0;
    if (fmt == FMT_C) {
        rc = write_text(out, code);
    } else {
        CmcAotBundle bundle = cmc_aot_bundle(&ctx, prog, code, src, len,
                                             source_name ? source_name : in,
                                             target ? target : "native");
        if (fmt == FMT_MBCC) rc = write_text(out, bundle.mbcc);
        else rc = cmc_mbc_write(out, &bundle.mbc);
        cmc_aot_bundle_free(&bundle);
    }
    if (rc != 0) fprintf(stderr, "cmochi: cannot write %s\n", out);
    else fprintf(stderr, "cmochi: %s -> %s\n", in, out);

    free(code);
    free(src);
    cmc_arena_free(&arena);
    return rc == 0 ? 0 : 1;
}
