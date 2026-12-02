/*
 * emit_cstr.c — C string literal collection.
 *
 * Split out of the former monolithic emit_helpers.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_helpers_parts.h"

static void cstr_set(Emit *em, const char *name, const char *val) {
    for (int i = 0; i < em->cstr_n; i++) {
        if (strcmp(em->cstr_name[i], name) == 0) { em->cstr_val[i] = val; return; }
    }
    if (em->cstr_n >= 64) return;
    em->cstr_name[em->cstr_n] = name;
    em->cstr_val[em->cstr_n] = val;
    em->cstr_count[em->cstr_n] = 1;   /* a name the count pass missed: single set */
    em->cstr_n++;
}
/* count how many times each name is assigned (any value). A name is a
 * compile-time constant string ONLY if it is assigned exactly once — a
 * reassigned `var k = "a"; k = "b"` is NOT invariant, so it must not fold. */
static void cstr_bump(Emit *em, const char *name) {
    if (!name) return;
    for (int i = 0; i < em->cstr_n; i++) {
        if (strcmp(em->cstr_name[i], name) == 0) { em->cstr_count[i]++; return; }
    }
    if (em->cstr_n >= 64) return;
    em->cstr_name[em->cstr_n] = name;
    em->cstr_val[em->cstr_n] = NULL;
    em->cstr_count[em->cstr_n] = 1;
    em->cstr_n++;
}
void cstr_count_pass(Emit *em, CmcNode *n) {
    if (!n) return;
    if (n->kind == N_VAR) {
        for (int i = 0; i < n->nstmts; i++) {
            CmcNode *d = n->stmts[i];
            if (d && d->kind == N_ASSIGN && d->lhs && d->lhs->kind == N_IDENT)
                cstr_bump(em, d->lhs->name);
        }
    }
    if (n->kind == N_ASSIGN && n->lhs && n->lhs->kind == N_IDENT)
        cstr_bump(em, n->lhs->name);
    cstr_count_pass(em, n->obj); cstr_count_pass(em, n->prop);
    cstr_count_pass(em, n->lhs); cstr_count_pass(em, n->rhs); cstr_count_pass(em, n->third);
    cstr_count_pass(em, n->body); cstr_count_pass(em, n->init); cstr_count_pass(em, n->test);
    cstr_count_pass(em, n->update); cstr_count_pass(em, n->stmt);
    for (int i = 0; i < n->nargs; i++) cstr_count_pass(em, n->args[i]);
    for (int i = 0; i < n->nelems; i++) cstr_count_pass(em, n->elems[i]);
    for (int i = 0; i < n->nprops; i++) cstr_count_pass(em, n->props[i].value);
    for (int i = 0; i < n->nstmts; i++) cstr_count_pass(em, n->stmts[i]);
    for (int i = 0; i < n->nquasis; i++) cstr_count_pass(em, n->quasis[i]);
    for (int i = 0; i < n->nexprs; i++) cstr_count_pass(em, n->exprs[i]);
    for (int i = 0; i < n->nparams; i++) cstr_count_pass(em, n->params[i]);
}

const char *kfold(Emit *em, CmcNode *n) {
    if (!n) return NULL;
    switch (n->kind) {
        case N_STR:
            return n->str;
        case N_IDENT:
            for (int i = 0; i < em->cstr_n; i++)
                if (strcmp(em->cstr_name[i], n->name) == 0)
                    return (em->cstr_count[i] == 1) ? em->cstr_val[i] : NULL;
            return NULL;
        case N_BIN: {
            if (n->op != TK_PLUS) return NULL;
            const char *l = kfold(em, n->lhs);
            if (!l) return NULL;
            const char *r = kfold(em, n->rhs);
            if (!r) return NULL;
            size_t ln = strlen(l), rn = strlen(r);
            char *buf = (char *)cmc_arena_alloc(em->ctx->arena, ln + rn + 1);
            memcpy(buf, l, ln);
            memcpy(buf + ln, r, rn);
            buf[ln + rn] = 0;
            return buf;
        }
        case N_TEMPLATE: {
            /* only static quasis (no substitutions) fold */
            if (n->nexprs > 0) return NULL;
            size_t cap = 16, len = 0;
            char *buf = (char *)cmc_arena_alloc(em->ctx->arena, cap);
            for (int i = 0; i < n->nquasis; i++) {
                const char *q = n->quasis[i] ? n->quasis[i]->str : "";
                size_t ql = strlen(q);
                if (len + ql + 1 > cap) {
                    size_t nc = (len + ql + 1) * 2;
                    char *nb = (char *)cmc_arena_alloc(em->ctx->arena, nc);
                    memcpy(nb, buf, len);
                    buf = nb; cap = nc;
                }
                memcpy(buf + len, q, ql); len += ql;
            }
            buf[len] = 0;
            return buf;
        }
        default:
            return NULL;
    }
}

void collect_cstr(Emit *em, CmcNode *n) {
    if (!n) return;
    if (n->kind == N_VAR) {
        for (int i = 0; i < n->nstmts; i++) {
            CmcNode *d = n->stmts[i];
            if (!d || d->kind != N_ASSIGN || !d->lhs || d->lhs->kind != N_IDENT) continue;
            const char *v = kfold(em, d->rhs);
            if (v) cstr_set(em, d->lhs->name, v);
        }
    }
    if (n->kind == N_ASSIGN && n->lhs && n->lhs->kind == N_IDENT) {
        const char *v = kfold(em, n->rhs);
        if (v) cstr_set(em, n->lhs->name, v);
    }
    collect_cstr(em, n->obj); collect_cstr(em, n->prop);
    collect_cstr(em, n->lhs); collect_cstr(em, n->rhs); collect_cstr(em, n->third);
    collect_cstr(em, n->body); collect_cstr(em, n->init); collect_cstr(em, n->test);
    collect_cstr(em, n->update); collect_cstr(em, n->stmt);
    for (int i = 0; i < n->nargs; i++) collect_cstr(em, n->args[i]);
    for (int i = 0; i < n->nelems; i++) collect_cstr(em, n->elems[i]);
    for (int i = 0; i < n->nprops; i++) collect_cstr(em, n->props[i].value);
    for (int i = 0; i < n->nstmts; i++) collect_cstr(em, n->stmts[i]);
    for (int i = 0; i < n->nquasis; i++) collect_cstr(em, n->quasis[i]);
    for (int i = 0; i < n->nexprs; i++) collect_cstr(em, n->exprs[i]);
    for (int i = 0; i < n->nparams; i++) collect_cstr(em, n->params[i]);
}
