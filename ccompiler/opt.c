/* opt.c — BerryReOPT: the build-time optimizer for cmochicode.
 *
 * Runs once on the AST before the emitter, so every downstream pass (the dry
 * type passes, the emitter, the AOT bundler) sees folded code. It is a
 * BUILD-TIME pass: the cost is paid at compile time, never on the hot path,
 * which is exactly the tier-3 placement rule (no main-thread stall).
 *
 * What it does, and the guard that makes each of it sound:
 *   1. constant folding      — both operands are compile-time literals, so the
 *                              value cannot depend on runtime state. Numbers
 *                              are folded only when the JS result is exact in
 *                              C (no overflow, no Infinity/NaN), because
 *                              mochi_val prints those with the JS spellings.
 *   2. literal propagation   — `var x = 5; ... x + 1` becomes `5 + 1`, but only
 *                              inside one block, never through a nested
 *                              function (a closure reads a cell, not a value),
 *                              and never when x is reassigned in the function.
 *   3. constant condition     — `if (1) {...}` / `if (0) {...}` reduce to the
 *                              branch that JS always takes.
 *   4. dead code after return — a statement list ends at the first return,
 *                              throw, break or continue; nothing after it runs.
 *
 * Nothing here rewrites side-effecting order: folding a literal-only
 * expression, dropping unreachable text, and inlining a value that provably
 * cannot change are all semantics-preserving.
 */
#include "cmochi.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---------- compile-time constants ---------- */

typedef struct {
    int          kind;   /* N_NUM / N_STR / N_BOOL / N_NULL / N_UNDEF */
    double       num;
    int64_t      bigint;
    const char  *str;
    size_t       str_len;
    int          boolval;
} Cc;

static int cc_copy(const Cc *a, Cc *b) { *b = *a; return 1; }

/* A literal that carries a value we trust at compile time. Identifiers are
 * deliberately excluded: `undefined`/`Infinity`/`NaN` could be shadowed by a
 * user variable, and a folded constant must never start lying. */
static int is_cc(CmcNode *n, Cc *out) {
    if (!n) return 0;
    switch (n->kind) {
    case N_NUM:    out->kind = N_NUM;    out->num = n->num; return 1;
    case N_BIGINT: out->kind = N_BIGINT; out->bigint = n->bigint; return 1;
    case N_STR:    if (n->is_regex) return 0;   /* a /pattern/flags literal is a
                          boxed RegExp, NOT a string constant: folding it would
                          turn the receiver of .test/.match/.replace into a string
                          (opt_propagate rebuilds it with is_regex dropped). */
                       out->kind = N_STR;    out->str = n->str;
                       out->str_len = n->str_len; return 1;
    case N_BOOL:   out->kind = N_BOOL;   out->boolval = n->boolval; return 1;
    case N_NULL:   out->kind = N_NULL;   return 1;
    case N_UNDEF:  out->kind = N_UNDEF;  return 1;
    default: return 0;
    }
}

static CmcNode *mk_node(CmcArena *ar, CmcNodeKind k) {
    CmcNode *n = (CmcNode *)cmc_arena_alloc(ar, sizeof(CmcNode));
    memset(n, 0, sizeof(CmcNode));
    n->kind = k;
    return n;
}

/* Materialise a folded constant as a real AST literal. */
static CmcNode *cc_node(CmcArena *ar, const Cc *c) {
    CmcNode *n = mk_node(ar, (CmcNodeKind)c->kind);
    if (c->kind == N_NUM) n->num = c->num;
    else if (c->kind == N_BIGINT) n->bigint = c->bigint;
    else if (c->kind == N_STR) {
        const char *s = c->str ? c->str : "";
        size_t l = c->str_len ? c->str_len : strlen(s);
        n->str = cmc_arena_strndup(ar, s, l);
        n->str_len = l;
    } else if (c->kind == N_BOOL) n->boolval = c->boolval;
    return n;
}

/* ---------- the fold itself ---------- */

