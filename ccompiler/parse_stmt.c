/*
 * parse_stmt.c — statements: blocks, for, dispatch, program entry.
 *
 * Split out of the former monolithic parse.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "cmochi.h"
#include "parse_parts.h"

CmcNode *parse_block(Parser *p) {
    expect(p, TK_LBRACE);
    CmcNode *n = new_node(p, N_BLOCK);
    int cap = 8, cnt = 0;
    CmcNode **stmts = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap);
    while (!check(p, TK_RBRACE) && !check(p, TK_EOF)) {
        CmcNode *st = parse_stmt(p);
        if (cnt == cap) { cap *= 2; CmcNode **np = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap); memcpy(np, stmts, cnt * sizeof(CmcNode *)); stmts = np; }
        stmts[cnt++] = st;
    }
    expect(p, TK_RBRACE);
    n->stmts = stmts; n->nstmts = cnt;
    return n;
}

static CmcNode *parse_for(Parser *p) {
    next(p); /* for */
    CmcNode *n = new_node(p, N_FOR);
    expect(p, TK_LPAREN);
    if (check(p, TK_VAR) || check(p, TK_LET) || check(p, TK_CONST)) {
        n->init = parse_var_decl(p, p->cur.kind);
    } else if (!check(p, TK_SEMI)) {
        n->init = parse_expr(p, 2);
        accept(p, TK_SEMI);
    }
    /* detect for-of: `for (var x of arr)` */
    if (check(p, TK_OF)) {
        next(p);
        n->kind = N_FOROF;
        n->left = n->init->stmts[0]->lhs;
        n->test = parse_expr(p, 2);
        expect(p, TK_RPAREN);
        n->stmt = parse_stmt(p);
        return n;
    }
    /* detect for-in: `for (var k in obj)` */
    if (check(p, TK_IN)) {
        next(p);
        n->kind = N_FORIN;
        n->left = n->init->stmts[0]->lhs;
        n->test = parse_expr(p, 2);
        expect(p, TK_RPAREN);
        n->stmt = parse_stmt(p);
        return n;
    }
    if (accept(p, TK_SEMI)) {
        if (!check(p, TK_SEMI)) n->test = parse_expr(p, 2);
        expect(p, TK_SEMI);
        if (!check(p, TK_RPAREN)) {
            CmcNode *upd = parse_expr(p, 2);
            if (check(p, TK_COMMA)) {
                /* `for (...; ...; i++, j--)`: the comma operator is legal here */
                int cap = 4, cnt = 0;
                CmcNode **items = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap);
                items[cnt++] = upd;
                while (accept(p, TK_COMMA))
                    items[cnt++] = parse_expr(p, 2);
                CmcNode *seq = new_node(p, N_SEQ);
                seq->stmts = items; seq->nstmts = cnt;
                upd = seq;
            }
            n->update = upd;
        }
    }
    expect(p, TK_RPAREN);
    n->stmt = parse_stmt(p);
    return n;
}

