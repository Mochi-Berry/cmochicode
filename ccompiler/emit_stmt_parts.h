/*
 * emit_stmt_parts.h — shared declarations for the split modules.
 *
 * Helpers used by more than one module live here; helpers that were
 * `static` in the monolith are promoted to normal symbols.
 */
#ifndef EMIT_STMT_PARTS_H_
#define EMIT_STMT_PARTS_H_

void emit_block(Emit *em, CmcNode *n);
void emit_for(Emit *em, CmcNode *n);
void emit_forin(Emit *em, CmcNode *n);
void emit_forof(Emit *em, CmcNode *n);
void emit_if(Emit *em, CmcNode *n);
void emit_stmt(Emit *em, CmcNode *n);
void emit_switch(Emit *em, CmcNode *n);
void emit_var_decl(Emit *em, CmcNode *n);
void emit_while(Emit *em, CmcNode *n);
int is_acc64(const char *name);
CmcType uninit_type(Emit *em, const char *name);
char *vol_decl_type(Emit *em, const char *name, CmcType t, const char *sname);

#endif /* EMIT_STMT_PARTS_H_ */
