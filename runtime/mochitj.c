/*
 * mochitj.c — MochiTurboJ Tier 0/1 prototype engine (see mochitj.h).
 *
 * Tier 0: every call counts per function. Tier 1: after TJ_HOT_THRESHOLD
 * entries a function is declared hot and its entry is patched to a
 * trace-recording stub (symbolic "patch" — the real machine-stencil swap
 * is the stencils/ piece of the full MochiTurboJ repo; the contract here
 * is the same: swap the function pointer / record a trace, then escalate).
 *
 * The trace cache is the .mbc payload: markHot() before the run primes a
 * function straight into Tier 1, mimicking
 *   mochijsnative.compiler.loadMBC(...) + jit.applyCache(...).
 */
#include "mochitj.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define TJ_MAX_FUNCS   64
#define TJ_HOT_THRESHOLD 1000      /* entries before Tier 1            */
#define TJ_REOPT_THRESHOLD 100000  /* entries before Tier 2 (ReOPT)    */

typedef struct {
    char        name[64];
    long long   calls;
    MochiTjTier tier;
    int         primed;    /* 1 = forced hot via markHot/applyCache    */
} TjFunc;

static TjFunc   g_funcs[TJ_MAX_FUNCS];
static int      g_nfuncs = 0;
static int      g_on = 1;
static long long g_flushed = 0;

static TjFunc *find_or_add(const char *fn) {
    for (int i = 0; i < g_nfuncs; i++)
        if (strcmp(g_funcs[i].name, fn) == 0) return &g_funcs[i];
    if (g_nfuncs >= TJ_MAX_FUNCS) return NULL;
    TjFunc *f = &g_funcs[g_nfuncs++];
    strncpy(f->name, fn, sizeof f->name - 1);
    f->name[sizeof f->name - 1] = 0;
    f->calls = 0; f->tier = TJ_TIER0_INTERP; f->primed = 0;
    return f;
}

void mochi_tj_init(void)   { g_nfuncs = 0; g_on = 1; g_flushed = 0; }
void mochi_tj_shutdown(void){ g_nfuncs = 0; }
void mochi_tj_on(void)     { g_on = 1; }
void mochi_tj_off(void)    { g_on = 0; }
int  mochi_tj_active(void) { return g_on; }

void mochi_tj_flush(void) {
    for (int i = 0; i < g_nfuncs; i++) {
        g_funcs[i].calls = 0;
        if (!g_funcs[i].primed) g_funcs[i].tier = TJ_TIER0_INTERP;
    }
    g_flushed++;
}

/* jit.markHot(name): force a function into Tier 1 (profile-guided). */
void mochi_tj_mark_hot(const char *fn) {
    TjFunc *f = find_or_add(fn);
    if (!f) return;
    f->primed = 1;
    if (f->tier < TJ_TIER1_TRACE) f->tier = TJ_TIER1_TRACE;
}

MochiTjTier mochi_tj_tier_of(const char *fn) {
    for (int i = 0; i < g_nfuncs; i++)
        if (strcmp(g_funcs[i].name, fn) == 0) return g_funcs[i].tier;
    return TJ_TIER0_INTERP;
}

/* hot-loop hint from the AOT output: bump the loop's owner function. */
void mochi_tj_hot_loop(const char *fn) {
    TjFunc *f = find_or_add(fn);
    if (!f || !g_on) return;
    f->calls++;
    if (!f->primed && f->calls >= TJ_HOT_THRESHOLD && f->tier < TJ_TIER1_TRACE)
        f->tier = TJ_TIER1_TRACE;                 /* Tier 0 -> Tier 1  */
    else if (f->calls >= TJ_REOPT_THRESHOLD && f->tier < TJ_TIER2_REOPT)
        f->tier = TJ_TIER2_REOPT;                 /* Tier 1 -> Tier 2  */
}

void mochi_tj_call_enter(const char *fn) { mochi_tj_hot_loop(fn); }
void mochi_tj_call_exit(void)            { /* reserved: pop the trace  */ }

void mochi_tj_stats(MochiTjStats *s) {
    if (!s) return;
    memset(s, 0, sizeof *s);
    for (int i = 0; i < g_nfuncs; i++) {
        TjFunc *f = &g_funcs[i];
        s->total_calls += f->calls;
        if (f->tier == TJ_TIER0_INTERP) s->tier0++;
        else if (f->tier == TJ_TIER1_TRACE) s->tier1++;
        else s->tier2++;
        if (f->primed || f->tier >= TJ_TIER1_TRACE) s->hot_functions++;
    }
    s->flushed = g_flushed;
}