#include "aot.h"
#include "emit_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MBC_MAGIC "MBC1"
#define MBC_HEADER 64
#define MBC_SECTION 32
#define MBC_MAX_FUNCS 256

typedef struct {
    const char *name;
    int line;
} AotFunc;

typedef struct {
    AotFunc funcs[MBC_MAX_FUNCS];
    int nfuncs;
    int while_count;
    int for_count;
    int forof_count;
    int forin_count;
    int dowhile_count;
    int if_count;
    int call_count;
} AotMeta;

typedef struct {
    char tag[8];
    const unsigned char *data;
    uint64_t len;
    uint32_t flags;
} AotSection;

void cmc_aot_fingerprint(const char *data, size_t len, char out[17]) {
    uint64_t h = UINT64_C(1469598103934665603);
    for (size_t i = 0; i < len; i++) {
        h ^= (unsigned char)data[i];
        h *= UINT64_C(1099511628211);
    }
    snprintf(out, 17, "%016llx", (unsigned long long)h);
}

static void json_escape(Buf *b, const char *s) {
    b_put(b, "\"");
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            unsigned char c = *p;
            if (c == '"' || c == '\\') b_putf(b, "\\%c", c);
            else if (c == '\n') b_put(b, "\\n");
            else if (c == '\r') b_put(b, "\\r");
            else if (c == '\t') b_put(b, "\\t");
            else if (c < 32) b_putf(b, "\\u%04x", c);
            else b_putn(b, (const char *)&c, 1);
        }
    }
    b_put(b, "\"");
}

static int child_count(CmcNode *n) {
    int c = 0;
    if (!n) return 0;
    if (n->obj) c++;
    if (n->prop) c++;
    if (n->lhs) c++;
    if (n->rhs) c++;
    if (n->third && (void *)n->third != (void *)1) c++;   /* prefix sentinel is not a child */
    if (n->init) c++;
    if (n->test) c++;
    if (n->update) c++;
    if (n->stmt) c++;
    if (n->cons) c++;
    if (n->alt) c++;
    if (n->body) c++;
    if (n->left) c++;
    c += n->nargs;
    c += n->nelems;
    c += n->nstmts;
    c += n->ncases * 2;
    c += n->nparams;
    c += n->nquasis;
    c += n->nexprs;
    c += n->ndpat * 2;
    return c;
}

static CmcNode *child_at(CmcNode *n, int *idx) {
    if (!n) return NULL;
#define CHILD(field) do { if (n->field) { if ((*idx)++ == 0) return n->field; } } while (0)
    if (n->obj) { if ((*idx)-- == 0) return n->obj; }
    if (n->prop) { if ((*idx)-- == 0) return n->prop; }
    if (n->lhs) { if ((*idx)-- == 0) return n->lhs; }
    if (n->rhs) { if ((*idx)-- == 0) return n->rhs; }
    if (n->third && (void *)n->third != (void *)1) { if ((*idx)-- == 0) return n->third; }
    if (n->init) { if ((*idx)-- == 0) return n->init; }
    if (n->test) { if ((*idx)-- == 0) return n->test; }
    if (n->update) { if ((*idx)-- == 0) return n->update; }
    if (n->stmt) { if ((*idx)-- == 0) return n->stmt; }
    if (n->cons) { if ((*idx)-- == 0) return n->cons; }
    if (n->alt) { if ((*idx)-- == 0) return n->alt; }
    if (n->body) { if ((*idx)-- == 0) return n->body; }
    if (n->left) { if ((*idx)-- == 0) return n->left; }
#undef CHILD
    for (int i = 0; i < n->nargs; i++) if ((*idx)-- == 0) return n->args[i];
    for (int i = 0; i < n->nelems; i++) if ((*idx)-- == 0) return n->elems[i];
    for (int i = 0; i < n->nstmts; i++) if ((*idx)-- == 0) return n->stmts[i];
    for (int i = 0; i < n->ncases; i++) if ((*idx)-- == 0) return n->cases[i];
    for (int i = 0; i < n->ncases; i++) if ((*idx)-- == 0) return n->case_tests[i];
    for (int i = 0; i < n->nparams; i++) if ((*idx)-- == 0) return n->params[i];
    for (int i = 0; i < n->nquasis; i++) if ((*idx)-- == 0) return n->quasis[i];
    for (int i = 0; i < n->nexprs; i++) if ((*idx)-- == 0) return n->exprs[i];
    for (int i = 0; i < n->ndpat; i++) {
        if ((*idx)-- == 0) return n->dpat_keys[i];
        if ((*idx)-- == 0) return n->dpat_vals[i];
    }
    return NULL;
}

