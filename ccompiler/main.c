/*
 * mbjsc — MochiAOT CLI compiler, the front of the MochiJIT chain.
 *
 *   MochiAOT      the AOT compiler itself (this binary, JS -> C99)
 *   MochiJIT      the runtime JIT side (mochijsnative.jit)
 *   MochiTurboJ   the tiered / TurboJet part of MochiJIT (Tier 0/1/2)
 *
 *   mbjsc [options] <input.js> [ -o out.c | out.mbcc | out.mbc | out.exe ]
 *
 * Pipeline: lex + parse + typed micro-IR + escape/scope analysis + pure C99
 * emitter, all one process, all C99. The output compiles standalone with
 * `gcc -O2 -s out.c -o app`, or as a MochiBerry native module (-DCMC_WITH_MOCHIBERRY).
 *
 * Modes (CompileMode in the MochiTurboJ design):
 *   --emit-c99    (default) pure C99                     -> out.c
 *   --emit-mbcc             C--/MLIR hybrid IR           -> out.mbcc
 *   --emit-mbc              .mbc bytecode+trace container-> out.mbc
 *   --emit-exe              native executable via gcc    -> out.exe
 *   --decompile  in.mbc     .mbc -> .mbcc                (needs the native plugin; honest error if absent)
 *   --print-ast             lex+parse only, dump IR tree (no emit)
 */
#include "cmochi.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) mkdir((p), 0755)
#endif

#define MBJSC_VERSION "mbjsc (MochiAOT) 0.1.0"

typedef enum {
    MODE_EMIT_MBCC,
    MODE_EMIT_C99,
    MODE_EMIT_MBC,
    MODE_EMIT_EXE,
    MODE_DECOMPILE,
    MODE_PRINT_AST
} CompileMode;

typedef struct {
    CompileMode mode;
    const char *input_file;
    const char *output_file;
    int  optimize_level;      /* 0..3 -> -O0..-O3 */
    int  enable_mailard;      /* annotate the MLIR hints in .mbcc */
    int  enable_llvm;        /* reserved: LLVM bridge is an external plugin */
    int  enable_turboj;      /* --jit/--turboj: link the MochiJIT (TurboJet) hooks */
    int  jit_stats;          /* --jit-stats: print the tier report at exit    */
    const char *trace_cache;/* --trace-cache <file.mbc>: .mbc trace cache     */
    const char *target_arch;  /* "x86_64" | "aarch64" */
} CompileOptions;

