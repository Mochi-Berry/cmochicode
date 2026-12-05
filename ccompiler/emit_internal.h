/* emit_internal.h — shared types + prototypes for the C99 emitter.
 * Split from emit.c into per-concern TUs: helpers / expr / stmt / class.
 */
#ifndef CMC_EMIT_INTERNAL_H
#define CMC_EMIT_INTERNAL_H

#include "cmochi.h"
#include <stdarg.h>

/* ---------------------- growable string buffer ---------------------- */
typedef struct { char *s; size_t len, cap; } Buf;

/* ---------------------- emitter state ---------------------- */
typedef struct { char *code; CmcType type; int escapes; int ptr; const char *struct_name; } EStr;

typedef struct {
    CmcCtx   *ctx;
    CmcEnv    env;
    Buf       out;
    Buf       structs;
    Buf       fn_extra;
    Buf       fn_fwd;
    Buf       mod_init;
    Buf       pre;
    int       indent;
    int       need_math, need_string, need_stdint, need_ffi, need_modules;
    int       tmp, fnid;
    CmcNode  *cur_fn;
    CmcNode  *cur_class;
    int       dry;      /* this is a discovery pass: no code survives */
    int       top_level;   /* emitting top-level statements into main() */
    const char *u_names[128];
    CmcType     u_types[128];
    int         u_n;
    int       try_depth;
    const char *last_thrown;
    /* switch: C has no fallthrough-friendly `switch` for non-integer
     * discriminants, so cases are emitted as a goto chain. `sw_no` is the
     * stack of active switch ids (a `break` inside a switch jumps to the end
     * label of the innermost one; a `break` inside a loop inside a switch must
     * break the LOOP, so the loop emitters push/pop this stack). */
    int       sw_n;
        int       sw_no[32];
        int       sw_d;
        int       sw_end;   /* id of the innermost switch (for its break target) */
        /* labelled statements: `lbl: loop { ... break lbl; ... }` */
    const char *lbl_js[16];
    char       lbl_end[16][48];
    int        lbl_loopd[16];
    int        lbl_d;
        int        loop_d;
        /* stack of enclosing `try{...}finally{F}` bodies: JS runs every finally on
         * the way out, so a `return` (or a rethrow) inside the try must emit each
         * of them — innermost first — before leaving the function */
        CmcNode   *fin_stk[8];
        int        fin_d;
    /* locals assigned inside a try/catch must be volatile: a longjmp makes
       any auto variable modified between setjmp and longjmp indeterminate */
    const char *vol_names[64]; int vol_n;
    const char *m_shape[64]; const char *m_field[64]; const char *m_fn[64];
    CmcNode   *m_node[64];
    int        m_guarded[64];
    int        m_nparams[64];
    CmcType    m_ret[64];
    int        m_is_getter[64];
    int        m_is_setter[64];
    int        m_is_method[64];  /* guarded entry is a shorthand `m(){}`: bind dynamic `this` */
    int         m_n;
    const char *method_sn;       /* receiver struct name while emitting a shorthand method */
    const char *s_cls[32]; const char *s_field[32]; const char *s_fn[32];
    int        s_nparams[32];
    CmcType    s_ret[32];
    int        s_n;
    const char *this_name;
    const char *cl_name[32]; const char *cl_struct[32]; const char *cl_ctor[32];
        const char *cl_base[32]; const char *cl_ctor_shape[32];
        /* inferred constructor parameter types per class: a derived ctor whose only
         * use of a param is `super(param)` has no local evidence, so it inherits the
         * base ctor's type for the same slot (otherwise it defaults to double and
         * `new Dog("Rex")` fails to compile). */
        CmcType cl_ctor_pt[32][8]; int cl_ctor_np[32];
    int         cl_n;
    const char *gen_values;
    const char *cstr_name[64]; const char *cstr_val[64]; int cstr_count[64]; int cstr_n;
    const char *dk_shapes[64]; int dk_n;   /* shapes with runtime-key get/set helpers */
    const char *keys_shapes[64]; int keys_n;  /* shapes with a _keys helper */
    const char *asg_pairs[64]; int asg_n;      /* 'src|tgt' Object.assign helpers */
    /* closure capture: the current function's upvalue env (for nested arrows) */
    const char *cur_up;        /* "struct __up_<fn>" or NULL */
    const char *cur_capt[64];  /* captured names */
    CmcType     cur_capt_type[64];
    int         cur_capt_ref[64];  /* captured by reference (shared cell) */
    int         cur_ncapt;
    /* by-reference capture cells: a `var` loop variable captured by a closure
     * is shared by all closures (JS `var` semantics), not snapshotted. */
    const char *ref_name[8];
        const char *ref_cell[8];
        int         ref_n;
        /* continue labels for labelled loops: C's `continue` only reaches the
         * innermost loop, so an outer label needs a real jump target placed at
         * the loop's update clause (see emit_for / N_CONTINUE). */
        char             lbl_cont[16][48];
        int              lbl_hascont[16];
        const char      *cur_cont;   /* innermost loop's continue label, or NULL */
            int              pending_lbl; /* label-stack index of the loop being emitted, -1 = none */
        } Emit;