static void ast_node(Buf *b, CmcNode *n, int depth) {
    if (!n || depth > 96) { b_put(b, "null"); return; }
    b_putf(b, "{\"kind\":%d,\"line\":%d,\"col\":%d", (int)n->kind, n->line, n->col);
    if (n->name) { b_put(b, ",\"name\":"); json_escape(b, n->name); }
    if (n->fname) { b_put(b, ",\"fname\":"); json_escape(b, n->fname); }
    if (n->str) { b_put(b, ",\"str\":"); json_escape(b, n->str); }
    if (n->op) b_putf(b, ",\"op\":%d", n->op);
    if (n->nargs) b_putf(b, ",\"nargs\":%d", n->nargs);
    if (n->nparams) b_putf(b, ",\"nparams\":%d", n->nparams);
    if (n->nstmts) b_putf(b, ",\"nstmts\":%d", n->nstmts);
    int nc = child_count(n);
    b_put(b, ",\"kids\":[");
    int idx = 0;
    int emitted = 0;
    for (int i = 0; i < nc; i++) {
        CmcNode *c = child_at(n, &idx);
        if (!c) continue;
        if (emitted++) b_put(b, ",");
        ast_node(b, c, depth + 1);
    }
    b_put(b, "]}");
}

static void meta_walk(CmcNode *n, AotMeta *m, int depth) {
    if (!n || depth > 96) return;
    switch (n->kind) {
    case N_FUNC:
        if (m->nfuncs < MBC_MAX_FUNCS) {
            m->funcs[m->nfuncs].name = n->name ? n->name : (n->fname ? n->fname : "anonymous");
            m->funcs[m->nfuncs].line = n->line;
            m->nfuncs++;
        }
        break;
    case N_WHILE: m->while_count++; break;
    case N_FOR: m->for_count++; break;
    case N_FOROF: m->forof_count++; break;
    case N_FORIN: m->forin_count++; break;
    case N_DOWHILE: m->dowhile_count++; break;
    case N_IF: m->if_count++; break;
    case N_CALL: m->call_count++; break;
    default: break;
    }
    int nc = child_count(n);
    int idx = 0;
    for (int i = 0; i < nc; i++) {
        CmcNode *c = child_at(n, &idx);
        if (c) meta_walk(c, m, depth + 1);
    }
}

static char *recipe_json(CmcCtx *ctx, CmcNode *program, const char *fp,
                         const char *source_name, const char *target) {
    AotMeta m;
    memset(&m, 0, sizeof m);
    meta_walk(program, &m, 0);
    Buf b; b_init(&b);
    b_put(&b, "{\"schema\":\"mochi.mbc.recipe/1\",\"fingerprint\":");
    json_escape(&b, fp);
    b_put(&b, ",\"compiler\":\"cmochicode/0.2\",\"source\":");
    json_escape(&b, source_name ? source_name : "<memory>");
    b_put(&b, ",\"target\":");
    json_escape(&b, target ? target : "native");
    b_putf(&b, ",\"hints\":%s", (ctx && ctx->aot_hints) ? "true" : "false");
    b_putf(&b, ",\"functions\":[");
    for (int i = 0; i < m.nfuncs; i++) {
        if (i) b_put(&b, ",");
        b_put(&b, "{\"name\":");
        json_escape(&b, m.funcs[i].name);
        b_putf(&b, ",\"line\":%d}", m.funcs[i].line);
    }
    b_put(&b, "],\"loops\":{");
    b_putf(&b, "\"while\":%d,\"for\":%d,\"forof\":%d,\"forin\":%d,\"dowhile\":%d",
           m.while_count, m.for_count, m.forof_count, m.forin_count, m.dowhile_count);
    b_put(&b, "},\"sites\":{");
    b_putf(&b, "\"if\":%d,\"call\":%d", m.if_count, m.call_count);
    b_put(&b, "}}\n");
    return b.s;
}

