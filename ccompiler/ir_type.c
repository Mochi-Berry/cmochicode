/*
 * ir_type.c — type promotion and type names.
 *
 * Split out of the former monolithic ir.c;
 * behaviour is unchanged, only the module boundaries are new.
 */
#include "cmochi.h"
#include "ir_parts.h"

int cmc_is_numeric(CmcType t) {
    return t == CT_INT || t == CT_INT64 || t == CT_DOUBLE;
}

const char *cmc_type_name(CmcType t) {
    switch (t) {
        case CT_INT:    return "int";
        case CT_INT64:  return "int64_t";
        case CT_DOUBLE: return "double";
        case CT_STR:    return "const char *";
        case CT_BOOL:   return "int";
        case CT_OBJ:    return "void *";
        case CT_ARR:    return "mochi_array *";
        case CT_NULL:   return "void *";
        case CT_UNDEF:  return "void *";
        case CT_VOID:   return "void";
        case CT_UNKNOWN:return "double";
        case CT_MOCHI_VAL: return "mochi_val";
    }
    return "double";
}

CmcType promote(CmcType a, CmcType b) {
    if (a == CT_STR || b == CT_STR) return CT_STR;
    if (a == CT_MOCHI_VAL || b == CT_MOCHI_VAL) return CT_MOCHI_VAL;
    if (a == CT_DOUBLE || b == CT_DOUBLE) return CT_DOUBLE;
    if (a == CT_INT64 || b == CT_INT64) return CT_INT64;
    if (cmc_is_numeric(a) && cmc_is_numeric(b)) return CT_INT;
    if (a == CT_NULL) return b;
    if (b == CT_NULL) return a;
    if (a == CT_OBJ || b == CT_OBJ) return CT_OBJ;
    if (a == CT_ARR || b == CT_ARR) return CT_ARR;
    return CT_UNKNOWN;
}

/* Struct shape registry: object literals -> struct name + field types. */


CmcShapes g_shapes;
