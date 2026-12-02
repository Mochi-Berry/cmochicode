/*
 * cmochicode_module.c — the cmochicode compiler as a MochiBerry native module.
 *
 *   const cm = await import('cmochicode.dll');
 *   const c  = cm.compile('var x = 1; console.log(x);');   // -> C source
 *   const ok = cm.compileFile('examples/hello.js', 'out.c'); // -> true
 *
 * Lets MochiBerry transpile JS -> C at runtime, and lets the compiler be
 * driven from JS instead of only the standalone cmochi.exe CLI. The
 * compiler TUs (lex/parse/ir/emit) are linked in; only the *generated* C
 * borrows the MochiBerry GC/arena (via -DCMC_WITH_MOCHIBERRY), the
 * compiler itself is standalone.
 *
 * ABI contract (see mochiberry-native-modules skill):
 *   - export name is exactly `mbjs_init_module`
 *   - import specifier must end in `.dll`
 *   - never import mbjs.exe — resolve engine symbols from the host image
 *   - a C function that throws MUST return MBJS_EXCEPTION
 */
#include "mbjs_runtime.h"
#include "cmochi.h"
#include "aot.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static MBJSRuntime rt;

typedef MBJSValue (*NewArrayBufferCopyFn)(MBJSContext *, const uint8_t *, size_t);
typedef uint8_t *(*GetArrayBufferFn)(MBJSContext *, size_t *, MBJSValueConst);

static NewArrayBufferCopyFn p_new_array_buffer_copy;
static GetArrayBufferFn p_get_array_buffer;

static MBJSValue js_error(MBJSContext *ctx, const char *what);

static const char *resolve_array_buffer_symbols(void) {
#ifdef _WIN32
    HMODULE h = GetModuleHandleA(NULL);
    if (!h) return "GetModuleHandleA(NULL)";
    p_new_array_buffer_copy = (NewArrayBufferCopyFn)(void *)GetProcAddress(h, "MBJS_NewArrayBufferCopy");
    p_get_array_buffer = (GetArrayBufferFn)(void *)GetProcAddress(h, "MBJS_GetArrayBuffer");
#else
    void *h = dlopen(NULL, RTLD_NOW | RTLD_GLOBAL);
    if (!h) return "dlopen(NULL)";
    p_new_array_buffer_copy = (NewArrayBufferCopyFn)dlsym(h, "MBJS_NewArrayBufferCopy");
    p_get_array_buffer = (GetArrayBufferFn)dlsym(h, "MBJS_GetArrayBuffer");
#endif
    if (!p_new_array_buffer_copy) return "MBJS_NewArrayBufferCopy";
    if (!p_get_array_buffer) return "MBJS_GetArrayBuffer";
    return NULL;
}

static MBJSValue js_ab(MBJSContext *ctx, const unsigned char *data, size_t len) {
    if (!p_new_array_buffer_copy) return js_error(ctx, "ArrayBuffer ABI unavailable");
    return p_new_array_buffer_copy(ctx, data, len);
}

static char *js_cstr_len(MBJSContext *ctx, MBJSValueConst v, size_t *out_len)
{
    size_t len = 0;
    const char *p = rt.ToCStringLen(ctx, &len, v);
    char *out;
    if (!p)
        return NULL;
    out = (char *)malloc(len + 1);
    if (!out) {
        rt.FreeCString(ctx, p);
        return NULL;
    }
    memcpy(out, p, len);
    out[len] = 0;
    rt.FreeCString(ctx, p);
    if (out_len)
        *out_len = len;
    return out;
}

static MBJSValue js_str(MBJSContext *ctx, const char *s, size_t len)
{
    if (!s)
        return rt.NewStringLen(ctx, "", 0);
    return rt.NewStringLen(ctx, s, len);
}

static MBJSValue js_error(MBJSContext *ctx, const char *what)
{
    rt.ThrowTypeError(ctx, "cmochicode: %s", what);
    return MBJS_EXCEPTION; /* contract: a throwing C func returns MBJS_EXCEPTION */
}

/* compile(source) -> C source string */
static MBJSValue cmc_compile(MBJSContext *ctx, MBJSValueConst this_val,
                             int argc, MBJSValueConst *argv)
{
    size_t srclen = 0;
    char *src;
    CmcArena arena;
    CmcCtx cctx;
    CmcNode *prog;
    char *code;
    MBJSValue out;
    (void)this_val;
    if (argc < 1)
        return js_error(ctx, "compile needs a source string");
    src = js_cstr_len(ctx, argv[0], &srclen);
    if (!src)
        return js_error(ctx, "source conversion failed");

    cmc_arena_init(&arena);
    memset(&cctx, 0, sizeof cctx);
    cctx.arena = &arena;

    prog = cmc_parse(&cctx, src, srclen);
    if (cctx.err_count) {
        free(src);
        cmc_arena_free(&arena);
        return js_error(ctx, cctx.errbuf);
    }
    code = cmc_emit(&cctx, prog);
    out = js_str(ctx, code, strlen(code));
    free(code);
    free(src);
    cmc_arena_free(&arena);
    return out;
}