static int js_kind(const Cc *c) {
    switch (c->kind) {
    case N_NUM: case N_BIGINT: return 0;   /* number */
    case N_STR:  return 1;
    case N_BOOL: return 2;
    case N_NULL: return 3;
    case N_UNDEF: return 4;
    default: return 5;
    }
}

/* === never coerces across two of these. */
static int cc_eq(const Cc *a, const Cc *b) {
    if (js_kind(a) != js_kind(b)) return 0;
    switch (a->kind) {
    case N_NUM:    return a->num == b->num;
    case N_BIGINT: return a->bigint == b->bigint;
    case N_BOOL:   return a->boolval == b->boolval;
    case N_STR:    return a->str && b->str && !strcmp(a->str, b->str);
    default:       return 1;
    }
}

static int cc_loose_eq(const Cc *a, const Cc *b) {
    int ka = js_kind(a), kb = js_kind(b);
    if (ka != kb)
        return (ka == 3 && kb == 4) || (ka == 4 && kb == 3);  /* null == undefined */
    return cc_eq(a, b);
}

static const char *cc_typeof(const Cc *c) {
    if (c->kind == N_BIGINT) return "bigint";
    switch (js_kind(c)) {
    case 0: return "number";
    case 1: return "string";
    case 2: return "boolean";
    case 3: return "object";      /* JS: typeof null === "object" */
    case 4: return "undefined";
    default: return "unknown";
    }
}

static int is_intval(double d) {
    return d >= -9223372036854775807.0 && d <= 9223372036854775807.0 &&
           d == (double)(long long)d;
}

/* True for the operators fold_bin handles as comparisons. Arithmetic
 * (TK_PLUS/MINUS/STAR/...) must NOT enter the comparison block below —
 * doing so swallowed them with an `else return 0` and arithmetic never
 * folded (a = 2 + 3 stayed 2 + 3). */
static int is_cmp_op(int op) {
    return op == TK_EQEQEQ || op == TK_EQEQ || op == TK_NEEQ || op == TK_NE ||
           op == TK_LT || op == TK_LE || op == TK_GT || op == TK_GE;
}

/* JS ToBoolean of a compile-time constant. Returns 0 when the truthiness
 * cannot be decided at compile time (never: every literal kind decides it).
 * NaN and 0 are falsy; "" is falsy; null/undefined are falsy. */
static int cc_truthy(const Cc *c, int *out) {
    switch (c->kind) {
    case N_BOOL:   *out = c->boolval; return 1;
    case N_NUM:    *out = !(c->num == 0.0 || c->num != c->num); return 1;
    case N_BIGINT: *out = c->bigint != 0; return 1;
    case N_STR:    *out = (c->str_len ? c->str_len : strlen(c->str)) > 0; return 1;
    case N_NULL:
    case N_UNDEF:  *out = 0; return 1;
    default: return 0;
    }
}

/* Binary operator. Returns 1 when the result was folded into *out, 0 when the
 * JS result would need NaN / Infinity / a non-exact value. Those stay in the
 * emitted code and keep the runtime's JS spellings. */
