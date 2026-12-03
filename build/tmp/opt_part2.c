/* ---------- statements ---------- */

/* A statement that runs to the end of its block: nothing after it executes. */
static int is_terminator(CmcNode *n) {
    return n && (n->kind == N_RETURN || n->kind == N_THROW ||
                 n->kind == N_BREAK || n->kind == N_CONTINUE);
}

/* Does this statement contain anything that could reassign a variable?
 * Blocks, loops, functions and classes are treated as opaque — conservatively,
 * so a literal is never propagated past a value it cannot prove stayed put. */
static int might_assign(CmcNode *n) {
    if (!n) return 0;
    switch (n->kind) {
    case N_BLOCK: case N_FUNC: case N_ARROW: case N_CLASS:
    case N_IF: case N_WHILE: case N_DOWHILE: case N_FOR: case N_FOROF:
    case N_FORIN: case N_SWITCH: case N_TRY: case N_VAR:
    case N_DESTRUCT_OBJ: case N_DESTRUCT_ARR:
        return 1;
    default: return 0;
    }
}

/* Propagate `name -> literal` into one expression, returning the replacement.
 * An assignment's left-hand side is a store, so it is never rewritten. */
static CmcNode *opt_propagate(CmcNode *n, CmcNode **lit, const char **litn, int nl) {
    if (!n || !nl) return n;
    switch (n->kind) {
    case N_IDENT:
        if (n->name)
            for (int i = 0; i < nl; i++)
                if (!strcmp(litn[i], n->name)) return lit[i];
        return n;
    case N_BIN:
        n->lhs = opt_propagate(n->lhs, lit, litn, nl);
        n->rhs = opt_propagate(n->rhs, lit, litn, nl);
        return n;
    case N_UNARY:
    case N_UPDATE:
        n->lhs = opt_propagate(n->lhs, lit, litn, nl);
        return n;
    case N_CALL:
        n->obj = opt_propagate(n->obj, lit, litn, nl);
        for (int i = 0; i < n->nargs; i++) n->args[i] = opt_propagate(n->args[i], lit, litn, nl);
        return n;
    case N_MEMBER:
        n->obj = opt_propagate(n->obj, lit, litn, nl);
        n->prop = opt_propagate(n->prop, lit, litn, nl);
        return n;
    case N_ASSIGN:
        n->rhs = opt_propagate(n->rhs, lit, litn, nl);
        return n;
    case N_ARR:
        for (int i = 0; i < n->nelems; i++) n->elems[i] = opt_propagate(n->elems[i], lit, litn, nl);
        return n;
    case N_TEMPLATE:
        for (int i = 0; i < n->nexprs; i++) n->exprs[i] = opt_propagate(n->exprs[i], lit, litn, nl);
        return n;
    case N_COND:
        n->lhs = opt_propagate(n->lhs, lit, litn, nl);
        n->rhs = opt_propagate(n->rhs, lit, litn, nl);
        n->third = opt_propagate(n->third, lit, litn, nl);
        return n;
    default: return n;
    }
}

/* Literal propagation over the simple statements at the head of a block. */
static void prop_block(CmcNode *blk) {
    if (!blk || blk->kind != N_BLOCK || blk->nstmts < 2) return;
    CmcNode **lit = NULL;
    const char **litn = NULL;
    int nl = 0, ncap = 0;
    for (int i = 0; i < blk->nstmts; i++) {
        CmcNode *s = blk->stmts[i];
        if (might_assign(s)) break;                   /* opaque: stop propagating */
        if (s->kind == N_VAR) {
            for (int j = 0; j < s->nstmts; j++) {
                CmcNode *d = s->stmts[j];
                if (!d->lhs || d->lhs->kind != N_IDENT) continue;
                Cc c;
                if (!is_cc(d->rhs, &c)) continue;
                if (ncap == nl) {
                    ncap = ncap ? ncap * 2 : 8;
                    lit = (CmcNode **)realloc(lit, sizeof(CmcNode *) * ncap);
                    litn = (const char **)realloc(litn, sizeof(const char *) * ncap);
                }
                lit[nl] = cc_node(g_ar, &c);
                litn[nl] = d->lhs->name;
                nl++;
            }
            continue;
        }
        if (nl) opt_propagate(s, lit, litn, nl);
    }
    free(lit);
    free(litn);
}

