/* mochitj.c — MochiTurboJ tiered engine: Tier 0 (count) -> Tier 1 (trace)
 * -> Tier 2 (ReOPT). See mochitj.h.
 *
 * Tier 0 counts the calls per function. Once a function passes the hot
 * threshold its Tier 1 trace is sealed: the guards (call shape) are locked
 * and every later call is checked against them — a match is a stencil hit,
 * a mismatch falls back to Tier 0.
 *
 * The sealed traces can be written to a `.mbc` trace cache and loaded
 * again, so the next run starts hot instead of paying the warm-up. This
 * is the `mochijsnative.compiler.loadMBC(...)` + `jit.applyCache(...)`
 * contract from the MochiTurboJ design, implemented for the AOT output.
 */
#include "mochitj.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define TJ_MAX_FUNCS   64
/* Thresholds count *events*: a function call, or a loop sample (the AOT
 * samples every 1024 iterations, so 100 samples ~ 100k iterations). */
#define TJ_HOT_THRESHOLD 100       /* events before Tier 1              */
#define TJ_REOPT_THRESHOLD 1000    /* events before Tier 2 (ReOPT)      */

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
static char     g_cache_path[512] = "";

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
    mochi_tj_trace_seal(fn);
}

MochiTjTier mochi_tj_tier_of(const char *fn) {
    for (int i = 0; i < g_nfuncs; i++)
        if (strcmp(g_funcs[i].name, fn) == 0) return g_funcs[i].tier;
    return TJ_TIER0_INTERP;
}

/* the tier escalation itself (shared by every entry point) */
static void tier_bump(TjFunc *f, const char *fn) {
    if (!f->primed && f->calls >= TJ_HOT_THRESHOLD && f->tier < TJ_TIER1_TRACE) {
        f->tier = TJ_TIER1_TRACE;                 /* Tier 0 -> Tier 1  */
        mochi_tj_trace_seal(fn);                  /* lock the guards    */
    } else if (f->calls >= TJ_REOPT_THRESHOLD && f->tier < TJ_TIER2_REOPT) {
        f->tier = TJ_TIER2_REOPT;                 /* Tier 1 -> Tier 2  */
    }
}

/* The AOT reports how many iterations a loop just ran (its trip count, taken
 * from the loop variable after the loop closes — zero per-iteration cost).
 * The count is a *hint*, not a promise: `break`/`continue`/non-unit steps
 * undercount, which is conservative. count < 0 means "unknown". */
void mochi_tj_hot_loop_n(const char *fn, long long count) {
    TjFunc *f = find_or_add(fn);
    if (!f || !g_on) return;
    long long c = count > 0 ? count : 1;
    f->calls += c;
    mochi_tj_trace_count(fn, c);
    tier_bump(f, fn);
}

/* hot-loop hint from the AOT output: bump the loop's owner function. */
void mochi_tj_hot_loop(const char *fn) {
    TjFunc *f = find_or_add(fn);
    if (!f || !g_on) return;
    f->calls++;
    mochi_tj_trace_op(fn, TJ_OP_LOOP);
    mochi_tj_trace_record(fn, -1);   /* a loop sample is a stencil event */
    tier_bump(f, fn);
}

/* Shape-aware entry: the arity becomes a Tier 1 guard. */
void mochi_tj_call_enter_n(const char *fn, int argc) {
    TjFunc *f = find_or_add(fn);
    if (!f || !g_on) return;
    f->calls++;
    mochi_tj_trace_record(fn, argc);
    tier_bump(f, fn);
}

void mochi_tj_call_enter(const char *fn) { mochi_tj_call_enter_n(fn, -1); }
void mochi_tj_call_exit(void)            { /* reserved: pop the trace  */ }

/* ---- .mbc trace cache ---- */

void mochi_tj_cache_attach(const char *path) {
    if (!path) return;
    strncpy(g_cache_path, path, sizeof g_cache_path - 1);
    g_cache_path[sizeof g_cache_path - 1] = 0;
    if (!mochi_tj_cache_load(g_cache_path)) return;
    /* the cached traces are sealed: prime those functions into Tier 1 so the
     * run starts hot instead of paying the Tier 0 warm-up again */
    for (int i = 0; i < mochi_tj_trace_n(); i++) {
        MochiTjTrace *t = mochi_tj_trace_at(i);
        if (!t || !t->sealed) continue;
        TjFunc *f = find_or_add(t->name);
        if (!f) continue;
        f->primed = 1;
        if (f->tier < TJ_TIER1_TRACE) f->tier = TJ_TIER1_TRACE;
    }
}

int mochi_tj_cache_flush(void) {
    if (!g_cache_path[0]) return 0;
    return mochi_tj_cache_save(g_cache_path);
}

void mochi_tj_stats_print(void) {
    MochiTjStats s;
    mochi_tj_stats(&s);
    fprintf(stderr,
            "[mochitj] calls=%lld hot=%lld tier0=%lld tier1=%lld tier2=%lld "
            "stencil_hits=%lld stencil_misses=%lld traces=%d cache=%s\n",
            s.total_calls, s.hot_functions, s.tier0, s.tier1, s.tier2,
            s.trace_hits, s.trace_misses, s.cache_traces,
            g_cache_path[0] ? g_cache_path : "(none)");
}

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
    mochi_tj_trace_stats(&s->trace_hits, &s->trace_misses, &s->cache_traces);
}