char *cmc_aot_mbcc(const char *generated_c, const char *source,
                   size_t source_len, const char *source_name,
                   const char *target) {
    char fp[17];
    cmc_aot_fingerprint(source ? source : "", source_len, fp);
    Buf b; b_init(&b);
    b_putf(&b, "/* mochi.mbcc v1 fingerprint=%s */\n", fp);
    b_putf(&b, "/* @mailard.dialect mochi-c99 */\n");
    b_put(&b, "/* @mailard.source ");
    for (const char *p = source_name ? source_name : "<memory>"; p && *p; p++) {
        if (*p == '*' || *p == '/') b_put(&b, "_");
        else b_putn(&b, p, 1);
    }
    b_putf(&b, " */\n/* @mailard.target %s */\n", target ? target : "native");
    b_put(&b, "/* @mailard.rt cmochicode_rt.h */\n");
    b_putf(&b, "#ifndef MOCHI_MBCC_%s\n#define MOCHI_MBCC_%s\n", fp, fp);
    if (generated_c) b_put(&b, generated_c);
    b_put(&b, "\n#endif\n");
    return b.s;
}

static void put32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xff);
    p[1] = (unsigned char)((v >> 8) & 0xff);
    p[2] = (unsigned char)((v >> 16) & 0xff);
    p[3] = (unsigned char)((v >> 24) & 0xff);
}

static void put64(unsigned char *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (unsigned char)((v >> (i * 8)) & 0xff);
}

static uint32_t get32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t get64(const unsigned char *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)p[i] << (i * 8);
    return v;
}

static unsigned char *mbc_pack(AotSection *sec, int nsec, uint64_t fp, size_t *out_len) {
    uint64_t total = MBC_HEADER + (uint64_t)MBC_SECTION * (uint64_t)nsec;
    for (int i = 0; i < nsec; i++) total += sec[i].len;
    if (total > SIZE_MAX) return NULL;
    unsigned char *data = (unsigned char *)calloc(1, (size_t)total);
    if (!data) return NULL;
    memcpy(data, MBC_MAGIC, 4);
    data[4] = 1; data[5] = 0;
    put32(data + 8, MBC_HEADER);
    put32(data + 12, (uint32_t)nsec);
    put64(data + 16, total);
    put64(data + 24, fp);
    put64(data + 32, (uint64_t)sec[0].len);
    put64(data + 40, (uint64_t)sec[1].len);
    for (int i = 0; i < nsec; i++) {
        unsigned char *e = data + MBC_HEADER + i * MBC_SECTION;
        memcpy(e, sec[i].tag, 8);
        put64(e + 8, 0);
        put64(e + 16, sec[i].len);
        put32(e + 24, sec[i].flags);
    }
    size_t off = MBC_HEADER + (size_t)MBC_SECTION * (size_t)nsec;
    for (int i = 0; i < nsec; i++) {
        unsigned char *e = data + MBC_HEADER + i * MBC_SECTION;
        put64(e + 8, (uint64_t)off);
        if (sec[i].len) memcpy(data + off, sec[i].data, (size_t)sec[i].len);
        off += (size_t)sec[i].len;
    }
    *out_len = (size_t)total;
    return data;
}