/* Rewritten statement list: expressions folded, dead tails dropped. */
static CmcNode **opt_stmts(CmcNode **stmts, int n) {
    if (!stmts || n < 1) return stmts;
    CmcNode **out = (CmcNode **)malloc(sizeof(CmcNode *) * n);
    int k = 0, dead = 0;
    for (int i = 0; i < n; i++) {
        CmcNode *s = stmts[i];
        if (dead || !s) { free(out); return stmts; }
        dead = is_terminator(s);
        out[k++] = opt_stmt(s);
    }
    if (k < n) {
        CmcNode **trim = (CmcNode **)malloc(sizeof(CmcNode *) * k);
        memcpy(trim, out, sizeof(CmcNode *) * k);
        free(out);
        return trim;
    }
    return out;
}

/* Statement rewrite. Returns NULL when the statement can be dropped. */
static CmcNode *opt_stmt(CmcNode *n) {
    if (!n) return NULL;
    switch (n->kind) {
    case N_BLOCK: {
        CmcNode **s = opt_stmts(n->stmts, n->nstmts);
        if (s != n->stmts) { free(n->stmts); n->stmts = s; }
        prop_block(n);
        return n;
    }
    case N_FUNC:
    case N_ARROW:
        if (n->body) n->body = opt_stmt(n->body);
        return n;
    case N_IF:
        n->lhs = opt_expr(n->lhs);
        if (n->cons) n->cons = opt_stmt(n->cons);
        if (n->alt) n->alt = opt_stmt(n->alt);
        {
            Cc a;
            if (is_cc(n->lhs, &a) && js_kind(&a) == 2) {
                CmcNode *keep = a.boolval ? n->cons : n->alt;
                return keep ? opt_stmt(keep) : NULL;   /* JS always takes one side */
            }
        }
        return n;
    case N_WHILE:
    case N_DOWHILE:
        n->lhs = opt_expr(n->lhs);
        n->rhs = opt_stmt(n->rhs);
        return n;
    case N_FOR:
        if (n->lhs) n->lhs = opt_expr(n->lhs);
        if (n->rhs) n->rhs = opt_expr(n->rhs);
        if (n->third) n->third = opt_expr(n->third);
        n->stmt = opt_stmt(n->stmt);
        return n;
    case N_FOROF:
    case N_FORIN:
        n->obj = opt_expr(n->obj);
        n->stmt = opt_stmt(n->stmt);
        return n;
    case N_SWITCH:
        n->obj = opt_expr(n->obj);
        for (int i = 0; i < n->ncases; i++) n->cases[i] = opt_stmt(n->cases[i]);
        return n;
    case N_TRY:
        if (n->cons) n->cons = opt_stmt(n->cons);
        if (n->alt) n->alt = opt_stmt(n->alt);
        return n;
    case N_VAR: {
        for (int j = 0; j < n->nstmts; j++)
            if (n->stmts[j] && n->stmts[j]->rhs) n->stmts[j]->rhs = opt_expr(n->stmts[j]->rhs);
        return n;
    }
    case N_RETURN:
    case N_EXPRSTMT:
    case N_THROW:
        if (n->lhs) n->lhs = opt_expr(n->lhs);
        return n;
    case N_CLASS:
        for (int j = 0; j < n->nprops; j++) {
            if (n->props[j].value) n->props[j].value = opt_stmt(n->props[j].value);
        }
        return n;
    case N_DESTRUCT_OBJ:
    case N_DESTRUCT_ARR:
    case N_BREAK:
    case N_CONTINUE:
        return n;
    default:
        if (n->lhs) n->lhs = opt_expr(n->lhs);
        return n;
    }
}

/* ---------- entry point ---------- */

void cmc_optimize(CmcCtx *ctx, CmcNode *program) {
    if (!ctx || !program) return;
    g_ar = ctx->arena;
    for (int i = 0; i < program->nstmts; i++)
        program->stmts[i] = opt_stmt(program->stmts[i]);
    g_ar = NULL;
}