/* prototypes (all functions share the Emit/Buf/EStr types) */
void b_init(Buf *b);
void b_ensure(Buf *b, size_t n);
void b_put(Buf *b, const char *s);
void b_putn(Buf *b, const char *s, size_t n);
void b_putf(Buf *b, const char *fmt, ...);
int cmc_fn_arity(const CmcNode *fn);
char *cmc_rename_box_fn(const char *code, const char *name);
EStr estr(const char *code, CmcType t, int esc, int ptr, const char *sn);
void e_line(Emit *em, const char *s);
void        ensure_keys_helpers(Emit *em, const char *sn);
void        cmc_emit_str_helper(Emit *em, const char *sn);
void        cmc_emit_json_helper(Emit *em, const char *sn);
void e_linef(Emit *em, const char *fmt, ...);
void e_preline(Emit *em, const char *s);
void flush_pre(Emit *em);
const char *tmp_name(Emit *em, const char *base);
void c_lit(Buf *b, const char *s);
void c_lit_n(Buf *b, const char *s, size_t n);
void co_num(Emit *em, Buf *b, EStr e);
void co_int(Buf *b, EStr e);
void co_str(Emit *em, Buf *b, EStr e);
void co_bool(Emit *em, Buf *b, EStr e);
void co_box(Buf *b, EStr e);
int cmc_is_val_code(const char *s);
int cmc_is_str_code(const char *s);
void member_base(Emit *em, Buf *b, EStr o);
void num_lit(Buf *b, double v);
void farg_push(Buf *fargs, const char *code);
void append_print_arg(Emit *em, CmcNode *node, EStr e, Buf *fmt, Buf *fargs);
CmcType     cmc_expr_elem_type(Emit *em, CmcNode *n);
int expr_has_side_effect(CmcNode *n);
const char *kfold(Emit *em, CmcNode *n);      /* fold expr -> const string, or NULL */
void collect_cstr(Emit *em, CmcNode *n);      /* pre-pass: collect const string bindings */
void cstr_count_pass(Emit *em, CmcNode *n);   /* pre-pass: count assignments per name */
void emit_console(Emit *em, CmcNode **args, int nargs, int to_stderr);
EStr emit_literal(Emit *em, CmcNode *n);
EStr emit_ident(Emit *em, CmcNode *n);
EStr emit_member(Emit *em, CmcNode *n);
EStr emit_member_field(Emit *em, EStr o, CmcNode *obj_node, const char *prop, int optional);
EStr emit_bin(Emit *em, CmcNode *n);
EStr emit_unary(Emit *em, CmcNode *n);
EStr emit_assign(Emit *em, CmcNode *n);
EStr emit_update(Emit *em, CmcNode *n);
EStr emit_cond(Emit *em, CmcNode *n);
EStr emit_array(Emit *em, CmcNode *n);
EStr emit_object(Emit *em, CmcNode *n);
EStr emit_template(Emit *em, CmcNode *n);
EStr emit_arrow(Emit *em, CmcNode *n);
void arg_has(Emit *em, CmcNode *arg, Buf *out);
EStr emit_arr_higher(Emit *em, CmcNode *n, const char *prop, EStr o);
const char *build_rest_array(Emit *em, EStr *args, int ri, int nargs);
void class_strctx(CmcNode *n, const char ***ctx, int *nn, int *cap);
CmcType class_lit_type(CmcNode *n, const char *sn);
void class_scan(CmcNode *n, const char ***names, CmcNode ***vals, int *nn, int *cap);
CmcType class_param_type(CmcNode *n, const char *sn, const char *pname);
CmcType class_ret_type(CmcNode *n, const char *sn);
const char *emit_class_method(Emit *em, CmcNode *cls, CmcProp *pr,                                     const char *sn, int has_ctor);
void emit_class(Emit *em, CmcNode *n);
EStr emit_new(Emit *em, CmcNode *n);
EStr emit_call(Emit *em, CmcNode *n);
EStr emit_expr(Emit *em, CmcNode *n);
void uninit_record(Emit *em, const char *name);
CmcType uninit_type(Emit *em, const char *name);
void uninit_set(Emit *em, const char *name, CmcType t);
void uninit_collect(Emit *em, CmcNode *s);
void uninit_resolve(Emit *em, CmcNode *s);
void uninit_prepass(Emit *em, CmcNode *block);
void emit_var_decl(Emit *em, CmcNode *n);
/* bind a destructure pattern from an already-emitted source expression
 * (used for var decls AND for function params with pattern destructuring) */
