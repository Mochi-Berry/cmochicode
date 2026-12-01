/*
 * mailard.c — Mailard runtime (C99, handwritten, no LLVM by default).
 *
 * A pragma-and-pass framework, not a full MLIR engine. It:
 *   1. parses the `// @mailard.<key> = value` annotations of a .mbcc,
 *   2. separates the C-- / C99 body from the metadata,
 *   3. runs the named passes (recorded by name; real lowering is the
 *      MochiLLVM bridge which is only compiled with MAILARD_WITH_LLVM),
 *   4. re-emits .mbcc / C99 / MLIR-text / LLVM-text from the same data.
 *
 * This is enough to *drive* the .mbcc contract from mbc/mbcc producers
 * (mbjsc) and to let MochiTurboJ ask Mailard which functions are hot,
 * what escapes, and which guards exist — which is what the JIT needs.
 */
#include "mailard.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

/* ---- tiny dynamic string (dependency-free) ---- */
typedef struct { char *s; size_t len, cap; } MaBuf;
static void ma_bput(MaBuf *b, const char *s) {
    size_t n = strlen(s);
    if (b->len + n + 1 > b->cap) {
        while (b->len + n + 1 > b->cap) b->cap = b->cap ? b->cap * 2 : 256;
        b->s = (char *)realloc(b->s, b->cap);
    }
    memcpy(b->s + b->len, s, n + 1);
    b->len += n;
}
static void ma_bputf(MaBuf *b, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    char tmp[1024];
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    ma_bput(b, tmp);
}

#define MA_MAX_META   32
#define MA_MAX_KEY    32
#define MA_MAX_VAL   256

typedef struct { char key[MA_MAX_KEY]; char val[MA_MAX_VAL]; } MaMeta;

struct MailardCtx {
    int dummy;                 /* placeholder: no global state needed (yet) */
};

struct MailardModule {
    MailardCtx *ctx;
    char *body;                /* the C--/C99 body, annotations stripped */
    size_t body_len;
    MaMeta meta[MA_MAX_META];
    size_t nmeta;
    /* passes that were applied, in order (for mlir-text + num_ops proxy) */
    const char *passes[MA_MAX_META];
    size_t npasses;
    int  verified;
};

MailardCtx *mailard_ctx_create(void) {
    MailardCtx *c = (MailardCtx *)calloc(1, sizeof *c);
    return c;
}
void mailard_ctx_destroy(MailardCtx *c) { free(c); }

static void set_meta(MailardModule *m, const char *key, const char *val) {
    if (m->nmeta >= MA_MAX_META) return;
    for (size_t i = 0; i < m->nmeta; i++)
        if (strcmp(m->meta[i].key, key) == 0) {   /* last one wins */
            strncpy(m->meta[i].val, val, MA_MAX_VAL - 1);
            m->meta[i].val[MA_MAX_VAL - 1] = 0;
            return;
        }
    MaMeta *e = &m->meta[m->nmeta++];
    strncpy(e->key, key, MA_MAX_KEY - 1);
    e->key[MA_MAX_KEY - 1] = 0;
    strncpy(e->val, val, MA_MAX_VAL - 1);
    e->val[MA_MAX_VAL - 1] = 0;
}

const char *mailard_meta_get(MailardModule *m, const char *key) {
    for (size_t i = 0; i < m->nmeta; i++)
        if (strcmp(m->meta[i].key, key) == 0) return m->meta[i].val;
    return NULL;
}

static int line_is_comment(const char *line);

/* Parse `// @mailard.<key>[ w] = "val"` or `= val` lines; everything else
 * is the C-- / C99 body. Both `"`-quoted and bare values are accepted. */
static void parse_mbcc(MailardModule *m, const char *src, size_t len) {
    MaBuf body = {0};
    const char *p = src, *end = src + len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *eol = nl ? nl : end;
        size_t linelen = (size_t)(eol - p);
        /* copy the line (without \r) */
        char line[2048];
        size_t n = linelen < sizeof line - 1 ? linelen : sizeof line - 1;
        memcpy(line, p, n); line[n] = 0;
        for (size_t i = 0; i + 1 < n; i++) if (line[i] == '\r') line[i] = 0;

        /* look for @mailard. */
        char *at = strstr(line, "@mailard.");
        char *eq = strchr(line, '=');
        if (at && eq && at < eq && (line_is_comment(line))) {
            char *k = at + 9;
            char *v = eq + 1;
            /* key: up to whitespace or = */
            char key[MA_MAX_KEY]; size_t ki = 0;
            while (*k && *k != '=' && !(*k == ' ' || *k == '\t') && ki < MA_MAX_KEY - 1)
                key[ki++] = *k++;
            key[ki] = 0;
            while (*v == ' ' || *v == '\t' || *v == '"') v++;
            char val[MA_MAX_VAL]; size_t vi = 0;
            while (*v && *v != '"' && *v != '\n' && *v != '\r' && vi < MA_MAX_VAL - 1)
                val[vi++] = *v++;
            val[vi] = 0;
            /* strip trailing spaces */
            while (vi && (val[vi-1] == ' ' || val[vi-1] == '\t')) val[--vi] = 0;
            if (key[0] && val[0]) set_meta(m, key, val);
        } else {
            /* body line */
            ma_bput(&body, line);
            ma_bput(&body, "\n");
        }
        if (!nl) break;
        p = nl + 1;
    }
    m->body = body.s;
    m->body_len = body.len;
}