static int fold_bin(const Cc *a, const Cc *b, int op, CmcArena *ar, Cc *out) {
    int ka = js_kind(a), kb = js_kind(b);
    /* BigInt semantics differ from Number in every operator (BigInt + BigInt
     * is a BigInt, BigInt + Number throws, `1n === 1` is false while `1n == 1`
     * is true), and `Cc::num` is not set for a bigint, so folding on it would
     * read garbage. Only `??` is safe (a bigint is never nullish). */
    /* BigInt semantics differ from Number in every operator (BigInt + BigInt
     * is a BigInt, BigInt + Number throws, `1n === 1` is false while `1n == 1`
     * is true), and `Cc::num` is not set for a bigint, so folding on it would
     * read garbage. Only `??` is safe (a bigint is never nullish).
     * Both-operands-bigint arithmetic IS foldable: the result is again a
     * bigint, and for values that fit int64 native C wrapping matches node's
     * mod-2^64 semantics (division truncates, mod keeps sign). */
    if (a->kind == N_BIGINT && b->kind == N_BIGINT) {
        if (op == TK_PLUS || op == TK_MINUS || op == TK_STAR) {
            /* __int128 keeps the intermediate exact so we can fold values
             * that overflow int64 without triggering UB in the fold. */
            __int128 ra = (__int128)a->bigint;
            __int128 rb = (__int128)b->bigint;
            __int128 r = op == TK_PLUS ? ra + rb : (op == TK_MINUS ? ra - rb : ra * rb);
            out->kind = N_BIGINT; out->bigint = (long long)r; return 1;
        }
        if (op == TK_SLASH) { if (b->bigint == 0) return 0; /* 1n/0n throws */ out->kind = N_BIGINT; out->bigint = a->bigint / b->bigint; return 1; }
        if (op == TK_PERCENT) { if (b->bigint == 0) return 0; out->kind = N_BIGINT; out->bigint = a->bigint % b->bigint; return 1; }
        return 0;
    }
    if ((a->kind == N_BIGINT || b->kind == N_BIGINT) && op != TK_NULLISH) return 0;
    if (op == TK_PLUS && ka == 1 && kb == 1) {
        const char *sa = a->str ? a->str : "", *sb = b->str ? b->str : "";
        size_t la = a->str_len ? a->str_len : strlen(sa);
        size_t lb = b->str_len ? b->str_len : strlen(sb);
        char *buf = (char *)cmc_arena_alloc(ar, la + lb + 1);
        memcpy(buf, sa, la);
        memcpy(buf + la, sb, lb);
        buf[la + lb] = 0;
        out->kind = N_STR; out->str = buf; out->str_len = la + lb;
        return 1;
    }
    if (op == TK_PLUS && ((ka == 1) != (kb == 1))) return 0;  /* needs String()/Number() */
    if (ka == kb && ka <= 1 && is_cmp_op(op)) {              /* number or string */
        int r = 0;
        if (ka == 0) {
            if (op == TK_EQEQEQ) r = cc_eq(a, b);
            else if (op == TK_EQEQ) r = cc_loose_eq(a, b);
            else if (op == TK_NEEQ) r = !cc_eq(a, b);
            else if (op == TK_NE) r = !cc_loose_eq(a, b);
            else if (op == TK_LT) r = a->num < b->num;
            else if (op == TK_LE) r = a->num <= b->num;
            else if (op == TK_GT) r = a->num > b->num;
            else if (op == TK_GE) r = a->num >= b->num;
            else return 0;
        } else {
            const char *x = a->str ? a->str : "", *y = b->str ? b->str : "";
            if (op == TK_EQEQEQ) r = !strcmp(x, y);
            else if (op == TK_EQEQ) r = cc_loose_eq(a, b);
            else if (op == TK_NEEQ) r = strcmp(x, y) != 0;
            else if (op == TK_NE) r = !cc_loose_eq(a, b);
            else if (op == TK_LT) r = strcmp(x, y) < 0;
            else if (op == TK_LE) r = strcmp(x, y) <= 0;
            else if (op == TK_GT) r = strcmp(x, y) > 0;
            else if (op == TK_GE) r = strcmp(x, y) >= 0;
            else return 0;
        }
        out->kind = N_BOOL; out->boolval = r;
        return 1;
    }
    if (ka == 2 && kb == 2) {
        if (op == TK_EQEQEQ || op == TK_EQEQ) { out->kind = N_BOOL; out->boolval = a->boolval == b->boolval; return 1; }
        if (op == TK_NEEQ || op == TK_NE) { out->kind = N_BOOL; out->boolval = a->boolval != b->boolval; return 1; }
    }
    if (op == TK_NULLISH) return (ka == 3 || ka == 4) ? cc_copy(b, out) : cc_copy(a, out);
    if (ka != 0 || kb != 0) return 0;                        /* arithmetic: numbers only */
    double x = a->num, y = b->num, r = 0;
    int exact = 0;
    switch (op) {
    case TK_PLUS:  r = x + y; exact = is_intval(r); break;
    case TK_MINUS: r = x - y; exact = is_intval(r); break;
    case TK_STAR:  r = x * y; exact = is_intval(r); break;
    case TK_SLASH:
        if (y == 0.0) return 0;
        r = x / y; exact = is_intval(r) && r != 0.0; break;
    case TK_PERCENT:
        if (y == 0.0) return 0;
        r = fmod(x, y); exact = is_intval(r); break;
    case TK_STARSTAR:
        if (!is_intval(y) || (long long)y > 40 || (long long)y < 0) return 0;
        long long e = (long long)y;
        r = 1.0;
        for (long long i = 0; i < e; i++) r *= x;
        exact = is_intval(r);
        break;
    default: return 0;
    }
    if (!exact) return 0;
    if (r == 0.0 && signbit(r)) return 0;   /* -0.0: folding would lose the sign */
    out->kind = N_NUM; out->num = r;
    return 1;
}