CmcNode *parse_stmt(Parser *p) {
    CmcTokKind k = p->cur.kind;
    switch (k) {
        case TK_VAR: case TK_LET: case TK_CONST: {
            CmcNode *n = parse_var_decl(p, k);
            accept(p, TK_SEMI);
            return n;
        }
        case TK_FUNCTION: {
            next(p);
            CmcNode *n = new_node(p, N_FUNC);
            n->fname = ident_name(p);
            expect(p, TK_LPAREN);
            int cap = 4, cnt = 0;
            CmcNode **params = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap);
            while (!check(p, TK_RPAREN)) {
                int rest = 0;
                if (check(p, TK_DOTDOTDOT)) { next(p); rest = 1; }
                CmcNode *param = parse_binding_target(p);
                if (rest) param->is_rest = 1;
                if (accept(p, TK_EQ)) { CmcNode *def = new_node(p, N_ASSIGN); def->lhs = param; def->rhs = parse_expr(p, 2); param = def; }
                if (cnt == cap) { cap *= 2; CmcNode **np = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap); memcpy(np, params, cnt * sizeof(CmcNode *)); params = np; }
                params[cnt++] = param;
                if (!accept(p, TK_COMMA)) break;
            }
            expect(p, TK_RPAREN);
            n->params = params; n->nparams = cnt;
            n->body = parse_block(p);
            return n;
        }
        case TK_CLASS: {
            /* class Name [extends Base] { ctor/methods } -> N_CLASS with CmcProp[] */
            next(p);
            CmcNode *n = new_node(p, N_CLASS);
            n->fname = ident_name(p);
            if (accept(p, TK_EXTENDS)) n->obj = parse_primary(p); /* base class name */
            CmcProp *props = (CmcProp *)cmc_arena_alloc(p->arena, sizeof(CmcProp) * 4);
            int cap = 4, cnt = 0;
            expect(p, TK_LBRACE);
            while (!check(p, TK_RBRACE) && !check(p, TK_EOF)) {
                if (check(p, TK_SEMI) || check(p, TK_DOTDOTDOT)) { next(p); continue; }
                const char *mname = ident_name(p);
                CmcNode *fn = new_node(p, N_ARROW);
                fn->is_expr_body = 0;
                fn->fname = mname;
                expect(p, TK_LPAREN);
                int pcap = 4, pcnt = 0;
                CmcNode **params = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * pcap);
                while (!check(p, TK_RPAREN)) {
                    CmcNode *par = parse_binding_target(p);
                    if (accept(p, TK_EQ)) { CmcNode *d = new_node(p, N_ASSIGN); d->lhs = par; d->rhs = parse_expr(p, 2); par = d; }
                    if (pcnt == pcap) { pcap *= 2; CmcNode **np = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * pcap); memcpy(np, params, pcnt * sizeof(CmcNode *)); params = np; }
                    params[pcnt++] = par;
                    if (!accept(p, TK_COMMA)) break;
                }
                expect(p, TK_RPAREN);
                fn->params = params; fn->nparams = pcnt;
                fn->body = parse_block(p);
                if (cnt == cap) { cap *= 2; CmcProp *np = (CmcProp *)cmc_arena_alloc(p->arena, sizeof(CmcProp) * cap); memcpy(np, props, cnt * sizeof(CmcProp)); props = np; }
                props[cnt].key = mname;
                props[cnt].value = fn;
                props[cnt].spread = 0;
                props[cnt].computed = 0;
                cnt++;
                if (!accept(p, TK_SEMI)) ;
            }
            expect(p, TK_RBRACE);
            n->props = props; n->nprops = cnt;
            return n;
        }
        case TK_IF: {
            next(p);
            expect(p, TK_LPAREN);
            CmcNode *n = new_node(p, N_IF);
            n->test = parse_expr(p, 2);
            expect(p, TK_RPAREN);
            n->cons = parse_stmt(p);
            if (accept(p, TK_ELSE)) n->alt = parse_stmt(p);
            return n;
        }
        case TK_WHILE: {
            next(p);
            expect(p, TK_LPAREN);
            CmcNode *n = new_node(p, N_WHILE);
            n->test = parse_expr(p, 2);
            expect(p, TK_RPAREN);
            n->stmt = parse_stmt(p);
            return n;
        }
        case TK_DO: {
            next(p);
            CmcNode *n = new_node(p, N_DOWHILE);
            n->stmt = parse_stmt(p);
            expect(p, TK_WHILE);
            expect(p, TK_LPAREN);
            n->test = parse_expr(p, 2);
            expect(p, TK_RPAREN);
            accept(p, TK_SEMI);
            return n;
        }
        case TK_FOR: return parse_for(p);
        case TK_RETURN: {
            next(p);
            CmcNode *n = new_node(p, N_RETURN);
            if (!check(p, TK_SEMI) && !check(p, TK_RBRACE) && !check(p, TK_EOF)) n->lhs = parse_expr(p, 2);
            accept(p, TK_SEMI);
            return n;
        }
        case TK_BREAK: { next(p); accept(p, TK_SEMI); return new_node(p, N_BREAK); }
        case TK_CONTINUE: { next(p); accept(p, TK_SEMI); return new_node(p, N_CONTINUE); }
        case TK_THROW: {
            next(p);
            CmcNode *n = new_node(p, N_THROW);
            n->lhs = parse_expr(p, 2);
            accept(p, TK_SEMI);
            return n;
        }
        case TK_TRY: {
            next(p);
            CmcNode *n = new_node(p, N_TRY);
            n->stmt = parse_block(p);
            if (accept(p, TK_CATCH)) {
                if (accept(p, TK_LPAREN)) { /* bind error ident */
                    if (check(p, TK_IDENT)) { n->third = new_node(p, N_IDENT); n->third->name = ident_name(p); }
                    expect(p, TK_RPAREN);
                }
                n->alt = parse_block(p);
            }
            if (accept(p, TK_FINALLY)) n->cons = parse_block(p);
            return n;
        }
        case TK_SWITCH: {
            next(p);
            expect(p, TK_LPAREN);
            CmcNode *n = new_node(p, N_SWITCH);
            n->test = parse_expr(p, 2);
            expect(p, TK_RPAREN);
            expect(p, TK_LBRACE);
            int cap = 4, cnt = 0;
            CmcNode **cases = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap);
            CmcNode **tests = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap);
            while (!check(p, TK_RBRACE) && !check(p, TK_EOF)) {
                CmcNode *c = new_node(p, N_BLOCK);
                int ccap = 4, ccnt = 0;
                CmcNode **cstmts = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * ccap);
                if (accept(p, TK_CASE)) {
                    tests[cnt] = parse_expr(p, 2);
                    expect(p, TK_COLON);
                } else if (accept(p, TK_DEFAULT)) {
                    tests[cnt] = NULL;
                    expect(p, TK_COLON);
                } else break;
                while (!check(p, TK_CASE) && !check(p, TK_DEFAULT) && !check(p, TK_RBRACE) && !check(p, TK_EOF)) {
                    CmcNode *st = parse_stmt(p);
                    if (ccnt == ccap) { ccap *= 2; CmcNode **np = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * ccap); memcpy(np, cstmts, ccnt * sizeof(CmcNode *)); cstmts = np; }
                    cstmts[ccnt++] = st;
                }
                c->stmts = cstmts; c->nstmts = ccnt;
                if (cnt == cap) { cap *= 2; CmcNode **nc = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap); memcpy(nc, cases, cnt * sizeof(CmcNode *)); cases = nc; CmcNode **nt = (CmcNode **)cmc_arena_alloc(p->arena, sizeof(CmcNode *) * cap); memcpy(nt, tests, cnt * sizeof(CmcNode *)); tests = nt; }
                cases[cnt] = c; cnt++;
            }
            expect(p, TK_RBRACE);
            n->cases = cases; n->case_tests = tests; n->ncases = cnt;
            return n;
        }
        case TK_LBRACE: return parse_block(p);
        case TK_SEMI: { next(p); CmcNode *n = new_node(p, N_BLOCK); n->nstmts = 0; return n; }
        default: {
            CmcNode *e = parse_expr(p, 1);   /* allow assignment at statement level */
            accept(p, TK_SEMI);
            CmcNode *n = new_node(p, N_EXPRSTMT);
            n->lhs = e;
            return n;
        }
    }
}

CmcNode *cmc_parse(CmcCtx *ctx, const char *src, size_t len) {
    Parser p;
    memset(&p, 0, sizeof p);
    cmc_lex_init(&p.lx, src, len, ctx->arena);
    p.arena = ctx->arena;
    p.err = 0;
    next(&p);
    CmcNode *prog = new_node(&p, N_PROGRAM);
    int cap = 8, cnt = 0;
    CmcNode **stmts = (CmcNode **)cmc_arena_alloc(ctx->arena, sizeof(CmcNode *) * cap);
    while (!check(&p, TK_EOF)) {
        CmcNode *st = parse_stmt(&p);
        if (cnt == cap) { cap *= 2; CmcNode **np = (CmcNode **)cmc_arena_alloc(ctx->arena, sizeof(CmcNode *) * cap); memcpy(np, stmts, cnt * sizeof(CmcNode *)); stmts = np; }
        stmts[cnt++] = st;
    }
    prog->stmts = stmts; prog->nstmts = cnt;
    if (p.err) ctx->err_count++;
    return prog;
}