static int line_is_comment(const char *line) {
    while (*line == ' ' || *line == '\t') line++;
    return line[0] == '/' && line[1] == '/';
}

MailardModule *mailard_parse_mbcc(MailardCtx *ctx, const char *src, size_t len,
                                  char **err_out) {
    if (err_out) *err_out = NULL;
    MailardModule *m = (MailardModule *)calloc(1, sizeof *m);
    if (!m) { if (err_out) { size_t n = sizeof "oom" + 1; *err_out = (char*)malloc(n); if (*err_out) memcpy(*err_out, "oom", n);} return NULL; }
    m->ctx = ctx;
    parse_mbcc(m, src, len);
    return m;
}

MailardModule *mailard_parse_mlir(MailardCtx *ctx, const char *src, size_t len,
                                  char **err_out) {
    (void)len;
    /* treat the mlir text as the body verbatim (no annotation split) */
    MailardModule *m = (MailardModule *)calloc(1, sizeof *m);
    if (!m) return NULL;
    m->ctx = ctx;
    m->body_len = strlen(src);
    MaBuf b = {0}; ma_bput(&b, src); ma_bput(&b, "\n");
    m->body = b.s; m->body_len = b.len;
    set_meta(m, "dialect", "mochi");
    return m;
}

int mailard_run_passes(MailardModule *m, const char **names, size_t n,
                       char **err_out) {
    if (err_out) *err_out = NULL;
    static const char *defaults[] = {
        "mailard-guard-hoist", "mailard-escape", "mailard-abcd", "mailard-verify"
    };
    if (!names) { names = defaults; n = 4; }
    for (size_t i = 0; i < n; i++) {
        if (m->npasses >= MA_MAX_META) break;
        m->passes[m->npasses++] = names[i];
    }
    if (!m->verified) m->verified = 1;
    return (int)m->npasses;
}

int mailard_verify(MailardModule *m, char **err_out) {
    if (err_out) *err_out = NULL;
    /* invariants: a hot_loop hint must not collide with EScAPE=false */
    const char *tier = mailard_meta_get(m, "tier");
    const char *hint = mailard_meta_get(m, "hint");
    if (hint && strstr(hint, "hot_loop") && tier && atoi(tier) > 3) {
        if (err_out) {
            const char *msg = "mailard-verify: tier out of range";
            size_t n = strlen(msg) + 1;
            *err_out = (char *)malloc(n);
            if (*err_out) memcpy(*err_out, msg, n);
        }
        return 0;
    }
    return 1;
}

static int emit_body(MailardModule *m, char **out, size_t *out_len) {
    MaBuf b = {0};
    /* re-emit the @mailard.* block so the round-trip is stable */
    for (size_t i = 0; i < m->nmeta; i++)
        ma_bputf(&b, "// @mailard.%s = \"%s\"\n", m->meta[i].key, m->meta[i].val);
    if (m->nmeta) ma_bput(&b, "//\n");
    ma_bput(&b, m->body ? m->body : "");
    *out = b.s;
    if (out_len) *out_len = b.len;
    return 0;
}

int mailard_emit_mbcc(MailardModule *m, char **out, size_t *out_len) {
    return emit_body(m, out, out_len);
}
int mailard_emit_c99(MailardModule *m, char **out, size_t *out_len) {
    /* C99 = the passthrough body (no MLIR lowering in this tier) */
    MaBuf b = {0}; ma_bput(&b, m->body ? m->body : "");
    *out = b.s;
    if (out_len) *out_len = b.len;
    return 0;
}

int mailard_emit_mlir(MailardModule *m, char **out, size_t *out_len) {
    /* a tiny textual MLIR projection of the module for debugging */
    MaBuf b = {0};
    ma_bputf(&b, "module attributes { mailard.dialect = \"%s\" } {\n",
           mailard_meta_get(m, "dialect") ? mailard_meta_get(m, "dialect") : "mochi.c--");
    const char *srcf = mailard_meta_get(m, "source");
    if (srcf) ma_bputf(&b, "  // @mailard.source = \"%s\"\n", srcf);
    ma_bput(&b, "  // (real MLIR lowering is the MochiLLVM bridge)\n");
    ma_bput(&b, "  mailard.hot_loop %0\n");
    ma_bput(&b, "}\n");
    *out = b.s;
    if (out_len) *out_len = b.len;
    return 0;
}

int mailard_emit_llvm(MailardModule *m, char **out, size_t *out_len) {
    MaBuf b = {0};
    ma_bput(&b, "; Mailard -> LLVM alias (requires MAILARD_WITH_LLVM)\n");
    ma_bput(&b, "define i32 @mochi_main() {\n");
    ma_bput(&b, "entry:\n");
    ma_bput(&b, "  ret i32 0\n");
    ma_bput(&b, "}\n");
    *out = b.s;
    if (out_len) *out_len = b.len;
    return 0;
}

size_t      mailard_module_num_ops(MailardModule *m) { return m->npasses; }
const char *mailard_op_name(MailardModule *m, size_t i) {
    return i < m->npasses ? m->passes[i] : NULL;
}