void emit_destruct_from(Emit *em, CmcNode *pat, EStr src);
void vol_pass(Emit *em, CmcNode *block);
void emit_if(Emit *em, CmcNode *n);
void emit_block(Emit *em, CmcNode *n);
void emit_while(Emit *em, CmcNode *n);
void emit_for(Emit *em, CmcNode *n);
void emit_forof(Emit *em, CmcNode *n);
void emit_forin(Emit *em, CmcNode *n);
void emit_switch(Emit *em, CmcNode *n);
void emit_stmt(Emit *em, CmcNode *n);
void emit_import(Emit *em, CmcNode *n);
void emit_export(Emit *em, CmcNode *n);
CmcType fn_return_type(CmcNode *fn);
int arrow_captures(Emit *em, CmcNode *arrow);
int body_captures_name(Emit *em, CmcNode *body, const char *name);
const char *ref_cell_for(Emit *em, const char *name);
CmcType infer_param_type_lite(Emit *em, CmcNode *fn, const char *pname);
void emit_function(Emit *em, CmcNode *fn);
char *cmc_emit(CmcCtx *ctx, CmcNode *program);
void cmc_ffi_emit_decl(Emit *em, const char *cname, const char *sig);
void cmc_ffi_emit_bind_stmts(Emit *em, Buf *out, const char *cname,
                             const char *file, const char *sym);
void cmc_ffi_emit_value(Emit *em, Buf *b, CmcType t, EStr e);
void cmc_ffi_emit_args(Emit *em, Buf *b, const char *sig,
                       EStr *eargs, int nargs);
void cmc_ffi_emit_var_decl(Emit *em, const char *cname, CmcType t);
void cmc_ffi_emit_var_bind_stmts(Emit *em, Buf *out, const char *cname,
                                 const char *file, const char *sym, CmcType t);
int cmc_ffi_call_parts(CmcNode *n, const char **file, const char **sym,
                       const char **sig);
CmcSym *cmc_ffi_declare_named(Emit *em, const char *name, const char *file,
                              const char *sym, const char *sig);

#endif /* CMC_EMIT_INTERNAL_H */
