/*
 * parse_parts.h — shared declarations for the split modules.
 *
 * Helpers used by more than one module live here; helpers that were
 * `static` in the monolith are promoted to normal symbols.
 */
#ifndef PARSE_PARTS_H_
#define PARSE_PARTS_H_

/* hoisted from the monolith: used by more than one module */
typedef struct {
    CmcLexer  lx;
    CmcToken  cur;
    CmcArena *arena;
    int       err;
    /* parse-time table of const string bindings: lets `{ [k]: v }` name a
     * real field when k is a compile-time constant string. */
    const char *cs_name[64];
    const char *cs_val[64];
    int       cs_n;
} Parser;

int accept(Parser *p, CmcTokKind k);
int check(Parser *p, CmcTokKind k);
void expect(Parser *p, CmcTokKind k);
const char *ident_name(Parser *p);
int is_assign_op(CmcTokKind k);
CmcNode *new_node(Parser *p, CmcNodeKind k);
void next(Parser *p);
void p_cstr_set(Parser *p, const char *name, const char *val);
const char *p_fold_str(Parser *p, CmcNode *n);
CmcNode *parse_binding_target(Parser *p);
CmcNode *parse_block(Parser *p);
CmcNode *parse_expr(Parser *p, int min_prec);
CmcNode *parse_primary(Parser *p);
CmcNode *parse_stmt(Parser *p);
CmcNode *parse_template(Parser *p, const char *raw, size_t len);
CmcNode *parse_var_decl(Parser *p, CmcNodeKind kind);
int prec_of(CmcTokKind k);
int right_assoc(CmcTokKind k);

#endif /* PARSE_PARTS_H_ */