/* compileFile(inPath, outPath?) -> C source string, or true if outPath given */
static MBJSValue cmc_compile_file(MBJSContext *ctx, MBJSValueConst this_val,
                                  int argc, MBJSValueConst *argv)
{
    char *path;
    FILE *f;
    long size;
    char *buf;
    size_t got;
    MBJSValue out;
    (void)this_val;
    if (argc < 1)
        return js_error(ctx, "compileFile needs a path");
    path = js_cstr_len(ctx, argv[0], NULL);
    if (!path)
        return js_error(ctx, "compileFile path conversion failed");
    f = fopen(path, "rb");
    if (!f) {
        free(path);
        return js_error(ctx, "compileFile could not open file");
    }
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0) {
        fclose(f);
        free(path);
        return js_error(ctx, "compileFile could not stat file");
    }
    rewind(f);
    buf = (char *)malloc((size_t)size + 1);
    if (!buf) {
        fclose(f);
        free(path);
        return js_error(ctx, "compileFile out of memory");
    }
    got = fread(buf, 1, (size_t)size, f);
    buf[got] = 0;
    fclose(f);

    {
        CmcArena arena;
        CmcCtx cctx;
        CmcNode *prog;
        char *code;
        cmc_arena_init(&arena);
        memset(&cctx, 0, sizeof cctx);
        cctx.arena = &arena;
        prog = cmc_parse(&cctx, buf, got);
        if (cctx.err_count) {
            free(buf);
            free(path);
            cmc_arena_free(&arena);
            return js_error(ctx, cctx.errbuf);
        }
        code = cmc_emit(&cctx, prog);
        out = js_str(ctx, code, strlen(code));
        free(code);
        cmc_arena_free(&arena);
    }
    free(buf);
    free(path);
    return out;
}

static int cmc_build_aot(const char *src, size_t srclen, int hints,
                         const char *target, CmcAotBundle *out,
                         char *err, size_t errcap) {
    CmcArena arena;
    CmcCtx cctx;
    CmcNode *prog;
    char *code;
    memset(out, 0, sizeof *out);
    cmc_arena_init(&arena);
    memset(&cctx, 0, sizeof cctx);
    cctx.arena = &arena;
    cctx.allow_undefined = 1;
    cctx.aot_hints = hints;
    prog = cmc_parse(&cctx, src, srclen);
    if (cctx.err_count) {
        snprintf(err, errcap, "%s", cctx.errbuf);
        cmc_arena_free(&arena);
        return -1;
    }
    code = cmc_emit(&cctx, prog);
    *out = cmc_aot_bundle(&cctx, prog, code, src, srclen,
                          "<module>", target ? target : "native");
    free(code);
    cmc_arena_free(&arena);
    return 0;
}

static void cmc_aot_opts(MBJSContext *ctx, int argc, MBJSValueConst *argv, int *hints,
                         const char **target, char **target_buf) {
    *hints = 0;
    *target = "native";
    *target_buf = NULL;
    for (int i = 1; i < argc; i++) {
        if (MBJS_IsBool(argv[i])) {
            *hints = MBJS_VALUE_GET_BOOL(argv[i]) ? 1 : 0;
        } else if (MBJS_IsString(argv[i])) {
            char *s = js_cstr_len(ctx, argv[i], NULL);
            if (s) { free(*target_buf); *target_buf = s; *target = s; }
        }
    }
}

static MBJSValue cmc_emit_mbcc(MBJSContext *ctx, MBJSValueConst this_val,
                               int argc, MBJSValueConst *argv) {
    size_t srclen = 0;
    char *src;
    char err[512];
    char *target_buf = NULL;
    const char *target;
    int hints;
    CmcAotBundle b;
    MBJSValue out;
    (void)this_val;
    if (argc < 1) return js_error(ctx, "emitMBCC needs a source string");
    src = js_cstr_len(ctx, argv[0], &srclen);
    if (!src) return js_error(ctx, "source conversion failed");
    cmc_aot_opts(ctx, argc, argv, &hints, &target, &target_buf);
    if (cmc_build_aot(src, srclen, hints, target, &b, err, sizeof err) != 0) {
        free(src);
        free(target_buf);
        return js_error(ctx, err);
    }
    out = js_str(ctx, b.mbcc, strlen(b.mbcc));
    cmc_aot_bundle_free(&b);
    free(src);
    free(target_buf);
    return out;
}

