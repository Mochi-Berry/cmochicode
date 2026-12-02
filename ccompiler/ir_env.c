/*
 * ir_env.c — the environment / scope chain.
 *
 * Split out of the former monolithic ir.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "cmochi.h"
#include "ir_parts.h"

/*
 * ir.c — stage 3 of the cmochicode pipeline: typed Micro-IR.
 *  3a: type inference over the AST (with a scoped symbol table)
 *  3b: escape analysis (which heap values leave their function)
 *
 * The IR is a lightweight annotation layer: cmc_type_of() and the escape
 * query feed the C99 emitter. Feature lowering (arrow functions, ?., ??,
 * destructuring, template folding) happens here and in the emitter so the
 * output is pure C99.
 */
#include "cmochi.h"

/* ------------------------- symbol table ------------------------- */
void cmc_env_init(CmcEnv *env, CmcArena *arena) {
    env->stack = NULL;
    cmc_env_push(env, arena);
}

void cmc_env_push(CmcEnv *env, CmcArena *arena) {
    CmcScopeNode *s = (CmcScopeNode *)cmc_arena_alloc(arena, sizeof(CmcScopeNode));
    s->scope.syms = NULL; s->scope.n = 0; s->scope.cap = 0;
    s->up = env->stack;
    env->stack = s;
}

void cmc_env_pop(CmcEnv *env) {
    if (env->stack && env->stack->up) env->stack = env->stack->up;
}

CmcSym *cmc_env_decl(CmcEnv *env, const char *name, CmcType type, CmcSymKind kind) {
    CmcScope *s = &env->stack->scope;
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 8;
        CmcSym *ns = (CmcSym *)realloc(s->syms, sizeof(CmcSym) * s->cap);
        s->syms = ns;
    }
    CmcSym *sym = &s->syms[s->n++];
    memset(sym, 0, sizeof(*sym));
    sym->name = name;
    sym->cname = name;
    sym->type = type;
    sym->kind = kind;
    return sym;
}

CmcSym *cmc_env_lookup(CmcEnv *env, const char *name) {
    for (CmcScopeNode *s = env->stack; s; s = s->up) {
        /* the LATEST declaration in a scope wins: an earlier pre-pass may have
         * recorded a name with a coarser type, and returning that stale symbol
         * makes the emitter pick the wrong C type (e.g. a double printed with
         * %s). */
        for (int i = s->scope.n - 1; i >= 0; i--) {
            if (strcmp(s->scope.syms[i].name, name) == 0) return &s->scope.syms[i];
        }
    }
    return NULL;
}

const char *cmc_cname(CmcEnv *env, const char *name) {
    CmcSym *s = cmc_env_lookup(env, name);
    return s ? s->cname : name;
}

/* ------------------------- type helpers ------------------------- */