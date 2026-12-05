/*
 * emit_stmt_prepass.c — pre-passes: uninitialised-var resolution, int64 accumulators, volatile.
 *
 * Split out of the former monolithic emit_stmt.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_stmt_parts.h"

/* emit_stmt.c — statement emitters (var/if/for/forin/forof/switch/block).
 * Part of the stage-4 C99 emitter. */
#include "emit_internal.h"

void uninit_record(Emit *em, const char *name) {
    if (!name) return;
    for (int i = 0; i < em->u_n; i++)
        if (strcmp(em->u_names[i], name) == 0) return;
    if (em->u_n < 128) { em->u_names[em->u_n] = name; em->u_types[em->u_n] = CT_UNKNOWN; em->u_n++; }
}

CmcType uninit_type(Emit *em, const char *name) {
    for (int i = 0; i < em->u_n; i++)
        if (strcmp(em->u_names[i], name) == 0) return em->u_types[i];
    return CT_UNKNOWN;
}

void uninit_set(Emit *em, const char *name, CmcType t) {
    for (int i = 0; i < em->u_n; i++)
        if (strcmp(em->u_names[i], name) == 0 && em->u_types[i] == CT_UNKNOWN) em->u_types[i] = t;
}

void uninit_collect(Emit *em, CmcNode *s) {
    if (!s) return;
    switch (s->kind) {
        case N_VAR:
            for (int i = 0; i < s->nstmts; i++) {
                CmcNode *dcl = s->stmts[i];
                if (dcl->lhs && dcl->lhs->kind == N_IDENT &&
                    (dcl->rhs == NULL || dcl->rhs->kind == N_NULL || dcl->rhs->kind == N_UNDEF))
                    uninit_record(em, dcl->lhs->name);
            }
            break;
        case N_IF:  uninit_collect(em, s->cons); uninit_collect(em, s->alt); break;
        case N_WHILE: case N_DOWHILE: uninit_collect(em, s->stmt); break;
        case N_FOR: uninit_collect(em, s->init); uninit_collect(em, s->stmt); break;
        case N_FOROF: uninit_collect(em, s->stmt); break;
        case N_BLOCK: for (int i = 0; i < s->nstmts; i++) uninit_collect(em, s->stmts[i]); break;
        case N_SWITCH: for (int i = 0; i < s->ncases; i++) uninit_collect(em, s->cases[i]); break;
        default: break;
    }
}

void uninit_resolve(Emit *em, CmcNode *s) {
    if (!s) return;
    if (s->kind == N_EXPRSTMT && s->lhs && s->lhs->kind == N_ASSIGN &&
        s->lhs->lhs && s->lhs->lhs->kind == N_IDENT && s->lhs->rhs &&
        /* a conditional assign (??=, &&=, ||=) does NOT guarantee the variable
         * gets a new value, so it must not refine a null/undefined-initialised
         * variable into a numeric type — the nullish-ness has to survive. */
        s->lhs->op != TK_NULLISHEQ && s->lhs->op != TK_ANDEQ && s->lhs->op != TK_OREQ) {
        /* `a = b = 3`: a chained assignment types EVERY target on the chain, so
         * walking it keeps b from staying CT_UNKNOWN (which prints garbage). */
        CmcNode *asg = s->lhs;
        while (asg && asg->kind == N_ASSIGN && asg->lhs && asg->lhs->kind == N_IDENT &&
               asg->rhs && asg->op != TK_NULLISHEQ && asg->op != TK_ANDEQ && asg->op != TK_OREQ) {
            uninit_set(em, asg->lhs->name, cmc_type_of(em->ctx, &em->env, asg->rhs));
            asg = asg->rhs;
        }
    }
    switch (s->kind) {
        case N_IF:  uninit_resolve(em, s->cons); uninit_resolve(em, s->alt); break;
        case N_WHILE: case N_DOWHILE: uninit_resolve(em, s->stmt); break;
        case N_FOR: uninit_resolve(em, s->init); uninit_resolve(em, s->test); uninit_resolve(em, s->update); uninit_resolve(em, s->stmt); break;
        case N_FOROF: uninit_resolve(em, s->stmt); break;
        case N_BLOCK: for (int i = 0; i < s->nstmts; i++) uninit_resolve(em, s->stmts[i]); break;
        case N_SWITCH: for (int i = 0; i < s->ncases; i++) uninit_resolve(em, s->cases[i]); break;
        default: break;
    }
}

/* ---- int accumulator promotion (JS number overflow safety) ----
 * `let sum = 0; for (...) sum += i` overflows a 32-bit int (JS numbers are
 * exact to 2^53). Any local declared from an int literal that is later used
 * as `+=`/`-=`/`*=`/`++`/`--` LHS is promoted to int64_t so sums like
 * 1e6*1e6/2 = 5e11 stay exact instead of wrapping to 1783293664. */
