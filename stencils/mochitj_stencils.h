/* mochitj_stencils.h — machine stencil index for MochiTurboJ.
 *
 * A stencil is the specialised machine shape a trace can take once its
 * guards are known: "arguments are two ints", "the loop counter is an
 * int64 accumulator", "the array is dense". The table below is the index
 * of the stencils the Tier 1 engine can specialise on, together with the
 * guard kind each stencil is specialised by.
 *
 * The full MochiTurboJ repository ships the actual machine snippets for
 * these ids (x86-64 / aarch64 encodings) next to this table. Here the
 * stencil is the *guard set*: the Tier 1 engine specialises a call path by
 * matching the observed shape against the recorded guards, and the AOT
 * emitter picks the matching stencil id for the code it generates.
 */
#ifndef MOCHITJ_STENCILS_H
#define MOCHITJ_STENCILS_H

#include "mochitj_trace.h"

typedef enum {
    MOCHI_STENCIL_CALL_ARGC = 0,   /* call shape: fixed argument count       */
    MOCHI_STENCIL_INT_ACC,         /* int64 accumulator loop                 */
    MOCHI_STENCIL_ARR_DENSE,       /* dense array element access             */
    MOCHI_STENCIL_STR_CONCAT,      /* string concatenation loop              */
    MOCHI_STENCIL_RET              /* direct return (no frame)               */
} MochiTjStencil;

typedef struct {
    MochiTjGuardKind kind;
    const char       *name;
    int               stencil;
} MochiTjStencilDef;

static const MochiTjStencilDef MOCHI_TJ_STENCILS[] = {
    { TJ_GUARD_ARGC,     "call-argc",   MOCHI_STENCIL_CALL_ARGC   },
    { TJ_GUARD_INT,      "int-acc",     MOCHI_STENCIL_INT_ACC     },
    { TJ_GUARD_ARR,      "arr-dense",   MOCHI_STENCIL_ARR_DENSE   },
    { TJ_GUARD_STR,      "str-concat",  MOCHI_STENCIL_STR_CONCAT  },
    { TJ_GUARD_NUM_CLASS,"num-class",   MOCHI_STENCIL_INT_ACC     }
};

#define MOCHI_TJ_STENCIL_COUNT \
    ((int)(sizeof(MOCHI_TJ_STENCILS) / sizeof(MOCHI_TJ_STENCILS[0])))

/* The stencil a guard kind specialises on (-1 when the kind has no stencil). */
static int mochi_tj_stencil_for(MochiTjGuardKind kind) {
    for (int i = 0; i < MOCHI_TJ_STENCIL_COUNT; i++)
        if (MOCHI_TJ_STENCILS[i].kind == kind) return MOCHI_TJ_STENCILS[i].stencil;
    return -1;
}

#endif /* MOCHITJ_STENCILS_H */