static void print_usage(void) {
    printf("%s - MochiBerry JavaScript Compiler (AOT, C99)\n", MBJSC_VERSION);
    printf("Usage: mbjsc [options] <input.js> [ -o <file> ]\n\n");
    printf("Options:\n");
    printf("  -o <file>        Output file (ext picks the mode: .c/.mbcc/.mbc/.exe)\n");
    printf("  --emit-c99       Emit Pure C99 (default)\n");
    printf("  --emit-mbcc      Emit .mbcc (C--/MLIR hybrid IR + hot-loop hints)\n");
    printf("  --emit-mbc       Emit .mbc (bytecode + trace-cache container)\n");
    printf("  --emit-exe       Emit native .exe through the host C compiler\n");
    printf("  --decompile      Decompile .mbc -> .mbcc (needs the MochiTurboJ plugin)\n");
    printf("  --print-ast      Stop after parse and dump the top-level IR nodes\n");
    printf("  --optimize <n>   Optimization level 0-3 (default 2, when building)\n");
    printf("  --mailard        Enable Mailard MLIR annotation in the .mbcc output\n");
    printf("  --llvm           Enable LLVM backend (plugin bridge)\n");
    printf("  --jit            Enable MochiJIT (MochiTurboJ) tiering hooks in the product\n");
    printf("  --turboj         Alias of --jit (TurboJet tiering hooks)\n");
    printf("  --jit-stats      Print the tier report to stderr before exit\n");
    printf("  --trace-cache <f>.mbc  Persist the .mbc trace cache (Tier 1 stencils)\n");
    printf("  --target <arch>  Target architecture (x86_64, aarch64)\n");
    printf("  --version        Print version and exit\n");
    printf("  -h, --help       Print this help and exit\n");
    printf("Modes and flags: OPTIONS_MARKER\n");
}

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
    if (!f) { fprintf(stderr, "mbjsc: cannot open %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = (char *)malloc((size_t)sz + 1);
    if (b && sz > 0 && fread(b, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "mbjsc: short read on %s\n", path); exit(1);
    }
    b[sz ? sz : 0] = 0;
    fclose(f);
    *len = (size_t)sz;
    return b;
}

static int has_ext(const char *s, const char *e) {
    size_t ls = strlen(s), le = strlen(e);
    return ls >= le && strcmp(s + ls - le, e) == 0;
}

/* pick the compile mode from the explicit flags, else the output extension */
static CompileMode mode_from_ext(const char *out) {
    if (has_ext(out, ".mbcc")) return MODE_EMIT_MBCC;
    if (has_ext(out, ".mbc"))  return MODE_EMIT_MBC;
    if (has_ext(out, ".exe"))  return MODE_EMIT_EXE;
    return MODE_EMIT_C99;   /* .c and anything else = pure C99 */
}

/* Convert an MSYS-style path (/c/foo, /e/bar, /tmp/x) into a native
 * Windows path (C:/foo, E:/bar, $TMPDIR/x) that fopen/system can use.
 * MSYS path conversion is OFF for native tools here, so we do it by hand. */
static void native_path(const char *p, char *buf, size_t n) {
    const char *base = NULL;
    if ((p[0] == '/' && p[1] == 'c' && p[2] == '/') ||
        (p[0] == '/' && p[1] == 'C' && p[2] == '/')) {
        base = p + 3; snprintf(buf, n, "C:/%s", base);
    } else if ((p[0] == '/' && p[1] == 'e' && p[2] == '/') ||
               (p[0] == '/' && p[1] == 'E' && p[2] == '/')) {
        base = p + 3; snprintf(buf, n, "E:/%s", base);
    } else if (strncmp(p, "/tmp/", 5) == 0) {
        const char *td = getenv("TMPDIR");
        if (td && *td) snprintf(buf, n, "%s/%s", td, p + 5);
        else           snprintf(buf, n, "C:/tmp/%s", p + 5);
    } else {
        snprintf(buf, n, "%s", p);
    }
}

/* ---------- run the host C compiler (for --emit-exe / -o *.exe) ---------- */
static int run_cc(const char **cmd) {
    size_t n = 0; while (cmd[n]) n++;
    char line[8192]; line[0] = 0;
    for (size_t i = 0; i < n; i++) {
        strncat(line, cmd[i], sizeof line - strlen(line) - 2);
        if (i + 1 < n) strncat(line, " ", sizeof line - strlen(line) - 2);
    }
    fprintf(stderr, "mbjsc: %s\n", line);
    return system(line);
}

/* .mbc container: magic + version + arch + jit tier + payload size + C99 body.
 * MochiTurboJ decompiles the .c payload and appends the trace cache to it. */
static int write_mbc(const char *path, const char *cbody, const CompileOptions *o) {
    char tmp[2048];
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "mbjsc: cannot write %s\n", path); return 1; }
    size_t body = strlen(cbody);
    unsigned char arch = strcmp(o->target_arch, "aarch64") == 0 ? 1 : 0;
    snprintf(tmp, sizeof tmp, "CMOCHI.JIT\nAOT/C99\n"); fwrite(tmp, 1, strlen(tmp), f);
    fwrite(&arch, 1, 1, f);
    unsigned char v = 1; fwrite(&v, 1, 1, f);
    unsigned long long sz = (unsigned long long)body; fwrite(&sz, 8, 1, f);
    fwrite(cbody, 1, body, f);
    fclose(f);
    return 0;
}