/* ---------- traversal ---------- */

static CmcNode *opt_expr(CmcNode *n);
static CmcNode *opt_stmt(CmcNode *n);

/* Unary: `typeof` on a literal, `-`/`+` on a number, `!` on anything literal. */
static int fold_unary(const Cc *a, int op, CmcArena *ar, Cc *out) {
    if (op == TK_TYPEOF) {
        const char *s = cc_typeof(a);
        out->kind = N_STR;
        out->str = cmc_arena_strndup(ar, s, strlen(s));
        out->str_len = strlen(s);
        return 1;
    }
    if (op == TK_NOT) {
        int tv;
        if (cc_truthy(a, &tv)) { out->kind = N_BOOL; out->boolval = !tv; return 1; }
        return 0;
    }
    if (op == TK_PLUS || op == TK_MINUS) {
        if (js_kind(a) != 0) return 0;
        out->kind = N_NUM;
        out->num = op == TK_PLUS ? a->num : -a->num;
        return 1;
    }
    return 0;
}

/* The arena the current pass allocates into; set by cmc_optimize(). */
static CmcArena *g_ar = NULL;

/* Expression rewrite. Returns the replacement node, or the input unchanged. */
static CmcNode *opt_expr(CmcNode *n) {
    if (!n) return n;
    CmcArena *ar = g_ar;
    switch (n->kind) {
    case N_BIN: {
        Cc a, b, out;
        n->lhs = opt_expr(n->lhs);
        n->rhs = opt_expr(n->rhs);
        if (is_cc(n->lhs, &a) && is_cc(n->rhs, &b) && fold_bin(&a, &b, n->op, ar, &out))
            return cc_node(ar, &out);
        return n;
    }
    case N_UNARY: {
        Cc a, out;
        n->lhs = opt_expr(n->lhs);
        if (is_cc(n->lhs, &a) && fold_unary(&a, n->op, ar, &out))
            return cc_node(ar, &out);
        return n;
    }
    case N_COND: {
        Cc a;
        n->lhs = opt_expr(n->lhs);
        n->rhs = opt_expr(n->rhs);
        n->third = opt_expr(n->third);
        int tv;
        if (is_cc(n->lhs, &a) && cc_truthy(&a, &tv))
            return tv ? n->rhs : n->third;
        return n;
    }
    case N_CALL:
        n->obj = opt_expr(n->obj);
        for (int i = 0; i < n->nargs; i++) n->args[i] = opt_expr(n->args[i]);
        return n;
    case N_MEMBER:
        n->obj = opt_expr(n->obj);
        n->prop = opt_expr(n->prop);
        return n;
    case N_ASSIGN:
        n->lhs = opt_expr(n->lhs);
        n->rhs = opt_expr(n->rhs);
        return n;
    case N_UPDATE:
        n->lhs = opt_expr(n->lhs);
        return n;
    case N_ARR:
        for (int i = 0; i < n->nelems; i++) n->elems[i] = opt_expr(n->elems[i]);
        return n;
    case N_TEMPLATE:
        for (int i = 0; i < n->nexprs; i++) n->exprs[i] = opt_expr(n->exprs[i]);
        return n;
    case N_OBJ:
        for (int i = 0; i < n->nprops; i++) n->props[i].value = opt_expr(n->props[i].value);
        return n;
    case N_NULLISH:
    case N_QMARKDOT:
        n->lhs = opt_expr(n->lhs);
        n->rhs = opt_expr(n->rhs);
        n->third = opt_expr(n->third);
        return n;
    default: return n;
    }
}

