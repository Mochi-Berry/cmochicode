/*
 * mochitj.h — MochiTurboJ Tiered JIT: the C side of `mochijsnative`.
 *
 * A small, dependency-free tiering engine that an AOT-compiled program
 * links against (mbjsc --turboj emits hooks into it). It implements the
 * Tier 0 -> Tier 1 -> Tier 2 escalation from the MochiTurboJ design:
 *
 *   Tier 0  direct call / interpreter      (cold)
 *   Tier 1  trace-JIT: record the hot path (call counter threshold)
 *   Tier 2  ReOPT: recompile the recorded trace into the .mbc payload
 *
 * The whole thing is ~200 lines of C99, no threads, no LLVM in this tier.
 * It is the *steering* half of mochijsnative.jit; the backend stencils
 * live in stencils/ (machine snippets) in the full MochiTurboJ repo.
 */
#ifndef MOCHITJ_H
#define MOCHITJ_H

#include <stddef.h>
#include "mochitj_trace.h"

typedef enum {
    TJ_TIER0_INTERP = 0,   /* cold: interpreted / direct call          */
    TJ_TIER1_TRACE  = 1,   /* hot:  trace recorded, patched entry      */
    TJ_TIER2_REOPT  = 2    /* hotter: reoptimised from the trace cache */
} MochiTjTier;

typedef struct {
    long long total_calls;    /* every entry seen by the engine        */
    long long hot_functions;  /* escalated to tier >= 1                */
    long long tier0, tier1, tier2;
    long long flushed;        /* times the trace cache was cleared     */
    long long trace_hits;     /* Tier 1: stencil guards matched        */
    long long trace_misses;   /* Tier 1: guards mismatched -> Tier 0   */
    int       cache_traces;   /* traces in the .mbc trace cache        */
} MochiTjStats;

/* ---- steering API (mochijsnative.jit.*) ---- */
void  mochi_tj_init(void);
void  mochi_tj_shutdown(void);
void  mochi_tj_on(void);                 /* jit.on()  — enable tiering    */
void  mochi_tj_off(void);                /* jit.off() — force Tier 0      */
void  mochi_tj_flush(void);              /* jit.flush() — drop .mbc trace */
void  mochi_tj_mark_hot(const char *fn); /* jit.markHot(name)             */
int   mochi_tj_active(void);             /* 1 if tiering is enabled       */
void  mochi_tj_stats(MochiTjStats *s);
MochiTjTier mochi_tj_tier_of(const char *fn);

/* ---- hooks emitted into AOT-generated code ---- */
/* Hot loop entered (mbjsc --turboj drops this in every `for`). */
void mochi_tj_hot_loop(const char *fn);
/* Same, but the AOT tells us the loop's trip count (see .c). */
void mochi_tj_hot_loop_n(const char *fn, long long count);
/* Function entry / exit (call counter + tier dispatch). */
void mochi_tj_call_enter(const char *fn);
/* Shape-aware entry: records the call arity as a Tier 1 guard. */
void mochi_tj_call_enter_n(const char *fn, int argc);
void mochi_tj_call_exit(void);

/* ---- .mbc trace cache (Tier 1 persistence) ---- */
/* Attach a cache file; loads it (Tier 1 traces prime the hot functions)
 * and remembers the path so mochi_tj_cache_flush() can write it back. */
void mochi_tj_cache_attach(const char *path);
int  mochi_tj_cache_flush(void);
/* Print a one-line jit report to stderr. */
void mochi_tj_stats_print(void);

#endif /* MOCHITJ_H */