int main(int argc, char **argv) {
    CompileOptions o;
    memset(&o, 0, sizeof o);
    o.mode = MODE_EMIT_C99;
    o.optimize_level = 2;
    o.target_arch = "x86_64";
    const char *out = NULL;
    int want_help = 0, want_version = 0, print_ast = 0;

    const char **inputs = (const char **)calloc((size_t)argc, sizeof(char *));
    int ninputs = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-' || strcmp(a, "-") == 0) { inputs[ninputs++] = a; continue; }
        if (strcmp(a, "-o") == 0 && i + 1 < argc) { out = argv[++i]; continue; }
        if (strcmp(a, "--emit-c99") == 0)      { o.mode = MODE_EMIT_C99; continue; }
        if (strcmp(a, "--emit-mbcc") == 0)     { o.mode = MODE_EMIT_MBCC; continue; }
        if (strcmp(a, "--emit-mbc") == 0)      { o.mode = MODE_EMIT_MBC; continue; }
        if (strcmp(a, "--emit-exe") == 0)      { o.mode = MODE_EMIT_EXE; continue; }
        if (strcmp(a, "--decompile") == 0)     { o.mode = MODE_DECOMPILE; continue; }
        if (strcmp(a, "--print-ast") == 0)     { print_ast = 1; o.mode = MODE_PRINT_AST; continue; }
        if (strcmp(a, "--optimize") == 0 && i + 1 < argc) {
            o.optimize_level = atoi(argv[++i]);
            if (o.optimize_level < 0) o.optimize_level = 0;
            if (o.optimize_level > 3) o.optimize_level = 3;
            continue;
        }
        if (strcmp(a, "--mailard") == 0)       { o.enable_mailard = 1; continue; }
        if (strcmp(a, "--llvm") == 0)          { o.enable_llvm = 1; continue; }
        if (strcmp(a, "--turboj") == 0)        { o.enable_turboj = 1; continue; }
        if (strcmp(a, "--jit") == 0)           { o.enable_turboj = 1; continue; }
        if (strcmp(a, "--jit-stats") == 0)     { o.jit_stats = 1; continue; }
        if (strcmp(a, "--trace-cache") == 0 && i + 1 < argc) { o.trace_cache = argv[++i]; continue; }
        if (strcmp(a, "--target") == 0 && i + 1 < argc) {
            const char *t = argv[++i];
            if (strcmp(t, "aarch64") != 0 && strcmp(t, "x86_64") != 0) {
                fprintf(stderr, "mbjsc: unsupported --target '%s' (use x86_64 or aarch64)\n", t);
                return 1;
            }
            o.target_arch = t; continue;
        }
        if (strcmp(a, "--version") == 0)  { want_version = 1; continue; }
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) { want_help = 1; continue; }
        fprintf(stderr, "mbjsc: unknown option '%s' (try --help)\n", a);
        return 1;
    }

    if (want_version) { printf("%s\n", MBJSC_VERSION); return 0; }
    if (want_help || ninputs == 0) { print_usage(); return want_help ? 0 : 1; }
    if (ninputs > 1) {
        fprintf(stderr, "mbjsc: exactly one input file (got %d)\n", ninputs);
        return 1;
    }
    const char *in = inputs[0];
    {
        static char ninbuf[2048];
        native_path(in, ninbuf, sizeof ninbuf);
        in = ninbuf;
    }

    if (o.mode == MODE_DECOMPILE && !out) {
        fprintf(stderr, "mbjsc: --decompile needs -o <out.mbcc> and the MochiTurboJ plugin\n");
        return 1;
    }
    if (o.mode == MODE_DECOMPILE) {
        /* honest: the .mbc decompiler lives in the native MochiTurboJ plugin */
        fprintf(stderr,
            "mbjsc: --decompile is served by the MochiTurboJ native plugin\n"
            "           (libmochiturboj); load the .mbc through mochijsnative.compiler.loadMBC()\n");
        return 2;
    }

    if (!out && o.mode != MODE_PRINT_AST) {
        static char def[1024];
        const char *base = strrchr(in, '/'); const char *base2 = strrchr(in, '\\');
        const char *bn = base > base2 ? base : base2; bn = bn ? bn + 1 : in;
        CompileMode m = o.mode;
        const char *ext = m == MODE_EMIT_MBCC ? ".mbcc" : m == MODE_EMIT_MBC ? ".mbc" :
                          m == MODE_EMIT_EXE ? ".exe" : ".c";
        size_t stemlen = strrchr(bn, '.') ? (size_t)(strrchr(bn, '.') - bn) : strlen(bn);
        snprintf(def, sizeof def, "%.*s%s", (int)stemlen, bn, ext);
        out = def;
    }

    /* normalize -o to a native path once, for every mode */
    {
        static char noutbuf[2048];
        native_path(out, noutbuf, sizeof noutbuf);
        out = noutbuf;
    }

    size_t len;
    char *src = read_file(in, &len);

    CmcArena arena;
    cmc_arena_init(&arena);
    CmcCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.arena = &arena;
    ctx.enable_turboj = o.enable_turboj;
    ctx.turboj_stats  = o.jit_stats;
    ctx.turboj_cache  = o.trace_cache;
    ctx.target_arch = o.target_arch;

    CmcNode *prog = cmc_parse(&ctx, src, len);
    if (o.mode == MODE_PRINT_AST) {
        printf("nstmts=%d\n", prog->nstmts);
        for (int i = 0; i < prog->nstmts; i++) {
            CmcNode *s = prog->stmts[i];
            printf("  [%d] kind=%d", i, s->kind);
            if (s->kind == N_FUNC) printf(" (func)");
            printf("\n");
        }
        return 0;
    }
    if (getenv("CMC_DEBUG")) {
        fprintf(stderr, "nstmts=%d\n", prog->nstmts);
    }
    if (ctx.err_count) {
        fprintf(stderr, "%s\n", ctx.errbuf);
        return 1;
    }
    char *code = cmc_emit(&ctx, prog);

    /* ---- .mbcc: C99 body wrapped with the Mailard MLIR / C-- annotations
     *      (BAGIAN VII & §15 of the MochiTurboJ design) ---- */
    if (o.mode == MODE_EMIT_MBCC) {
        ensure_dir(out);
        FILE *f = fopen(out, "wb");
        if (!f) { fprintf(stderr, "mbjsc: cannot write %s\n", out); return 1; }
        /* FNV-1a 64-bit fingerprint of the source (idempotent rebuild id) */
        unsigned long long fp = 1469598103934665603ULL;
        for (size_t i = 0; i < len; i++) { fp ^= (unsigned char)src[i]; fp *= 1099511628211ULL; }
        fputs("// @mailard.dialect     = \"mochi.c--\"\n", f);
        fprintf(f, "// @mailard.source      = \"%s\"\n", in);
        fprintf(f, "// @mailard.fingerprint = 0x%016llx\n", fp);
        fprintf(f, "// @mailard.target      = \"%s\"\n", o.target_arch);
        fputs("// @mailard.rt          = \"core\"\n", f);
        fprintf(f, "// @mailard.tier        = \"%d\"\n", o.enable_turboj ? 1 : 0);
        if (o.enable_mailard) fputs("// @mailard.hint = \"hot_loop, escape=true\"\n", f);
        else                  fputs("// @mailard.hint = \"hot_loop\"\n", f);
        fputs("// @mailard.type_stable = \"number\"\n", f);
        fputs("// --- C-- / C99 hybrid body (Mailard lowers this to MLIR) ---\n", f);
        fputs(code, f);
        fclose(f);
        fprintf(stderr, "mbjsc: %s -> %s (.mbcc)\n", in, out);
        return 0;
    }

    if (o.mode == MODE_EMIT_MBC) {
        ensure_dir(out);
        int rc = write_mbc(out, code, &o);
        if (rc) return 1;
        fprintf(stderr, "mbjsc: %s -> %s (.mbc, %u bytes payload)\n", in, out, (unsigned)strlen(code));
        return 0;
    }

    if (o.mode == MODE_EMIT_EXE) {
        ensure_dir(out);
        char nout[2048], tmpc[2048];
        native_path(out, nout, sizeof nout);
        snprintf(tmpc, sizeof tmpc, "%s.mbjsc.c", nout);
        FILE *f = fopen(tmpc, "wb");
        if (!f) { fprintf(stderr, "mbjsc: cannot write %s\n", tmpc); return 1; }
        fputs(code, f);
        fclose(f);
        char opt[8]; snprintf(opt, sizeof opt, "-O%d", o.optimize_level);
        const char *cc = getenv("CC");
        if (!cc || !*cc) cc =
#ifdef _WIN32
            "gcc";
#else
            "cc";
#endif
        /* when --jit is on the generated program needs the MochiJIT runtime:
         * the TurboJet engine plus the Tier-1 trace engine. Both are
         * resolved relative to the mbjsc executable, like the runtime header. */
        char tjrt[2][2600];
        int  tjrt_n = 0;
        if (o.enable_turboj) {
            char txdir[2048];
            const char *tsp = strrchr(argv[0], '/');
            const char *tsp2 = strrchr(argv[0], '\\');
            const char *tsep = tsp > tsp2 ? tsp : tsp2;
            if (tsep && tsep != argv[0]) {
                size_t td = (size_t)(tsep - argv[0]);
                if (td >= sizeof txdir) td = sizeof txdir - 1;
                memcpy(txdir, argv[0], td); txdir[td] = 0;
                snprintf(tjrt[0], sizeof tjrt[0], "%s/../runtime/mochitj.c", txdir);
                snprintf(tjrt[1], sizeof tjrt[1], "%s/../runtime/mochitj_trace.c", txdir);
            } else {
                snprintf(tjrt[0], sizeof tjrt[0], "runtime/mochitj.c");
                snprintf(tjrt[1], sizeof tjrt[1], "runtime/mochitj_trace.c");
            }
            tjrt_n = 2;
        }
        /* runtime include dir, resolved relative to the mbjsc executable */
        char rtflag[2200];
        {
            char exedir[2048];
            const char *sp = strrchr(argv[0], '/');
            const char *sp2 = strrchr(argv[0], '\\');
            const char *sep = sp > sp2 ? sp : sp2;
            if (sep && sep != argv[0]) {
                size_t d = (size_t)(sep - argv[0]);
                if (d >= sizeof exedir) d = sizeof exedir - 1;
                memcpy(exedir, argv[0], d); exedir[d] = 0;
                snprintf(rtflag, sizeof rtflag, "-I%s/../runtime", exedir);
            } else {
                snprintf(rtflag, sizeof rtflag, "-Iruntime");
            }
        }
        const char *cmd[16];
        int cn = 0;
        cmd[cn++] = cc; cmd[cn++] = opt; cmd[cn++] = "-s"; cmd[cn++] = "-std=c99";
        cmd[cn++] = rtflag; cmd[cn++] = tmpc;
        for (int t = 0; t < tjrt_n; t++) cmd[cn++] = tjrt[t];
        cmd[cn++] = "-o"; cmd[cn++] = nout; cmd[cn++] = "-lm"; cmd[cn] = NULL;
        int rc = run_cc(cmd);
        remove(tmpc);
        if (rc != 0) { fprintf(stderr, "mbjsc: C compiler failed (%d)\n", rc); return 1; }
        fprintf(stderr, "mbjsc: %s -> %s\n", in, out);
        return 0;
    }

    /* MODE_EMIT_C99 (default) */
    ensure_dir(out);
    FILE *f = fopen(out, "wb");
    if (!f) { fprintf(stderr, "mbjsc: cannot write %s\n", out); return 1; }
    fputs(code, f);
    fclose(f);
    fprintf(stderr, "mbjsc: %s -> %s\n", in, out);
    return 0;
}