/* ---------- statements ---------- */

/* A statement that runs to the end of its block: nothing after it executes. */
static int is_terminator(CmcNode *n) {
    return n && (n->kind == N_RETURN || n->kind == N_THROW ||
                 n->kind == N_BREAK || n->kind == N_CONTINUE);
}

/* ---------- literal propagation ---------- */

/* A variable provably holding a compile-time constant at this point of the
 * straight-line flow of a block. */
typedef struct {
    const char *name;
    Cc         val;
} Lit;

/* Does the expression evaluate a call anywhere? Calls are the one thing we
 * cannot see through: substituting into their arguments is safe (arguments
 * evaluate before the call), but the values of every tracked variable are
 * unknowable afterwards. */
static int contains_call(CmcNode *n) {
    if (!n) return 0;
    switch (n->kind) {
    case N_CALL: return 1;
    case N_BIN: case N_ASSIGN: case N_NULLISH: case N_QMARKDOT:
        return contains_call(n->lhs) || contains_call(n->rhs) || contains_call(n->third);
    case N_UNARY:
    case N_MEMBER:
        return contains_call(n->lhs) || contains_call(n->prop);
    case N_COND:
        return contains_call(n->lhs) || contains_call(n->rhs) || contains_call(n->third);
    case N_ARR:
        for (int i = 0; i < n->nelems; i++) if (contains_call(n->elems[i])) return 1;
        return 0;
    case N_TEMPLATE:
        for (int i = 0; i < n->nexprs; i++) if (contains_call(n->exprs[i])) return 1;
        return 0;
    default: return 0;
    }
}

/* After this statement runs, every tracked literal is unknowable: a nested
 * block, loop, function, class or try can observe or reassign a block-local
 * through a side channel, so we conservatively forget them all. */
static int stmt_kills_lits(CmcNode *s) {
    if (!s) return 0;
    switch (s->kind) {
    case N_BLOCK: case N_FUNC: case N_ARROW: case N_CLASS:
    case N_IF: case N_WHILE: case N_DOWHILE: case N_FOR: case N_FOROF:
    case N_FORIN: case N_SWITCH: case N_TRY:
    case N_DESTRUCT_OBJ: case N_DESTRUCT_ARR:
        return 1;
    case N_EXPRSTMT: return contains_call(s->lhs);
        /* `outer: for (...)` / `label: { ... }` is a WRAPPER: its side effect (the
         * loop, the block) lives in s->stmt, so matching on the wrapper alone reads
         * as "harmless" and a `var n = 0` before a labelled loop would survive into
         * the statement AFTER the loop — printing a literal 0 for a variable the
         * loop increments. Recurse so any labelled control flow kills the track. */
        case N_LABELED: return stmt_kills_lits(s->stmt);
        default: return 0;
        }
    }

/* Substitute known literals into reads. An assignment's left-hand side is a
 * store, so it is never rewritten; `x++` reads AND writes x, so it is left
 * alone here (prop_block forgets x instead). Closures are never entered: a
 * nested function reads a cell, not a value. */
