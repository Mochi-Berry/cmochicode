/*
 * parse_decl.c — declarations: binding targets, var/let/const.
 *
 * Split out of the former monolithic parse.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "cmochi.h"
#include "parse_parts.h"

CmcNode *parse_binding_target(Parser *p) {
    if (check(p, TK_IDENT)) {
        CmcNode *n = new_node(p, N_IDENT);
        n->name = ident_name(p);
        return n;
    }
    if (check(p, TK_LBRACKET)) {
        next(p);
        CmcNode *n = new_node(p, N_DESTRUCT_ARR);
        int cap = 4, cnt = 0;
        CmcNode **elems = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap);
        while (!check(p, TK_RBRACKET)) {
            int rest = 0;
            if (check(p, TK_DOTDOTDOT)) { next(p); rest = 1; }
            if (check(p, TK_COMMA)) {
                /* hole `[a,,b]`: keep the index */
                next(p);
                if (cnt == cap) { cap *= 2; CmcNode **np = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap); memcpy(np, elems, cnt * sizeof(CmcNode *)); elems = np; }
                elems[cnt++] = NULL;
                continue;
            }
            CmcNode *el = parse_binding_target(p);
            if (rest) el->is_spread = 1;
            if (accept(p, TK_EQ)) { CmcNode *def = new_node(p, N_ASSIGN); def->lhs = el; def->rhs = parse_expr(p, 2); el = def; }
            if (cnt == cap) { cap *= 2; CmcNode **np = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap); memcpy(np, elems, cnt * sizeof(CmcNode *)); elems = np; }
            elems[cnt++] = el;
            if (!accept(p, TK_COMMA)) break;
        }
        expect(p, TK_RBRACKET);
        n->elems = elems; n->nelems = cnt;
        return n;
    }
    if (check(p, TK_LBRACE)) {
        next(p);
        CmcNode *n = new_node(p, N_DESTRUCT_OBJ);
        int cap = 4, cnt = 0;
        CmcNode **keys = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap);
        CmcNode **vals = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap);
        while (!check(p, TK_RBRACE)) {
            if (check(p, TK_DOTDOTDOT)) { next(p); }
            const char *key = NULL;
            if (check(p, TK_IDENT) || check(p, TK_STR)) {
                key = cmc_arena_strndup(p->arena, p->cur.text.ptr, p->cur.text.len);
                next(p);
            }
            CmcNode *val = NULL;
            if (accept(p, TK_COLON)) val = parse_binding_target(p);
            else { val = new_node(p, N_IDENT); val->name = key; }
            if (accept(p, TK_EQ)) { CmcNode *def = new_node(p, N_ASSIGN); def->lhs = val; def->rhs = parse_expr(p, 2); val = def; }
            if (cnt == cap) { cap *= 2; CmcNode **nk = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap); memcpy(nk, keys, cnt * sizeof(CmcNode *)); keys = nk; CmcNode **nv = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap); memcpy(nv, vals, cnt * sizeof(CmcNode *)); vals = nv; }
            keys[cnt] = new_node(p, N_STR); keys[cnt]->str = key ? key : "?";
            vals[cnt] = val;
            cnt++;
            if (!accept(p, TK_COMMA)) break;
        }
        expect(p, TK_RBRACE);
        n->dpat_keys = keys; n->dpat_vals = vals; n->ndpat = cnt;
        return n;
    }
    fprintf(stderr, "cmochi:%d:%d: expected binding target\n", p->cur.line, p->cur.col);
    p->err = 1;
    next(p);
    CmcNode *n = new_node(p, N_IDENT); n->name = "_";
    return n;
}

/* ------- statements ------- */
CmcNode *parse_var_decl(Parser *p, CmcNodeKind kind) {
    next(p); /* var/let/const */
    CmcNode *n = new_node(p, N_VAR);
    int cap = 4, cnt = 0;
    CmcNode **decls = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap);
    for (;;) {
        CmcNode *id = parse_binding_target(p);
        CmcNode *init = NULL;
        if (accept(p, TK_EQ)) init = parse_expr(p, 2);
        CmcNode *d = new_node(p, N_ASSIGN);
        d->lhs = id; d->rhs = init; d->op = kind; /* reuse op to carry var kind */
        if (id && id->kind == N_IDENT && init) {
            const char *sv = p_fold_str(p, init);
            if (sv) p_cstr_set(p, id->name, sv);
        }
        if (cnt == cap) { cap *= 2; CmcNode **np = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap); memcpy(np, decls, cnt * sizeof(CmcNode *)); decls = np; }
        decls[cnt++] = d;
        if (!accept(p, TK_COMMA)) break;
    }
    n->stmts = decls; n->nstmts = cnt;
    return n;
}
