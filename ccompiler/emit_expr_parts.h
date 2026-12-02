/*
 * emit_expr_parts.h — shared declarations for the split expression
 * emitter.
 *
 * The former monolithic emit_expr.c was split into focused modules;
 * helpers that more than one module needs live here. Helpers that were
 * `static` in the monolith are promoted to normal symbols.
 */
#ifndef EMIT_EXPR_PARTS_H
#define EMIT_EXPR_PARTS_H

/* hoisted from the monolith: used by more than one module */
typedef struct { const char *name; CmcType type; const char *sn; } CmcFreeVar;

void arg_has(Emit *em, CmcNode *arg, Buf *out);
const char *build_call_arg_array(Emit *em, CmcNode *n, EStr *args);
const char *build_rest_array(Emit *em, EStr *args, int ri, int nargs);
int capt_is_ref(Emit *em, const char *name);
const char *capt_lvalue(Emit *em, const char *name);
int cmc_js_kind(CmcType t);
char *dk_box(CmcType k, const char *expr);
const char *dk_unbox(CmcType k);
EStr emit_arr_higher(Emit *em, CmcNode *n, const char *prop, EStr o);
EStr emit_array(Emit *em, CmcNode *n);
EStr emit_arrow(Emit *em, CmcNode *n);
EStr emit_assign(Emit *em, CmcNode *n);
EStr emit_bin(Emit *em, CmcNode *n);
EStr emit_call(Emit *em, CmcNode *n);
void emit_cargs_arg(Buf *b, const char *cargs, int pos, CmcType pt);
void emit_cargs_has(Buf *b, const char *cargs, int pos);
EStr emit_cond(Emit *em, CmcNode *n);
EStr emit_expr(Emit *em, CmcNode *n);
EStr emit_ident(Emit *em, CmcNode *n);
EStr emit_literal(Emit *em, CmcNode *n);
EStr emit_member(Emit *em, CmcNode *n);
void emit_member_assign(Emit *em, Buf *b, EStr o, const char *prop, EStr r);
EStr emit_object(Emit *em, CmcNode *n);
EStr emit_stored_fn_call(Emit *em, CmcNode *n, EStr o);
EStr emit_template(Emit *em, CmcNode *n);
EStr emit_unary(Emit *em, CmcNode *n);
EStr emit_update(Emit *em, CmcNode *n);
void ensure_dk_helpers(Emit *em, const char *sn);
void ensure_keys_helpers(Emit *em, const char *sn);
const char *fn_return_shape(Emit *em, CmcNode *fn);
CmcType fn_return_type(CmcNode *fn);
int fv_is_declared(CmcNode *body, const char *name);
int fv_is_param(CmcNode *n, const char *name);
void fv_walk(CmcNode *nd, CmcFreeVar *out, int *cnt);
int has_call_spread(CmcNode *n);
CmcType infer_param_type_lite(Emit *em, CmcNode *fn, const char *pname);

#endif /* EMIT_EXPR_PARTS_H */