static CmcNode *opt_propagate(CmcNode *n, const Lit *lits, int nl) {
    if (!n || !nl) return n;
    switch (n->kind) {
    case N_IDENT:
        if (n->name)
            for (int i = 0; i < nl; i++)
                if (!strcmp(lits[i].name, n->name)) return cc_node(g_ar, &lits[i].val);
        return n;
    case N_BIN:
        n->lhs = opt_propagate(n->lhs, lits, nl);
        n->rhs = opt_propagate(n->rhs, lits, nl);
        return n;
    case N_UNARY:
        n->lhs = opt_propagate(n->lhs, lits, nl);
        return n;
    case N_CALL:
        n->obj = opt_propagate(n->obj, lits, nl);
        for (int i = 0; i < n->nargs; i++) n->args[i] = opt_propagate(n->args[i], lits, nl);
        return n;
    case N_MEMBER:
        n->obj = opt_propagate(n->obj, lits, nl);
        n->prop = opt_propagate(n->prop, lits, nl);
        return n;
    case N_ASSIGN:
        n->rhs = opt_propagate(n->rhs, lits, nl);   /* lhs is a store */
        return n;
    case N_ARR:
        for (int i = 0; i < n->nelems; i++) n->elems[i] = opt_propagate(n->elems[i], lits, nl);
        return n;
    case N_TEMPLATE:
        for (int i = 0; i < n->nexprs; i++) n->exprs[i] = opt_propagate(n->exprs[i], lits, nl);
        return n;
    case N_COND:
        n->lhs = opt_propagate(n->lhs, lits, nl);
        n->rhs = opt_propagate(n->rhs, lits, nl);
        n->third = opt_propagate(n->third, lits, nl);
        return n;
    default: return n;
    }
}

/* Record `name -> rhs` when rhs is a known constant; forget name when it is
 * not. `name` points into the AST (arena-owned), so it outlives this pass. */
static void set_lit(Lit **lits, int *nl, int *ncap, const char *name, CmcNode *rhs) {
    if (!name) return;
    Cc c;
    if (!is_cc(rhs, &c)) {                       /* value unknown: forget */
        for (int i = 0; i < *nl; i++)
            if (!strcmp((*lits)[i].name, name)) {
                (*lits)[i] = (*lits)[*nl - 1];
                (*nl)--;
                return;
            }
        return;
    }
    for (int i = 0; i < *nl; i++)
        if (!strcmp((*lits)[i].name, name)) { (*lits)[i].val = c; return; }
    if (*nl == *ncap) {
        *ncap = *ncap ? *ncap * 2 : 8;
        *lits = (Lit *)realloc(*lits, sizeof(Lit) * (*ncap));
    }
    (*lits)[*nl].name = name;
    (*lits)[*nl].val = c;
    (*nl)++;
}

static void remove_lit(Lit *lits, int *nl, const char *name) {
    if (!name) return;
    for (int i = 0; i < *nl; i++)
        if (!strcmp(lits[i].name, name)) {
            lits[i] = lits[*nl - 1];
            (*nl)--;
            return;
        }
}

/* Literal propagation over a straight-line statement list. `var x = <lit>` and
 * `x = <lit>` record x; a later read of x substitutes the literal and is
 * re-folded. A reassignment of x updates (or forgets) it; a call, loop, nested
 * function or other side-effecting statement forgets every tracked value. */
static void prop_block(CmcNode **stmts, int n) {
    if (!stmts || n < 2) return;
    Lit *lits = NULL;
    int nl = 0, ncap = 0;

    for (int i = 0; i < n; i++) {
        CmcNode *s = stmts[i];
        if (!s) continue;

        switch (s->kind) {
        case N_VAR:
            for (int j = 0; j < s->nstmts; j++) {
                CmcNode *d = s->stmts[j];
                if (!d || !d->rhs) continue;
                d->rhs = opt_expr(opt_propagate(d->rhs, lits, nl));
                set_lit(&lits, &nl, &ncap, d->lhs ? d->lhs->name : NULL, d->rhs);
            }
            break;

        case N_EXPRSTMT:
            if (s->lhs && s->lhs->kind == N_ASSIGN && s->lhs->lhs &&
                s->lhs->lhs->kind == N_IDENT) {
                CmcNode *a = s->lhs;
                a->rhs = opt_expr(opt_propagate(a->rhs, lits, nl));
                set_lit(&lits, &nl, &ncap, a->lhs->name, a->rhs);
                if (contains_call(a->rhs)) nl = 0;   /* the call may clobber all */
                break;
            }
            s->lhs = opt_expr(opt_propagate(s->lhs, lits, nl));
            if (stmt_kills_lits(s)) nl = 0;
            break;

        case N_UPDATE:
            if (s->lhs && s->lhs->kind == N_IDENT) remove_lit(lits, &nl, s->lhs->name);
            break;

        case N_RETURN:
        case N_THROW:
            if (s->lhs) s->lhs = opt_expr(opt_propagate(s->lhs, lits, nl));
            break;

        default:
            if (stmt_kills_lits(s)) nl = 0;
            break;
        }
    }

    free(lits);
}

