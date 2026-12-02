/*
 * ir_escape.c — escape analysis.
 *
 * Split out of the former monolithic ir.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "cmochi.h"
#include "ir_parts.h"

static int uses_as_arg(CmcNode *node, const char *name) {
    if (!node) return 0;
    if (node->kind == N_IDENT && strcmp(node->name, name) == 0) return 1;
    if (node->kind == N_CALL) {
        for (int i = 0; i < node->nargs; i++) {
            if (uses_as_arg(node->args[i], name)) return 1;
        }
        return uses_as_arg(node->obj, name);
    }
    if (node->kind == N_MEMBER) {
        return uses_as_arg(node->obj, name) || uses_as_arg(node->prop, name);
    }
    if (node->kind == N_BIN) return uses_as_arg(node->lhs, name) || uses_as_arg(node->rhs, name);
    if (node->kind == N_ASSIGN) return uses_as_arg(node->lhs, name) || uses_as_arg(node->rhs, name);
    if (node->kind == N_RETURN) return uses_as_arg(node->lhs, name);
    return 0;
}

int cmc_var_escapes(CmcNode *fn, const char *name) {
    /* conservative: escapes if the value is returned or passed as an arg */
    return uses_as_arg(fn, name);
}
