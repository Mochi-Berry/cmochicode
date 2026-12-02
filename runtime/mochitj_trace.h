/* mochitj_trace.h — MochiTurboJ Tier 1: trace recording and the .mbc cache.
 *
 * Tier 0 counts calls. Tier 1 *records* what the hot path looked like: the
 * call shape (arity), the guards that were observed, and the op sequence.
 * The recorded trace is sealed once it is complete (its guards are locked)
 * and can be written to a `.mbc` trace cache so the next run starts in
 * Tier 1 instead of paying the warm-up again.
 *
 * The guard set is the "stencil" of the trace: at call time the current
 * shape is compared against the sealed guards. A match is a stencil hit
 * (the specialised path is valid), a mismatch falls back to Tier 0.
 */
#ifndef MOCHITJ_TRACE_H
#define MOCHITJ_TRACE_H

#include <stddef.h>

/* ---- guard kinds: the predicates a stencil can be specialised on ---- */
typedef enum {
    TJ_GUARD_NONE = 0,
    TJ_GUARD_ARGC,        /* call shape: number of arguments            */
    TJ_GUARD_INT,         /* value observed as a 64-bit integer         */
    TJ_GUARD_STR,         /* value observed as a string                  */
    TJ_GUARD_ARR,         /* value observed as a dense array             */
    TJ_GUARD_NUM_CLASS    /* value observed as a double                  */
} MochiTjGuardKind;

/* ---- recorded ops: the body of a trace ---- */
typedef enum {
    TJ_OP_NOP = 0,
    TJ_OP_CALL,
    TJ_OP_LOOP,
    TJ_OP_ADD,
    TJ_OP_MUL,
    TJ_OP_GET,
    TJ_OP_SET,
    TJ_OP_RET
} MochiTjOp;

#define TJ_TRACE_MAX_FUNCS 64
#define TJ_TRACE_MAX_OPS   256
#define TJ_TRACE_MAX_GUARDS 8
#define TJ_TRACE_NAME_MAX  64

typedef struct {
    char                 name[TJ_TRACE_NAME_MAX];
    int                  argc;            /* guard: call arity (-1 = none)  */
    int                  nguards;
    unsigned long long   guards[TJ_TRACE_MAX_GUARDS];
    unsigned char        ops[TJ_TRACE_MAX_OPS];
    int                  nops;
    int                  sealed;          /* guards locked -> stencil active */
    long long            calls;
    long long            hits;            /* guard matched                    */
    long long            misses;          /* guard mismatch -> Tier 0         */
} MochiTjTrace;

/* ---- trace engine ---- */
MochiTjTrace *mochi_tj_trace_get(const char *fn);
void          mochi_tj_trace_reset(void);
int           mochi_tj_trace_n(void);
MochiTjTrace *mochi_tj_trace_at(int i);
void          mochi_tj_trace_record(const char *fn, int argc);
/* One notice carrying the number of iterations that just ran (0 = unknown). */
void          mochi_tj_trace_count(const char *fn, long long count);
void          mochi_tj_trace_op(const char *fn, MochiTjOp op);
void          mochi_tj_trace_guard(const char *fn, MochiTjGuardKind kind,
                                   unsigned long long v);
void          mochi_tj_trace_seal(const char *fn);
void          mochi_tj_trace_stats(long long *hits, long long *misses, int *ntraces);

/* ---- .mbc trace cache ---- */
int  mochi_tj_cache_save(const char *path);
int  mochi_tj_cache_load(const char *path);

#endif /* MOCHITJ_TRACE_H */