/* Rewritten statement list: expressions folded, dead tails dropped. */
static CmcNode **opt_stmts(CmcNode **stmts, int n, int *out_n) {
    if (!stmts || n < 1) { *out_n = 0; return stmts; }
    /* The AST lives in an arena; the new list is arena-allocated too, so the
     * original array is left for the arena to reclaim — never free() it. */
    CmcNode **out = (CmcNode **)cmc_arena_alloc(g_ar, sizeof(CmcNode *) * n);
    int k = 0, dead = 0;
    for (int i = 0; i < n; i++) {
        CmcNode *s = stmts[i];
        if (dead || !s) { *out_n = k; return out; }   /* dead tail dropped */
        dead = is_terminator(s);
        out[k++] = opt_stmt(s);
    }
    *out_n = k;
    return out;
}

/* Statement rewrite. Returns NULL when the statement can be dropped. */
static CmcNode *opt_stmt(CmcNode *n) {
    if (!n) return NULL;
    switch (n->kind) {
    case N_BLOCK: {
        int nn = 0;
        CmcNode **s = opt_stmts(n->stmts, n->nstmts, &nn);
        if (s != n->stmts) n->stmts = s;   /* arena owns both; no free */
        n->nstmts = nn;
        prop_block(n->stmts, n->nstmts);
        return n;
    }
    case N_FUNC:
    case N_ARROW:
        if (n->body) n->body = opt_stmt(n->body);
        return n;
    case N_IF:
        n->test = opt_expr(n->test);
        if (n->cons) n->cons = opt_stmt(n->cons);
        if (n->alt) n->alt = opt_stmt(n->alt);
        {
            Cc a;
            int tv;
            if (is_cc(n->test, &a) && cc_truthy(&a, &tv)) {
                CmcNode *keep = tv ? n->cons : n->alt;
                return keep ? opt_stmt(keep) : NULL;   /* JS always takes one side */
            }
        }
        return n;
    case N_WHILE:
    case N_DOWHILE:
        n->test = opt_expr(n->test);
        n->stmt = opt_stmt(n->stmt);
        return n;
    case N_FOR:
        if (n->init) n->init = opt_expr(n->init);
        if (n->test) n->test = opt_expr(n->test);
        if (n->update) n->update = opt_expr(n->update);
        n->stmt = opt_stmt(n->stmt);
        return n;
    case N_FOROF:
    case N_FORIN:
        if (n->left) n->left = opt_expr(n->left);
        if (n->obj) n->obj = opt_expr(n->obj);
        n->stmt = opt_stmt(n->stmt);
        return n;
    case N_SWITCH:
        n->test = opt_expr(n->test);
        for (int i = 0; i < n->ncases; i++) n->cases[i] = opt_stmt(n->cases[i]);
        return n;
    case N_TRY:
        if (n->stmt) n->stmt = opt_stmt(n->stmt);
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
    /* Fold each statement, compact away any that folded to nothing (an
     * `if (0) {...}` branch), then run literal propagation over the whole
     * straight-line program (prop_block skips NULLs). */
    int k = 0;
    for (int i = 0; i < program->nstmts; i++) {
        CmcNode *s = opt_stmt(program->stmts[i]);
        if (s) program->stmts[k++] = s;
    }
    program->nstmts = k;
    prop_block(program->stmts, program->nstmts);
    g_ar = NULL;
}
