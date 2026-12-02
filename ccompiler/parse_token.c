/*
 * parse_token.c — token helpers and operator precedence.
 *
 * Split out of the former monolithic parse.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "cmochi.h"
#include "parse_parts.h"

/*
 * parse.c — Pratt/recursive-descent parser for cmochicode.
 * Produces AST nodes allocated in the bump arena.
 */
#include "cmochi.h"


CmcNode *new_node(Parser *p, CmcNodeKind k) {
    CmcNode *n = (CmcNode *)cmc_arena_alloc(p->arena, sizeof(CmcNode));
    n->kind = k;
    n->line = p->cur.line;
    n->col = p->cur.col;
    return n;
}
void next(Parser *p) { p->cur = cmc_lex_next(&p->lx); }
int check(Parser *p, CmcTokKind k) { return p->cur.kind == k; }
int accept(Parser *p, CmcTokKind k) { if (check(p, k)) { next(p); return 1; } return 0; }
void expect(Parser *p, CmcTokKind k) {
    if (!accept(p, k)) {
        fprintf(stderr, "cmochi:%d:%d: expected token %d, got %d\n", p->cur.line, p->cur.col, k, p->cur.kind);
        p->err = 1;
    }
}

const char *ident_name(Parser *p) {
    if (p->cur.kind != TK_IDENT) { expect(p, TK_IDENT); return ""; }
    const char *s = cmc_arena_strndup(p->arena, p->cur.text.ptr, p->cur.text.len);
    next(p);
    return s;
}

void p_cstr_set(Parser *p, const char *name, const char *val) {
    for (int i = 0; i < p->cs_n; i++)
        if (strcmp(p->cs_name[i], name) == 0) { p->cs_val[i] = val; return; }
    if (p->cs_n >= 64) return;
    p->cs_name[p->cs_n] = name;
    p->cs_val[p->cs_n] = val;
    p->cs_n++;
}

/* fold an expression to a compile-time constant string, or NULL */
const char *p_fold_str(Parser *p, CmcNode *n) {
    if (!n) return NULL;
    if (n->kind == N_STR) return n->str;
    if (n->kind == N_IDENT) {
        for (int i = 0; i < p->cs_n; i++)
            if (strcmp(p->cs_name[i], n->name) == 0) return p->cs_val[i];
        return NULL;
    }
    if (n->kind == N_BIN && n->op == TK_PLUS) {
        const char *l = p_fold_str(p, n->lhs);
        if (!l) return NULL;
        const char *r = p_fold_str(p, n->rhs);
        if (!r) return NULL;
        size_t ln = strlen(l), rn = strlen(r);
        char *buf = (char *)cmc_arena_alloc(p->arena, ln + rn + 1);
        memcpy(buf, l, ln);
        memcpy(buf + ln, r, rn);
        buf[ln + rn] = 0;
        return buf;
    }
    return NULL;
}

/* ------- expression forward decls ------- */
CmcNode *parse_expr(Parser *p, int min_prec);
CmcNode *parse_stmt(Parser *p);
CmcNode *parse_template(Parser *p, const char *raw, size_t len);
CmcNode *parse_block(Parser *p);
CmcNode *parse_binding_target(Parser *p);

int prec_of(CmcTokKind k) {
    switch (k) {
        case TK_EQ: case TK_PLUSEQ: case TK_MINUSEQ: case TK_STAREQ:
        case TK_SLASHEQ: case TK_PERCENTEQ: case TK_STARSTAREQ:
        case TK_ANDEQ: case TK_OREQ: case TK_XOREQ: case TK_SHLEQ:
        case TK_SHREQ: case TK_SHRUEQ:
        case TK_ANDANDEQ: case TK_OROREQ: case TK_NULLISHEQ: return 1;
        case TK_QMARK: return 2;
        case TK_NULLISH: return 3;
        case TK_OROR: return 4;
        case TK_ANDAND: return 5;
        case TK_OR: return 6;
        case TK_XOR: return 7;
        case TK_AND: return 8;
        case TK_EQEQ: case TK_EQEQEQ: case TK_NE: case TK_NEEQ: return 9;
        case TK_LT: case TK_LE: case TK_GT: case TK_GE: case TK_IN: case TK_INSTANCEOF: return 10;
        case TK_SHL: case TK_SHR: case TK_SHRU: return 11;
        case TK_PLUS: case TK_MINUS: return 12;
        case TK_STAR: case TK_SLASH: case TK_PERCENT: return 13;
        case TK_STARSTAR: return 14;
        default: return -1;
    }
}

int right_assoc(CmcTokKind k) { return k == TK_STARSTAR || k == TK_EQ || prec_of(k) == 1; }

int is_assign_op(CmcTokKind k) {
    return k == TK_EQ || k == TK_PLUSEQ || k == TK_MINUSEQ || k == TK_STAREQ ||
           k == TK_SLASHEQ || k == TK_PERCENTEQ || k == TK_STARSTAREQ ||
           k == TK_ANDEQ || k == TK_OREQ || k == TK_XOREQ || k == TK_SHLEQ ||
           k == TK_SHREQ || k == TK_SHRUEQ ||
           k == TK_ANDANDEQ || k == TK_OROREQ || k == TK_NULLISHEQ;
}

/* ------- primary / postfix ------- */