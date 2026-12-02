/*
 * ir_parts.h — shared declarations for the split modules.
 *
 * Helpers used by more than one module live here; helpers that were
 * `static` in the monolith are promoted to normal symbols.
 */
#ifndef IR_PARTS_H_
#define IR_PARTS_H_

/* hoisted from the monolith: used by more than one module */
typedef struct { const char *fn; const char *param; const char *sname; CmcType type; } CmcParamShape;

/* hoisted from the monolith: used by more than one module */
typedef struct { const char *shape; const char *field; } CmcPromoted;

/* hoisted from the monolith: used by more than one module */
typedef struct {
    const char *sig;
    const char *name;
    CmcNode    *literal;
    const char *field_names[32];
    CmcType     field_types[32];
    const char *field_shapes[32];   /* inner shape of an object-typed field */
    int         nfields;
} CmcShape;

/* hoisted from the monolith: used by more than one module */
typedef struct {
    CmcShape *shapes;
    int       n, cap;
} CmcShapes;

extern CmcParamShape g_param_shapes[64];
extern int g_param_shapes_n;
extern CmcShapes g_shapes;
CmcSym *cmc_env_lookup(CmcEnv *env, const char *name);
int cmc_is_numeric(CmcType t);
const char *cmc_type_name(CmcType t);
CmcType cmc_type_of(CmcCtx *ctx, CmcEnv *env, CmcNode *n);
CmcType promote(CmcType a, CmcType b);

#endif /* IR_PARTS_H_ */