static const char *g_acc64[512];
static int g_acc64_n = 0;
int is_acc64(const char *name) {
    if (!name) return 0;
    for (int i = 0; i < g_acc64_n; i++) if (strcmp(g_acc64[i], name) == 0) return 1;
    return 0;
}
static void acc64_add(const char *name) {
    if (!name || is_acc64(name)) return;
    if (g_acc64_n < 512) g_acc64[g_acc64_n++] = name;
}
static void collect_acc64(CmcNode *s) {
    if (!s) return;
    if (s->kind == N_EXPRSTMT && s->lhs) { collect_acc64(s->lhs); return; }
    if (s->kind == N_ASSIGN && s->lhs && s->lhs->kind == N_IDENT &&
        (s->op == TK_PLUSEQ || s->op == TK_MINUSEQ || s->op == TK_STAREQ))
        acc64_add(s->lhs->name);
    if (s->kind == N_UPDATE && s->lhs && s->lhs->kind == N_IDENT) acc64_add(s->lhs->name);
    switch (s->kind) {
        case N_IF: collect_acc64(s->cons); collect_acc64(s->alt); break;
        case N_WHILE: case N_DOWHILE: collect_acc64(s->stmt); break;
        case N_FOR: collect_acc64(s->init); collect_acc64(s->test); collect_acc64(s->update); collect_acc64(s->stmt); break;
        case N_FOROF: collect_acc64(s->stmt); break;
        case N_BLOCK: for (int i = 0; i < s->nstmts; i++) collect_acc64(s->stmts[i]); break;
        case N_SWITCH: for (int i = 0; i < s->ncases; i++) collect_acc64(s->cases[i]); break;
        default: break;
    }
}
void uninit_prepass(Emit *em, CmcNode *block) {
    em->u_n = 0;
    g_acc64_n = 0;
    collect_acc64(block);
    uninit_collect(em, block);
    uninit_resolve(em, block);
}

/* ---------------------- statements ---------------------- */

/* names assigned (or updated) inside any try/catch subtree of this function.
 * Per C rules, an automatic object modified between setjmp and longjmp has an
 * indeterminate value afterwards unless it is volatile — so these locals must
 * live in memory, not in a register, or the catch branch reads a stale value. */
static void vol_collect_assign(CmcNode *n, const char **names, int *cnt) {
    if (!n) return;
    switch (n->kind) {
        case N_ASSIGN:
            if (n->lhs && n->lhs->kind == N_IDENT) {
                for (int i = 0; i < *cnt; i++) if (strcmp(names[i], n->lhs->name) == 0) break;
                if (*cnt < 64) {
                    int dup = 0; for (int i = 0; i < *cnt; i++) if (strcmp(names[i], n->lhs->name) == 0) dup = 1;
                    if (!dup) names[(*cnt)++] = n->lhs->name;
                }
            }
            vol_collect_assign(n->lhs, names, cnt);
            vol_collect_assign(n->rhs, names, cnt);
            return;
        case N_UPDATE:
            if (n->lhs && n->lhs->kind == N_IDENT && *cnt < 64) {
                int dup = 0; for (int i = 0; i < *cnt; i++) if (strcmp(names[i], n->lhs->name) == 0) dup = 1;
                if (!dup) names[(*cnt)++] = n->lhs->name;
            }
            return;
        case N_BLOCK: for (int i = 0; i < n->nstmts; i++) vol_collect_assign(n->stmts[i], names, cnt); return;
        case N_IF:  vol_collect_assign(n->test, names, cnt); vol_collect_assign(n->cons, names, cnt); vol_collect_assign(n->alt, names, cnt); return;
        case N_WHILE: case N_DOWHILE: case N_FOROF:
            vol_collect_assign(n->test, names, cnt); vol_collect_assign(n->stmt, names, cnt); return;
        case N_FOR:
            vol_collect_assign(n->init, names, cnt); vol_collect_assign(n->test, names, cnt);
            vol_collect_assign(n->update, names, cnt); vol_collect_assign(n->stmt, names, cnt); return;
        case N_VAR: for (int i = 0; i < n->nstmts; i++) vol_collect_assign(n->stmts[i], names, cnt); return;
        case N_EXPRSTMT: vol_collect_assign(n->lhs, names, cnt); return;
        case N_RETURN: vol_collect_assign(n->lhs, names, cnt); return;
        case N_CALL:
            if (n->obj) vol_collect_assign(n->obj, names, cnt);
            for (int i = 0; i < n->nargs; i++) vol_collect_assign(n->args[i], names, cnt);
            return;
        case N_MEMBER: vol_collect_assign(n->obj, names, cnt); return;
        case N_TRY:  vol_collect_assign(n->stmt, names, cnt); vol_collect_assign(n->alt, names, cnt); return;
        case N_FUNC: case N_CLASS: case N_ARROW: return;  /* separate function, own frame */
        default: return;
    }
}
void vol_pass(Emit *em, CmcNode *block) {
    em->vol_n = 0;
    vol_collect_assign(block, em->vol_names, &em->vol_n);
}
static int is_vol(Emit *em, const char *name) {
    for (int i = 0; i < em->vol_n; i++) if (strcmp(em->vol_names[i], name) == 0) return 1;
    return 0;
}
/* the declaration type text for a volatile local (NULL = not volatile) */
char *vol_decl_type(Emit *em, const char *name, CmcType t, const char *sname) {
    if (!name || !is_vol(em, name)) return NULL;
    if (t == CT_STR) { char *r = malloc(32); strcpy(r, "const char * volatile"); return r; }
    if (t == CT_ARR) { char *r = malloc(32); strcpy(r, "mochi_array * volatile"); return r; }
    if (t == CT_OBJ || t == CT_NULL || t == CT_UNDEF) {
        Buf b; b_init(&b);
        if (t == CT_OBJ && sname) b_putf(&b, "struct %s * volatile", sname); else b_put(&b, "void * volatile");
        return b.s;
    }
    Buf b; b_init(&b);
    b_putf(&b, "volatile %s", cmc_type_name(t));
    return b.s;
}

/* ---------- destructuring ----------
 * `let [a, , b] = xs`, `let {a, b = 2} = o`, `[a, b] = xs` (assignment)
 * all go through here. Array patterns keep the element INDEX so a hole
 * consumes a position, `...r` collects the remainder, `x = def` applies a
 * default, and a nested pattern recurses. Object patterns read the static
 * shape field; a key the shape does not have is `undefined`, not 0 — JS
 * prints `undefined` for it. */