CmcAotBundle cmc_aot_bundle(CmcCtx *ctx, CmcNode *program,
                            const char *generated_c, const char *source,
                            size_t source_len, const char *source_name,
                            const char *target) {
    CmcAotBundle out;
    memset(&out, 0, sizeof out);
    cmc_aot_fingerprint(source ? source : "", source_len, out.fingerprint);
    out.mbcc = cmc_aot_mbcc(generated_c, source, source_len, source_name, target);
    char *recipe = recipe_json(ctx, program, out.fingerprint, source_name, target);
    Buf ast; b_init(&ast);
    ast_node(&ast, program, 0);
    b_put(&ast, "\n");
    static const char profile[] = "{\"schema\":\"mochi.mbp/1\",\"samples\":0}\n";
    static const char deps[] = "{\"runtime\":\"cmochicode_rt.h\",\"abi\":\"cmochi-c99/1\"}\n";
    AotSection sec[6];
    memset(sec, 0, sizeof sec);
    memcpy(sec[0].tag, "MBCC\0\0\0\0", 8);
    sec[0].data = (const unsigned char *)out.mbcc;
    sec[0].len = strlen(out.mbcc);
    memcpy(sec[1].tag, "SRC\0\0\0\0\0", 8);
    sec[1].data = (const unsigned char *)(source ? source : "");
    sec[1].len = source_len;
    memcpy(sec[2].tag, "BYTECODE", 8);
    sec[2].data = (const unsigned char *)ast.s;
    sec[2].len = ast.len;
    memcpy(sec[3].tag, "RECIPE\0\0", 8);
    sec[3].data = (const unsigned char *)recipe;
    sec[3].len = strlen(recipe);
    memcpy(sec[4].tag, "PROFILE\0", 8);
    sec[4].data = (const unsigned char *)profile;
    sec[4].len = strlen(profile);
    memcpy(sec[5].tag, "DEPS\0\0\0\0", 8);
    sec[5].data = (const unsigned char *)deps;
    sec[5].len = strlen(deps);
    uint64_t fp = 0;
    for (int i = 0; i < 16; i++) {
        char c = out.fingerprint[i];
        int v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : 0;
        fp = (fp << 4) | (uint64_t)v;
    }
    out.mbc.data = mbc_pack(sec, 6, fp, &out.mbc.len);
    free(ast.s);
    free(recipe);
    return out;
}

void cmc_aot_bundle_free(CmcAotBundle *b) {
    if (!b) return;
    free(b->mbcc);
    free(b->mbc.data);
    b->mbcc = NULL;
    b->mbc.data = NULL;
    b->mbc.len = 0;
}

char *cmc_mbc_decompile(const unsigned char *data, size_t len) {
    if (!data || len < MBC_HEADER || memcmp(data, MBC_MAGIC, 4) != 0) return NULL;
    uint32_t nsec = get32(data + 12);
    if (nsec > 128 || len < MBC_HEADER + (size_t)MBC_SECTION * nsec) return NULL;
    for (uint32_t i = 0; i < nsec; i++) {
        const unsigned char *e = data + MBC_HEADER + i * MBC_SECTION;
        if (memcmp(e, "MBCC", 4) != 0) continue;
        uint64_t off = get64(e + 8);
        uint64_t sz = get64(e + 16);
        if (off > len || sz > len - off) return NULL;
        char *s = (char *)malloc((size_t)sz + 1);
        if (!s) return NULL;
        memcpy(s, data + off, (size_t)sz);
        s[sz] = 0;
        return s;
    }
    return NULL;
}

int cmc_mbc_write(const char *path, const CmcMbc *mbc) {
    if (!path || !mbc || !mbc->data) return -1;
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t n = fwrite(mbc->data, 1, mbc->len, f);
    fclose(f);
    return n == mbc->len ? 0 : -1;
}

int cmc_mbc_read(const char *path, CmcMbc *out) {
    if (!path || !out) return -1;
    memset(out, 0, sizeof *out);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return -1; }
    rewind(f);
    unsigned char *data = (unsigned char *)malloc((size_t)sz);
    if (!data) { fclose(f); return -1; }
    size_t got = fread(data, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) { free(data); return -1; }
    out->data = data;
    out->len = got;
    return 0;
}

void cmc_mbc_free(CmcMbc *mbc) {
    if (!mbc) return;
    free(mbc->data);
    mbc->data = NULL;
    mbc->len = 0;
}