static MBJSValue cmc_emit_mbc(MBJSContext *ctx, MBJSValueConst this_val,
                              int argc, MBJSValueConst *argv) {
    size_t srclen = 0;
    char *src;
    char err[512];
    char *target_buf = NULL;
    const char *target;
    int hints;
    CmcAotBundle b;
    MBJSValue out;
    (void)this_val;
    if (argc < 1) return js_error(ctx, "emitMBC needs a source string");
    src = js_cstr_len(ctx, argv[0], &srclen);
    if (!src) return js_error(ctx, "source conversion failed");
    cmc_aot_opts(ctx, argc, argv, &hints, &target, &target_buf);
    if (cmc_build_aot(src, srclen, hints, target, &b, err, sizeof err) != 0) {
        free(src);
        free(target_buf);
        return js_error(ctx, err);
    }
    out = js_ab(ctx, b.mbc.data, b.mbc.len);
    cmc_aot_bundle_free(&b);
    free(src);
    free(target_buf);
    return out;
}

static MBJSValue cmc_decompile(MBJSContext *ctx, MBJSValueConst this_val,
                               int argc, MBJSValueConst *argv) {
    size_t len = 0;
    uint8_t *data;
    char *text;
    MBJSValue out;
    (void)this_val;
    if (argc < 1) return js_error(ctx, "decompile needs an ArrayBuffer");
    data = p_get_array_buffer(ctx, &len, argv[0]);
    if (!data) return js_error(ctx, "decompile needs an ArrayBuffer");
    text = cmc_mbc_decompile(data, len);
    if (!text) return js_error(ctx, "invalid .mbc container");
    out = js_str(ctx, text, strlen(text));
    free(text);
    return out;
}

static MBJSValue cmc_read_mbc(MBJSContext *ctx, MBJSValueConst this_val,
                              int argc, MBJSValueConst *argv) {
    char *path;
    CmcMbc mbc;
    MBJSValue out;
    (void)this_val;
    if (argc < 1) return js_error(ctx, "readMBC needs a path");
    path = js_cstr_len(ctx, argv[0], NULL);
    if (!path) return js_error(ctx, "path conversion failed");
    if (cmc_mbc_read(path, &mbc) != 0) {
        free(path);
        return js_error(ctx, "cannot read .mbc file");
    }
    out = js_ab(ctx, mbc.data, mbc.len);
    cmc_mbc_free(&mbc);
    free(path);
    return out;
}

static MBJSValue cmc_save_mbc(MBJSContext *ctx, MBJSValueConst this_val,
                              int argc, MBJSValueConst *argv) {
    char *path;
    size_t len = 0;
    uint8_t *data;
    CmcMbc mbc;
    int rc;
    (void)this_val;
    if (argc < 2) return js_error(ctx, "saveMBC needs (path, ArrayBuffer)");
    path = js_cstr_len(ctx, argv[0], NULL);
    if (!path) return js_error(ctx, "path conversion failed");
    data = p_get_array_buffer(ctx, &len, argv[1]);
    if (!data) { free(path); return js_error(ctx, "saveMBC needs an ArrayBuffer"); }
    mbc.data = data;
    mbc.len = len;
    rc = cmc_mbc_write(path, &mbc);
    free(path);
    return MBJS_NewBool(ctx, rc == 0);
}

static MBJSValue cmc_version(MBJSContext *ctx, MBJSValueConst this_val,
                             int argc, MBJSValueConst *argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return js_str(ctx, "0.2.0", 5);
}

/* Export table — file scope so cmc_mod_init can bind the VALUES with
 * SetModuleExportList (AddModuleExportList only registers the NAMES). */
static const MBJSCFunctionListEntry cmc_tab[] = {
    MBJS_CFUNC_DEF("compile", 1, cmc_compile),
    MBJS_CFUNC_DEF("compileFile", 1, cmc_compile_file),
    MBJS_CFUNC_DEF("emitMBCC", 1, cmc_emit_mbcc),
    MBJS_CFUNC_DEF("emitMBC", 1, cmc_emit_mbc),
    MBJS_CFUNC_DEF("decompile", 1, cmc_decompile),
    MBJS_CFUNC_DEF("readMBC", 1, cmc_read_mbc),
    MBJS_CFUNC_DEF("saveMBC", 2, cmc_save_mbc),
    MBJS_CFUNC_DEF("version", 0, cmc_version),
};
#define CMC_TAB_N 8

/* mod_init callback — binds the function values into the module namespace.
 * MUST be non-NULL and return 0 (loader contract). */
static int cmc_mod_init(MBJSContext *ctx, MBJSModuleDef *m)
{
    return rt.SetModuleExportList(ctx, m, cmc_tab, CMC_TAB_N);
}

MBJS_MODULE_EXTERN MBJSModuleDef *mbjs_init_module(MBJSContext *ctx,
                                                   const char *name)
{
    const char *missing = mbjs_runtime_resolve(&rt);
    MBJSModuleDef *m;
    if (missing)
        return NULL;
    missing = resolve_array_buffer_symbols();
    if (missing)
        return NULL;
    m = rt.NewCModule(ctx, name ? name : "cmochicode", cmc_mod_init);
    if (!m)
        return NULL;
    if (rt.AddModuleExportList(ctx, m, cmc_tab, CMC_TAB_N) != 0)
        return NULL;
    return m;
}
