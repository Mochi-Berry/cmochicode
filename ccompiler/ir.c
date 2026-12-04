/*
 * ir.c — stage 3 of the cmochicode pipeline: typed Micro-IR.
 *  3a: type inference over the AST (with a scoped symbol table)
 *  3b: escape analysis (which heap values leave their function)
 *
 * The IR is a lightweight annotation layer: cmc_type_of() and the escape
 * query feed the C99 emitter. Feature lowering (arrow functions, ?., ??,
 * destructuring, template folding) happens here and in the emitter so the
 * output is pure C99.
 */
#include "cmochi.h"
#include <stdio.h>
#include <string.h>

/* ------------------------- symbol table ------------------------- */
void cmc_env_init(CmcEnv *env, CmcArena *arena) {
    env->stack = NULL;
    cmc_env_push(env, arena);
}

void cmc_env_push(CmcEnv *env, CmcArena *arena) {
    CmcScopeNode *s = (CmcScopeNode *)cmc_arena_alloc(arena, sizeof(CmcScopeNode));
    s->scope.syms = NULL; s->scope.n = 0; s->scope.cap = 0;
    s->up = env->stack;
    env->stack = s;
}

void cmc_env_pop(CmcEnv *env) {
    if (env->stack && env->stack->up) env->stack = env->stack->up;
}

/* A JS global must not shadow a C library symbol: a top-level `let log = []`
 * would redeclare libm's `log()` and fail to compile. Globals therefore get
 * a prefix when their name is taken by libc/libm/malloc. The C function a JS
 * function lowers to is named `__shim_<name>`, so only file-scope storage is
 * affected. */
const char *cmc_c_ident(const char *name) {
    static const char *taken[] = {
        "abs","acos","acosf","acosh","asctime","asinh","atan","atan2","atanh",
        "calloc","ceil","ceilf","clock","clock_gettime","cos","cosh","coshf",
        "difftime","div","div_t","dprintf","dtoa",
        "exit","exp","expf","expm1","fabs","fclose","fdopen","feof","ferror",
        "fgets","fileno","filbuf","floor","floorf","fmod","fpurge","fprintf",
        "fputc","fputs","free","freopen","fscanf","fsync","ftell","ftruncate",
        "ftime","fwidth",
        "getopt","gettimeofday","gamma","gmtime","hypot","hypotf",
        "ilogb","index","infinity","isalnum","isalpha","isatty","isblank",
        "iscntrl","isdigit","isfinite","isgraph","isinf","islower","isnan",
        "isnormal","isprint","ispunct","isspace","isupper","isxdigit",
        "j0","j1",
        "lgamma","localeconv","localtime","log","log10","log1p","log2","logb",
        "longjmp","lrint","lround","malloc","mbrtowc","memchr","memcmp",
        "memcpy","memcmpeq","memmem","memmove","memset","mktime","modf",
        "nextafter","nfscanf","nrand48",
        "offsetof","open","openat","perror","popen","pow","powf","printf",
        "puts","putc","putchar","putenv","putc_unlocked","qsort","qsort_r",
        "rand","rand_r","read","realloc","remove","rename","replacements",
        "rewind","round","roundf","scalb","scanf","sdot","setjmp","setlocale",
        "setvbuf","signbit","sincos","sin","sinf","sinh","sinhf","snprintf",
        "sprintf","sqrt","sqrtf","srand","srand48","stat","strcat","strchr",
        "strcmp","strcoll","strcpy","strcspn","strdup","strdupa","strerror",
        "strlen","strlcpy","strmatch","strncasecmp","strncat","strncmp",
        "strncpy","strnlen","strpbrk","strftime","strsignal","strspn","strstr",
        "strtok","strtok_r","strtod","strtof","strtol","strtold",
        "strtoul","strtoull","strverscmp","strxfrm","strsep","strchrnul",
        "swab","syscall","sysconf","system","tan","tanf","tanh","tanhf",
        "tcdrain","tell","time","timegm","timezone","times","tolower",
        "toupper","towctrans","trunc","truncate","ttyname",
        "ucontext","unlink","ungetc","valloc","vfprintf","vprintf","vsnprintf",
        "vsprintf","wcscat","wcschr","wcsncmp","wcsncpy","wcsstr","wcsxfrm",
        "wctob","wctomb","wctou","wctrans","wcwidth","y0","y1","y0f","y1f",
        NULL};
    if (!name) return name;
    for (int i = 0; taken[i]; i++)
            if (!strcmp(taken[i], name)) {
                size_t n = strlen(name);
                char *buf = (char *)malloc(n + 6);   /* leaked: compiler is short-lived */
                if (!buf) return name;
                memcpy(buf, "cmi_", 4);
                memcpy(buf + 4, name, n + 1);
                return buf;
            }
        return name;
}

CmcSym *cmc_env_decl(CmcEnv *env, const char *name, CmcType type, CmcSymKind kind) {
    CmcScope *s = &env->stack->scope;
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 8;
        CmcSym *ns = (CmcSym *)realloc(s->syms, sizeof(CmcSym) * s->cap);
        s->syms = ns;
    }
    CmcSym *sym = &s->syms[s->n++];
    memset(sym, 0, sizeof(*sym));
    sym->name = name;
        /* file-scope symbols get the collision-safe C name; a block-scope local
         * may legally shadow libc inside its own function, so it keeps the plain
         * JS name (which is also what every local lookup expects). */
        sym->cname = (kind == SYM_GLOBAL) ? cmc_c_ident(name) : name;
    sym->type = type;
    sym->kind = kind;
    return sym;
}

CmcSym *cmc_env_lookup(CmcEnv *env, const char *name) {
    for (CmcScopeNode *s = env->stack; s; s = s->up) {
        for (int i = s->scope.n - 1; i >= 0; i--) {
            if (strcmp(s->scope.syms[i].name, name) == 0) return &s->scope.syms[i];
        }
    }
    return NULL;
}

const char *cmc_cname(CmcEnv *env, const char *name) {
    CmcSym *s = cmc_env_lookup(env, name);
    return s ? s->cname : name;
}

/* ------------------------- type helpers ------------------------- */
int cmc_is_numeric(CmcType t) {
    return t == CT_INT || t == CT_INT64 || t == CT_DOUBLE;
}

/* A "boxed" value keeps its dynamic tag at runtime: the emitter cannot know
 * its concrete JS type statically, so any type question must be answered by
 * the runtime rather than folded away. */
int cmc_is_boxed(CmcType t) {
    return t == CT_MOCHI_VAL || t == CT_UNKNOWN || t == CT_NULL || t == CT_UNDEF;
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

static CmcType promote(CmcType a, CmcType b) {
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
typedef struct {
    const char *sig;
    const char *name;
    CmcNode    *literal;
    const char *field_names[32];
    CmcType     field_types[32];
    const char *field_shapes[32];   /* inner shape of an object-typed field */
    int         nfields;
} CmcShape;

typedef struct {
    CmcShape *shapes;
    int       n, cap;
} CmcShapes;

static CmcShapes g_shapes;

static const char *shape_sig(CmcArena *arena, CmcNode *obj) {
    /* build a signature string like "x:int,y:str" */
    char buf[512]; size_t p = 0;
    for (int i = 0; i < obj->nprops; i++) {
        CmcProp *pr = &obj->props[i];
        if (pr->spread || pr->key == NULL) continue; /* spread handled at emit (limited) */
        CmcType t = CT_UNKNOWN;
        if (pr->value) {
            CmcNode *v = pr->value;
            if (v->kind == N_NUM) t = (v->num == (long long)v->num) ? CT_INT : CT_DOUBLE;
            else if (v->kind == N_BIGINT) t = CT_INT64;
            else if (v->kind == N_STR) t = CT_STR;
            else if (v->kind == N_BOOL) t = CT_BOOL;
            else if (v->kind == N_ARROW || v->kind == N_FUNC) t = CT_MOCHI_VAL;
            else if (v->kind == N_NULL) t = CT_MOCHI_VAL;
                        else if (v->kind == N_UNDEF) t = CT_MOCHI_VAL;
                        else if (v->kind == N_ARR) t = CT_ARR;
                        else if (v->kind == N_OBJ) t = CT_OBJ;
                    }
                    if (p >= sizeof(buf)) break;
        int n = snprintf(buf + p, sizeof(buf) - p, "%s:%d,", pr->key, (int)t);
        if (n < 0 || (size_t)n >= sizeof(buf) - p) { p = sizeof(buf) - 1; break; }
        p += (size_t)n;
    }
    return cmc_arena_strndup(arena, buf, p);
}

/* Register an object literal; return its struct name. */
const char *cmc_register_shape(CmcArena *arena, CmcNode *obj) {
    /* Key shapes per literal INSTANCE (by node identity), not per signature:
     * two `{a:1}` literals are independent objects, so a dynamic field added
     * to one (d.x = 5) must not leak into the other as an uninitialized field.
     * The same AST node is seen in every pass, so the name is stable. */
    const char *sig = shape_sig(arena, obj);
    for (int i = 0; i < g_shapes.n; i++) {
        if (g_shapes.shapes[i].literal == obj) return g_shapes.shapes[i].name;
    }
    if (g_shapes.n == g_shapes.cap) {
        g_shapes.cap = g_shapes.cap ? g_shapes.cap * 2 : 16;
        CmcShape *ns = (CmcShape *)realloc(g_shapes.shapes, sizeof(CmcShape) * g_shapes.cap);
        g_shapes.shapes = ns;
    }
    int shidx = g_shapes.n++;
    CmcShape *sh = &g_shapes.shapes[shidx];
    memset(sh, 0, sizeof(*sh));
    sh->sig = sig;
    char nm[32]; snprintf(nm, sizeof nm, "CmcStruct_%d", g_shapes.n);
    sh->name = cmc_arena_strndup(arena, nm, strlen(nm));
    sh->literal = obj;
    int nf = 0;
    for (int i = 0; i < obj->nprops && i < 32; i++)
        if (!(obj->props[i].spread || obj->props[i].key == NULL)) nf++;
    sh->nfields = nf;
    int fi = 0;
    for (int i = 0; i < obj->nprops && i < 32; i++) {
        if (obj->props[i].spread || obj->props[i].key == NULL) continue; /* spread: skip */
        sh->field_names[fi] = cmc_field_ident(obj->props[i].key);
        CmcNode *v = obj->props[i].value;
        CmcType t = CT_UNKNOWN;
        if (v) {
            if (v->kind == N_NUM) t = (v->num == (long long)v->num) ? CT_INT : CT_DOUBLE;
            else if (v->kind == N_BIGINT) t = CT_INT64;
            else if (v->kind == N_STR) t = CT_STR;
            else if (v->kind == N_BOOL) t = CT_BOOL;
            /* a method-valued prop has no static C storage: the value only
             * ever lives in the adapter map, so the field must be dynamic. */
            else if (v->kind == N_ARROW || v->kind == N_FUNC) t = CT_MOCHI_VAL;
            else if (v->kind == N_NULL) t = CT_MOCHI_VAL;
                        else if (v->kind == N_UNDEF) t = CT_MOCHI_VAL;
                        else if (v->kind == N_ARR) t = CT_ARR;
                        else if (v->kind == N_OBJ) {
                            t = CT_OBJ;
                            /* a nested object literal gets its own shape, so the field is
                               typed `struct X *` and can be printed recursively */
                            const char *nested = cmc_register_shape(arena, v);
                            sh = &g_shapes.shapes[shidx];
                            sh->field_shapes[fi] = nested;
                        }
                        else if (v->kind == N_BIN) {
                /* string concatenation / template-ish expression */
                int ls = v->lhs && (v->lhs->kind == N_STR || v->lhs->kind == N_TEMPLATE);
                int rs = v->rhs && (v->rhs->kind == N_STR || v->rhs->kind == N_TEMPLATE);
                t = (ls || rs) ? CT_STR : CT_UNKNOWN;
            }
            else t = CT_UNKNOWN;
        }
        sh->field_types[fi] = t;
        fi++;
    }
    return sh->name;
}

const char *cmc_field_ident(const char *key);
/* ---------- JS key -> C field name ----------
 * JS object keys are arbitrary strings (`"a-b"`, `""`, `"0"`, `"xx zz"`,
 * digits first, C keywords). A C struct member must be a real identifier, so
 * every character outside [A-Za-z0-9_] is folded into `_` plus its decimal
 * code point: the mapping is injective ("a-b" -> a_45b, "0" -> _48,
 * "xx zz" -> xx_32zz) and deterministic, so a lookup of the same key
 * reproduces the same field name. Result strings live in a growable
 * read-only buffer: callers (the shape table) keep pointers into it, so
 * nothing here may be a per-call stack/temporary buffer. */
static char g_ident_buf[262144];   /* fixed size: callers keep pointers into it */
static size_t g_ident_pos = 0;

static char *ident_room(size_t n) {
    if (g_ident_pos + n > sizeof g_ident_buf) return NULL;
    return g_ident_buf + g_ident_pos;
}

static int key_is_ident(const char *k) {
    if (!k || !*k) return 0;
    if (!((*k >= 'a' && *k <= 'z') || (*k >= 'A' && *k <= 'Z') || *k == '_')) return 0;
    for (const char *p = k + 1; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || *p == '_')) return 0;
    return 1;
}

const char *cmc_field_ident(const char *key) {
    static const char *kw[] = {
        "auto","break","case","char","const","continue","default","do","double",
        "else","enum","extern","float","for","goto","if","inline","int","long",
        "register","restrict","return","short","signed","sizeof","static","struct",
        "switch","typedef","union","unsigned","void","volatile","while","_Bool",
        "_Complex","_Imaginary",NULL
    };
    if (!key) return key;
    for (int i = 0; kw[i]; i++)
        if (strcmp(key, kw[i]) == 0) {
            static const char *map[] = {
                "cmc_kw_auto","cmc_kw_break","cmc_kw_case","cmc_kw_char","cmc_kw_const",
                "cmc_kw_continue","cmc_kw_default","cmc_kw_do","cmc_kw_double",
                "cmc_kw_else","cmc_kw_enum","cmc_kw_extern","cmc_kw_float","cmc_kw_for",
                "cmc_kw_goto","cmc_kw_if","cmc_kw_inline","cmc_kw_int","cmc_kw_long",
                "cmc_kw_register","cmc_kw_restrict","cmc_kw_return","cmc_kw_short",
                "cmc_kw_signed","cmc_kw_sizeof","cmc_kw_static","cmc_kw_struct",
                "cmc_kw_switch","cmc_kw_typedef","cmc_kw_union","cmc_kw_unsigned",
                "cmc_kw_void","cmc_kw_volatile","cmc_kw_while","cmc_kw_bool",
                "cmc_kw_complex","cmc_kw_imaginary",NULL
            };
            return map[i];
        }
    if (key_is_ident(key)) return key;
    /* fold the key into a legal, injective C identifier */
    size_t need = strlen(key) * 4 + 16;
    char *dst = ident_room(need);
    if (!dst) return key;
    char *out = dst;
    size_t i = 0;
    if (*key == '\0') { *out++ = '_'; *out++ = 'e'; *out++ = 'm'; *out++ = 'p'; *out++ = 't'; *out++ = 'y'; }
    for (; key[i]; i++) {
        char c = key[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_') {
            *out++ = c;
        } else {
            *out++ = '_';
            out += snprintf(out, 8, "%u", (unsigned char)c);
        }
    }
    if (out == dst) *out++ = '_';           /* empty key must not disappear */
        if (*dst >= '0' && *dst <= '9') {       /* identifiers may not start with a digit */
        int n = (int)(out - dst);
        for (int j = n; j > 0; j--) dst[j] = dst[j-1];
        *dst = '_';
        out++;
    }
    *out = '\0';
    g_ident_pos = (size_t)(dst - g_ident_buf) + (size_t)(out - dst) + 1;
    return dst;
}

const char *cmc_shape_name_for(const char *sig_or_name);
/* The C type of a field. An object-typed field with a registered inner shape
 * is typed `struct X *` (not void *), so nested objects keep their shape:
 * property access on them and recursive printing both work. */
static const char *field_type_str(const CmcShape *sh, int j) {
    if (sh->field_shapes[j]) {
        static char bufs[4][96]; static int bi = 0;
        bi = (bi + 1) & 3;
        snprintf(bufs[bi], sizeof bufs[bi], "struct %s *", sh->field_shapes[j]);
        return bufs[bi];
    }
    return cmc_type_name(sh->field_types[j]);
}
const char *cmc_struct_field_type(const char *struct_name, const char *field) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) == 0) {
            for (int j = 0; j < g_shapes.shapes[i].nfields; j++) {
                if (strcmp(g_shapes.shapes[i].field_names[j], cmc_field_ident(field)) == 0)
                    return field_type_str(&g_shapes.shapes[i], j);
            }
        }
    }
    return NULL; /* field not in shape: caller decides (dynamic add / default) */
}

/* Semantic (CmcType) of a named field — lets the emitter tell `bool` (CT_BOOL,
   C type "int") from a real integer, since both map to "int" in C. */
CmcType cmc_struct_field_kind(const char *struct_name, const char *field) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) == 0) {
            for (int j = 0; j < g_shapes.shapes[i].nfields; j++) {
                if (strcmp(g_shapes.shapes[i].field_names[j], cmc_field_ident(field)) == 0)
                    return g_shapes.shapes[i].field_types[j];
            }
        }
    }
    return CT_UNKNOWN;
}

/* Field access by index — used by the emitter to print object literals. */
const char *cmc_struct_field_name_n(const char *struct_name, int idx) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) == 0) {
            if (idx < 0 || idx >= g_shapes.shapes[i].nfields) return NULL;
            return g_shapes.shapes[i].field_names[idx];
        }
    }
    return NULL;
}
const char *cmc_struct_field_type_n(const char *struct_name, int idx) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) == 0) {
            if (idx < 0 || idx >= g_shapes.shapes[i].nfields) return NULL;
            return field_type_str(&g_shapes.shapes[i], idx);
        }
    }
    return NULL;
}

/* Registered-shape iteration (used by the emitter to emit struct defs). */
int cmc_shape_count(void) { return g_shapes.n; }
const char *cmc_shape_name(int i) { return (i >= 0 && i < g_shapes.n) ? g_shapes.shapes[i].name : NULL; }
int cmc_shape_field_count(int i) { return (i >= 0 && i < g_shapes.n) ? g_shapes.shapes[i].nfields : 0; }
const char *cmc_shape_field_name(int i, int j) {
    if (i < 0 || i >= g_shapes.n || j < 0 || j >= g_shapes.shapes[i].nfields) return NULL;
    return g_shapes.shapes[i].field_names[j];
}
const char *cmc_shape_field_type(int i, int j) {
    if (i < 0 || i >= g_shapes.n || j < 0 || j >= g_shapes.shapes[i].nfields) return NULL;
    return field_type_str(&g_shapes.shapes[i], j);
}
/* The inner shape of an object-typed field (NULL for other fields). */
const char *cmc_struct_field_shape(const char *struct_name, const char *field) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) != 0) continue;
        for (int j = 0; j < g_shapes.shapes[i].nfields; j++)
            if (strcmp(g_shapes.shapes[i].field_names[j], cmc_field_ident(field)) == 0)
                return g_shapes.shapes[i].field_shapes[j];
    }
    return NULL;
}

/* Merge a dynamically-assigned field into a registered shape (JS allows
 * point.label = "P" on an object literal that only had {x, y}). */
/* Shapes that use dynamic-key dispatch (and thus need the `extra` overflow
 * map field in their struct). Global across passes: the dry pass discovers the
 * need, the real pass's literal allocation (which runs before the dynamic-key
 * use) must still know to init `extra` to NULL. */
static const char *g_dk_shapes[64];
static int g_dk_shapes_n = 0;
void cmc_dk_register(const char *sn) {
    if (!sn) return;
    for (int i = 0; i < g_dk_shapes_n; i++) if (strcmp(g_dk_shapes[i], sn) == 0) return;
    if (g_dk_shapes_n < 64) g_dk_shapes[g_dk_shapes_n++] = sn;
}
int cmc_dk_is(const char *sn) {
    if (!sn) return 0;
    for (int i = 0; i < g_dk_shapes_n; i++) if (strcmp(g_dk_shapes[i], sn) == 0) return 1;
    return 0;
}

/* Fields added by member-assign promotion. A shape that ends up with a
 * dynamic overflow map (dk) must NOT keep these as static fields, or the
 * console.log order would diverge from JS insertion order and the map would
 * be bypassed. We record the promotion, then at the end of the dry passes
 * (cmc_shape_flush_promotions) drop the field from any shape that became dk. */
typedef struct { const char *shape; const char *field; } CmcPromoted;
static CmcPromoted g_promoted[128]; static int g_promoted_n = 0;
void cmc_shape_mark_promoted(const char *sn, const char *field) {
    if (!sn || !field) return;
    for (int i = 0; i < g_promoted_n; i++)
        if (g_promoted[i].shape == sn && g_promoted[i].field == field) return;
    if (g_promoted_n < 128) { g_promoted[g_promoted_n].shape = sn; g_promoted[g_promoted_n].field = field; g_promoted_n++; }
}
void cmc_shape_remove_field(const char *sn, const char *field) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, sn) != 0) continue;
        for (int j = 0; j < g_shapes.shapes[i].nfields; j++)
            if (strcmp(g_shapes.shapes[i].field_names[j], cmc_field_ident(field)) == 0) {
                for (int k = j; k < g_shapes.shapes[i].nfields - 1; k++) {
                    g_shapes.shapes[i].field_names[k] = g_shapes.shapes[i].field_names[k+1];
                    g_shapes.shapes[i].field_types[k] = g_shapes.shapes[i].field_types[k+1];
                }
                g_shapes.shapes[i].nfields--;
                return;
            }
        return;
    }
}
void cmc_shape_flush_promotions(void) {
    for (int i = 0; i < g_promoted_n; i++)
        if (cmc_dk_is(g_promoted[i].shape))
            cmc_shape_remove_field(g_promoted[i].shape, g_promoted[i].field);
}
/* Call-site shape inference for polymorphic object params: a function
 * parameter that receives an object at a call site gets the object's shape,
 * so `fill(q)` with q = {v:1} types fill's `q` as `struct <shape> *`. */
typedef struct { const char *fn; const char *param; const char *sname; CmcType type; } CmcParamShape;
static CmcParamShape g_param_shapes[64];
static int g_param_shapes_n = 0;
void cmc_param_shapes_reset(void) { g_param_shapes_n = 0; }
void cmc_record_param_shape(const char *fn, const char *param, const char *sname) {
    if (!fn || !param || !sname) return;
    for (int i = 0; i < g_param_shapes_n; i++)
        if (strcmp(g_param_shapes[i].fn, fn) == 0 && strcmp(g_param_shapes[i].param, param) == 0) {
            /* A shape may only stand for a param when EVERY call site passes
             * that same shape. Anything else (a non-object arg seen earlier, a
             * second, different shape, or an already-dynamic param) makes the
             * function polymorphic: keep the dynamically tagged value. */
            CmcType old = g_param_shapes[i].type;
            const char *osn = g_param_shapes[i].sname;
            if (old == CT_MOCHI_VAL || (old != CT_OBJ && old != CT_UNKNOWN) ||
                (osn && strcmp(osn, sname) != 0)) {
                g_param_shapes[i].sname = NULL;
                g_param_shapes[i].type = CT_MOCHI_VAL;
                return;
            }
            g_param_shapes[i].sname = sname;
            g_param_shapes[i].type = CT_OBJ;
            return;
        }
    if (g_param_shapes_n < 64) {
        g_param_shapes[g_param_shapes_n].fn = fn;
        g_param_shapes[g_param_shapes_n].param = param;
        g_param_shapes[g_param_shapes_n].sname = sname;
        g_param_shapes[g_param_shapes_n].type = CT_OBJ;
        g_param_shapes_n++;
    }
}
const char *cmc_param_shape(const char *fn, const char *param) {
    if (!fn || !param) return NULL;
    for (int i = 0; i < g_param_shapes_n; i++)
        if (strcmp(g_param_shapes[i].fn, fn) == 0 && strcmp(g_param_shapes[i].param, param) == 0)
            return g_param_shapes[i].sname;
    return NULL;
}
void cmc_record_param_type(const char *fn, const char *param, CmcType t) {
    if (!fn || !param || t == CT_UNKNOWN || t == CT_VOID) return;
    if (t == CT_NULL || t == CT_UNDEF) t = CT_MOCHI_VAL;
    for (int i = 0; i < g_param_shapes_n; i++)
        if (strcmp(g_param_shapes[i].fn, fn) == 0 && strcmp(g_param_shapes[i].param, param) == 0) {
            CmcType old = g_param_shapes[i].type;
            /* a recursive call with an as-yet-unresolved arg must not poison a
             * concrete type already learned from a real call site */
            if (t == CT_MOCHI_VAL && old != CT_UNKNOWN && old != CT_MOCHI_VAL) return;
            /* JS has one number type: int/double call sites agree on double */
            if (cmc_is_numeric(old) && cmc_is_numeric(t)) {
                g_param_shapes[i].type = CT_DOUBLE;
                return;
            }
            /* A struct shape learned from ONE call site must only survive when
             * every other call site passes an object too. A shape + a non-object
             * arg means the function is polymorphic: drop the shape so the param
             * falls back to the dynamically tagged value. */
            if (old == CT_OBJ && (t != CT_OBJ || !g_param_shapes[i].sname)) {
                g_param_shapes[i].sname = NULL;
                g_param_shapes[i].type = CT_MOCHI_VAL;
                return;
            }
            g_param_shapes[i].type = (old == CT_UNKNOWN || old == t) ? t : CT_MOCHI_VAL;
            return;
        }
    if (g_param_shapes_n < 64) {
        g_param_shapes[g_param_shapes_n].fn = fn;
        g_param_shapes[g_param_shapes_n].param = param;
        g_param_shapes[g_param_shapes_n].sname = NULL;
        g_param_shapes[g_param_shapes_n].type = t;
        g_param_shapes_n++;
    }
}
CmcType cmc_param_type(const char *fn, const char *param) {
    if (!fn || !param) return CT_UNKNOWN;
    for (int i = 0; i < g_param_shapes_n; i++)
        if (strcmp(g_param_shapes[i].fn, fn) == 0 && strcmp(g_param_shapes[i].param, param) == 0)
            return g_param_shapes[i].type;
    return CT_UNKNOWN;
}

/* Change an existing field's type (e.g. widen int -> double, or any static
 * type -> CT_MOCHI_VAL when a value of an incompatible type is assigned).
 * The struct definition is emitted AFTER the whole body, so this is visible
 * to every read in the program once a pass has run. */
void cmc_shape_widen_field(const char *struct_name, const char *field, CmcType t) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) != 0) continue;
        for (int j = 0; j < g_shapes.shapes[i].nfields; j++)
            if (strcmp(g_shapes.shapes[i].field_names[j], cmc_field_ident(field)) == 0) {
                CmcType cur = g_shapes.shapes[i].field_types[j];
                if (cur == CT_MOCHI_VAL && t != CT_MOCHI_VAL) return; /* never downgrade a dynamic field */
                g_shapes.shapes[i].field_types[j] = t;
                return;
            }
        return;
    }
}

void cmc_shape_add_field(const char *struct_name, const char *field, CmcType t) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) != 0) continue;
        for (int j = 0; j < g_shapes.shapes[i].nfields; j++)
            if (strcmp(g_shapes.shapes[i].field_names[j], cmc_field_ident(field)) == 0) return; /* already there */
        if (g_shapes.shapes[i].nfields < 32) {
            int n = g_shapes.shapes[i].nfields++;
            g_shapes.shapes[i].field_names[n] = cmc_field_ident(field);
            g_shapes.shapes[i].field_types[n] = t;
        }
        return;
    }
}
void cmc_shape_copy_fields(const char *dst, const char *src) {
    int si = -1;
    for (int i = 0; i < g_shapes.n; i++)
        if (strcmp(g_shapes.shapes[i].name, src) == 0) { si = i; break; }
    if (si < 0) return;
    for (int j = 0; j < g_shapes.shapes[si].nfields; j++)
        cmc_shape_add_field(dst, g_shapes.shapes[si].field_names[j],
                            g_shapes.shapes[si].field_types[j]);
}

/* Inherit: rebuild `dst` as the base's fields FIRST followed by the derived's
   own new fields. A derived class's struct MUST start with the base's fields,
   because C gives no upcast: super()/super.method() reach the base state by
   casting this_ to `struct Base *`, which only lands on the same storage when
   the base fields are the first members. (Appending the base fields, the
   previous behaviour, made that cast read the derived's own fields.) */
void cmc_shape_inherit(const char *dst, const char *src) {
    CmcShape *d = NULL, *s = NULL;
    for (int i = 0; i < g_shapes.n; i++) {
        if (!s && strcmp(g_shapes.shapes[i].name, src) == 0) s = &g_shapes.shapes[i];
        if (!d && strcmp(g_shapes.shapes[i].name, dst) == 0) d = &g_shapes.shapes[i];
    }
    if (!d || !s) return;
    const char *nm[32]; CmcType ty[32]; const char *sh[32];
    int n = 0;
    for (int j = 0; j < s->nfields && n < 32; j++) {
        nm[n] = s->field_names[j]; ty[n] = s->field_types[j]; sh[n] = s->field_shapes[j]; n++;
    }
    for (int j = 0; j < d->nfields && n < 32; j++) {
        int dup = 0;
        for (int k = 0; k < s->nfields; k++)
            if (strcmp(s->field_names[k], d->field_names[j]) == 0) { dup = 1; break; }
        if (!dup) { nm[n] = d->field_names[j]; ty[n] = d->field_types[j]; sh[n] = d->field_shapes[j]; n++; }
    }
    for (int j = 0; j < n; j++) {
        d->field_names[j] = nm[j]; d->field_types[j] = ty[j]; d->field_shapes[j] = sh[j];
    }
    d->nfields = n;
}

/* Reorder a shape's fields to match JS property insertion order (spread
   sources first, then literal props). Kinds/names travel with the field. */
void cmc_shape_reorder(const char *struct_name, const char **order, int n) {
    for (int i = 0; i < g_shapes.n; i++) {
        if (strcmp(g_shapes.shapes[i].name, struct_name) != 0) continue;
        const char *oldn[32]; CmcType oldt[32];
        int on = g_shapes.shapes[i].nfields;
        for (int j = 0; j < on && j < 32; j++) { oldn[j] = g_shapes.shapes[i].field_names[j]; oldt[j] = g_shapes.shapes[i].field_types[j]; }
        int w = 0;
        for (int j = 0; j < n && w < 32; j++) {
            for (int k = 0; k < on && k < 32; k++) {
                if (strcmp(oldn[k], order[j]) == 0) {
                    g_shapes.shapes[i].field_names[w] = oldn[k];
                    g_shapes.shapes[i].field_types[w] = oldt[k];
                    w++; break;
                }
            }
        }
        /* Fields that were added dynamically (o.x = 1) are not part of the
         * literal's insertion order: keep them (and their current type)
         * instead of dropping them from the shape. */
        for (int k = 0; k < on && w < 32; k++) {
            int listed = 0;
            for (int j = 0; j < n; j++) if (strcmp(oldn[k], order[j]) == 0) { listed = 1; break; }
            if (listed) continue;
            g_shapes.shapes[i].field_names[w] = oldn[k];
            g_shapes.shapes[i].field_types[w] = oldt[k];
            w++;
        }
        g_shapes.shapes[i].nfields = w;
        return;
    }
}

/* ------------------------- type inference ------------------------- */
CmcType cmc_type_of(CmcCtx *ctx, CmcEnv *env, CmcNode *n) {
    if (!n) return CT_UNKNOWN;
    switch (n->kind) {
        case N_NUM:    return (n->num == (long long)n->num) ? CT_INT : CT_DOUBLE;
        case N_BIGINT: return CT_INT64;
        case N_STR:    return n->is_regex ? CT_MOCHI_VAL : CT_STR;
        case N_BOOL:   return CT_BOOL;
        case N_NULL:   return CT_NULL;
        case N_UNDEF:  return CT_UNDEF;
        case N_THIS:   return CT_MOCHI_VAL;
        case N_IDENT: {
            CmcSym *s = cmc_env_lookup(env, n->name);
            return s ? s->type : CT_MOCHI_VAL;
        }
        case N_MEMBER: {
                    CmcType ot = cmc_type_of(ctx, env, n->obj);
                    if (n->computed) {
                        /* A runtime key on an ARRAY is an index; on a STRING it is
                         * charAt (a string). On an OBJECT it is a dynamic property
                         * read, which the shape's get helper boxes into a mochi_val:
                         * typing it as the static field's C type would print the value
                         * with the wrong printf verb (and compile-fail on typed args).
                         * Only as a CALL target it is a stored-function call. */
                        if (ot == CT_ARR) return CT_MOCHI_VAL;
                        if (ot == CT_STR && !(n->third && n->third->kind == N_CALL)) return CT_STR;
                        return CT_MOCHI_VAL;
                    }
            const char *prop = n->prop ? n->prop->name : "";
            if (ot == CT_ARR && strcmp(prop, "length") == 0) return CT_INT;
                        if (ot == CT_STR && strcmp(prop, "length") == 0) return CT_INT;
                        /* any other property on a typed string/array is a METHOD VALUE:
                         * emit_member_field boxes it (mochi_method_value), so typing the
                         * read as CT_STR/CT_ARR types the C variable `const char *` and
                         * `var sm = "abc".split;` then fails to compile when sm is
                         * called. Keep the inferred type equal to what is emitted. */
                        if (ot == CT_STR) return CT_MOCHI_VAL;
            if (ot == CT_OBJ) {
                /* look up symbol for struct */
                if (n->obj->kind == N_IDENT) {
                    CmcSym *s = cmc_env_lookup(env, n->obj->name);
                    if (s && s->struct_name) {
                        for (int i = 0; i < g_shapes.n; i++) {
                            if (strcmp(g_shapes.shapes[i].name, s->struct_name) == 0) {
                                for (int j = 0; j < g_shapes.shapes[i].nfields; j++) {
                                    if (strcmp(g_shapes.shapes[i].field_names[j], cmc_field_ident(prop)) == 0)
                                        return g_shapes.shapes[i].field_types[j];
                                }
                            }
                        }
                    }
                }
                return CT_MOCHI_VAL;
            }
            return CT_MOCHI_VAL;
        }
        case N_CALL: {
            CmcNode *callee = n->obj;
            if (callee->kind == N_IDENT) {
                const char *nm = callee->name;
                if (strcmp(nm, "parseInt") == 0 || strcmp(nm, "parseFloat") == 0 ||
                    strcmp(nm, "Number") == 0 || strcmp(nm, "isNaN") == 0 ||
                    strcmp(nm, "isFinite") == 0) return CT_DOUBLE;
                if (strcmp(nm, "String") == 0) return CT_STR;
                if (strcmp(nm, "Boolean") == 0) return CT_BOOL;
                if (n->nargs >= 3 && n->args[2] && n->args[2]->kind == N_STR) {
                    CmcType ret, at[16]; int na = 0;
                    if ((strcmp(nm, "ffi") == 0 || strcmp(nm, "callOnce") == 0) &&
                        cmc_ffi_parse_sig(n->args[2]->str, &ret, at, 16, &na))
                        return ret == CT_VOID ? CT_INT : ret;
                    if ((strcmp(nm, "ffiGet") == 0 || strcmp(nm, "ffiSet") == 0) &&
                        cmc_ffi_parse_type(n->args[2]->str, &ret))
                        return ret;
                }
                CmcSym *s = cmc_env_lookup(env, nm);
                if (s && s->kind == SYM_FUNC) return s->type;
                /* a variable/param used as a callee is a boxed callable */
                if (s && (s->kind == SYM_LOCAL || s->kind == SYM_PARAM)) return CT_MOCHI_VAL;
                return CT_UNKNOWN;
            }
            if (callee->kind == N_MEMBER) {
                CmcType ot = cmc_type_of(ctx, env, callee->obj);
                const char *prop = callee->prop ? callee->prop->name : "";
                if (ot == CT_ARR) {
                                    if (strcmp(prop, "push") == 0 || strcmp(prop, "pop") == 0 ||
                                        strcmp(prop, "length") == 0) return CT_INT;
                                    if (strcmp(prop, "join") == 0) return CT_STR;
                                    /* array-returning methods: the result stays an array, so a
                                     * `var d = a.map(...)` binding must print with inspect() */
                                    if (strcmp(prop, "map") == 0 || strcmp(prop, "filter") == 0 ||
                                        strcmp(prop, "slice") == 0 || strcmp(prop, "concat") == 0 ||
                                        strcmp(prop, "flat") == 0 || strcmp(prop, "splice") == 0 ||
                                        strcmp(prop, "reverse") == 0 || strcmp(prop, "sort") == 0 ||
                                        strcmp(prop, "fill") == 0) return CT_ARR;
                                    if (strcmp(prop, "some") == 0 || strcmp(prop, "every") == 0 ||
                                                            strcmp(prop, "includes") == 0) return CT_BOOL;
                                                        if (strcmp(prop, "findIndex") == 0 || strcmp(prop, "indexOf") == 0 ||
                                                            strcmp(prop, "lastIndexOf") == 0) return CT_INT;
                                }
                if (ot == CT_STR) {
                    if (strcmp(prop, "indexOf") == 0 || strcmp(prop, "includes") == 0 ||
                        strcmp(prop, "startsWith") == 0) return CT_INT;
                    if (strcmp(prop, "split") == 0 || strcmp(prop, "match") == 0) return CT_ARR;
                    return CT_STR;
                }
            }
            return CT_MOCHI_VAL;
        }
        case N_BIN: {
            if (n->op == TK_PLUS) {
                CmcType l = cmc_type_of(ctx, env, n->lhs);
                CmcType r = cmc_type_of(ctx, env, n->rhs);
                if (l == CT_STR || r == CT_STR) return CT_STR;
                return promote(l, r);
            }
            if (n->op == TK_SLASH) return CT_DOUBLE;
            if (n->op == TK_PERCENT) return CT_INT;
            if (n->op == TK_EQEQ || n->op == TK_EQEQEQ || n->op == TK_NE || n->op == TK_NEEQ ||
                n->op == TK_LT || n->op == TK_LE || n->op == TK_GT || n->op == TK_GE) return CT_BOOL;
            if (n->op == TK_ANDAND || n->op == TK_OROR || n->op == TK_NULLISH)
                return promote(cmc_type_of(ctx, env, n->lhs), cmc_type_of(ctx, env, n->rhs));
            return CT_INT;
        }
        case N_UNARY:
            if (n->op == TK_TYPEOF) return CT_STR;
            if (n->op == TK_NOT || n->op == TK_TILDE) return CT_INT;
            return cmc_type_of(ctx, env, n->lhs);
        case N_ASSIGN:
            return n->rhs ? cmc_type_of(ctx, env, n->rhs) : cmc_type_of(ctx, env, n->lhs);
        case N_UPDATE:
            return cmc_type_of(ctx, env, n->lhs);
        case N_COND:
            return promote(cmc_type_of(ctx, env, n->rhs), cmc_type_of(ctx, env, n->third));
        case N_ARR:  return CT_ARR;
        case N_OBJ:  return CT_OBJ;
        case N_TEMPLATE: return CT_STR;
        case N_SEQ:  return n->nstmts ? cmc_type_of(ctx, env, n->stmts[n->nstmts - 1]) : CT_UNDEF;
        case N_NULLISH:
            return promote(cmc_type_of(ctx, env, n->lhs), cmc_type_of(ctx, env, n->rhs));
        default: return CT_UNKNOWN;
    }
}

/* ------------------------- escape analysis ------------------------- */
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

/* ------------------------- module resolution ------------------------- */
static int cmc_file_exists(const char *path) {
    FILE *f;
    if (!path || !*path) return 0;
    f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

static char *cmc_path_join(CmcArena *a, const char *lhs, const char *rhs) {
    size_t n, m;
    char *out;
    if (!lhs || !*lhs) return cmc_arena_strndup(a, rhs, strlen(rhs));
    n = strlen(lhs); m = strlen(rhs);
    out = (char *)cmc_arena_alloc(a, n + m + 2);
    memcpy(out, lhs, n);
    if (lhs[n-1] != '/' && lhs[n-1] != '\\') out[n++] = '/';
    memcpy(out + n, rhs, m + 1);
    return out;
}

/* Minimal JSON string-field reader (enough for package.json/manifest.json). */
static char *cmc_json_field(CmcArena *a, const char *path, const char *key) {
    FILE *f = fopen(path, "rb");
    char *buf, *pat, *found;
    long sz;
    size_t i, j;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return NULL; }
    buf = (char *)cmc_arena_alloc(a, (size_t)sz + 1);
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); return NULL; }
    buf[sz] = 0;
    fclose(f);
    pat = (char *)cmc_arena_alloc(a, strlen(key) + 3);
    snprintf(pat, strlen(key) + 3, "\"%s\"", key);
    found = strstr(buf, pat);
    if (!found) return NULL;
    i = (size_t)(found - buf) + strlen(pat);
    while (i < (size_t)sz && buf[i] != ':') i++;
    while (i < (size_t)sz && (buf[i] == ':' || buf[i] == ' ' || buf[i] == '\t' || buf[i] == '\r' || buf[i] == '\n')) i++;
    if (i >= (size_t)sz || buf[i] != '"') return NULL;
    i++;
    j = i;
    while (j < (size_t)sz && buf[j] != '"') {
        if (buf[j] == '\\' && j + 1 < (size_t)sz) j++;
        j++;
    }
    return cmc_arena_strndup(a, buf + i, j - i);
}

static const char *cmc_try_path(CmcCtx *ctx, const char *path) {
    if (cmc_file_exists(path)) return cmc_arena_strndup(ctx->arena, path, strlen(path));
    return NULL;
}

static const char *cmc_try_dir_module(CmcCtx *ctx, const char *dir, const char *spec) {
    static const char *suff[] = {".js", ".mjs", ".cjs", ".json", ""};
    const char *roots[] = {"node_modules", "mochi_modules", NULL};
    int r, i;
    for (r = 0; roots[r]; r++) {
        const char *pkg = cmc_path_join(ctx->arena, dir, roots[r]);
        pkg = cmc_path_join(ctx->arena, pkg, spec);
        for (i = 0; i < (int)(sizeof(suff) / sizeof(suff[0])); i++) {
            const char *cand = pkg;
            if (*suff[i]) cand = cmc_path_join(ctx->arena, pkg, suff[i]);
            {
                const char *p = cmc_try_path(ctx, cand);
                if (p) return p;
            }
        }
        {
            const char *pj = cmc_path_join(ctx->arena, pkg, "package.json");
            if (cmc_file_exists(pj)) {
                static const char *fields[] = {"main", "module", "entry", "output", NULL};
                int k;
                for (k = 0; fields[k]; k++) {
                    char *rel = cmc_json_field(ctx->arena, pj, fields[k]);
                    const char *cand;
                    if (!rel || !*rel) continue;
                    cand = cmc_path_join(ctx->arena, pkg, rel);
                    {
                        const char *p = cmc_try_path(ctx, cand);
                        if (p) return p;
                    }
                    cand = cmc_path_join(ctx->arena, cand, "index.js");
                    {
                        const char *p = cmc_try_path(ctx, cand);
                        if (p) return p;
                    }
                }
            }
        }
        {
            const char *cand = cmc_path_join(ctx->arena, pkg, "index.js");
            const char *p = cmc_try_path(ctx, cand);
            if (p) return p;
        }
    }
    return NULL;
}

const char *cmc_canon_module(CmcCtx *ctx, const char *spec) {
    int i;
    if (!ctx || !spec) return spec;
    for (i = 0; i < ctx->naliases; i++)
        if (ctx->aliases[i].spec && !strcmp(ctx->aliases[i].spec, spec))
            return ctx->aliases[i].id;
    return cmc_resolve_module(ctx, spec);
}

const char *cmc_resolve_module(CmcCtx *ctx, const char *spec) {
    const char *base, *p, *suff[] = {".js", ".mjs", ".cjs", ".json", ""};
    char *cand;
    int i;
    if (!ctx || !spec || !*spec) return spec;
    if (spec[0] == '/' || spec[0] == '\\' || (spec[0] && spec[1] == ':'))
        base = "";
    else
        base = ctx->module_dir ? ctx->module_dir : ".";

    for (i = 0; i < (int)(sizeof(suff) / sizeof(suff[0])); i++) {
        cand = cmc_path_join(ctx->arena, base, spec);
        if (*suff[i]) cand = cmc_path_join(ctx->arena, cand, suff[i]);
        p = cmc_try_path(ctx, cand);
        if (p) return p;
    }
    for (i = 0; i < 2; i++) {
        const char *mf = i ? "manifest.json" : "package.json";
        cand = cmc_path_join(ctx->arena, base, spec);
        cand = cmc_path_join(ctx->arena, cand, mf);
        if (cmc_file_exists(cand)) {
            static const char *fields[] = {"main", "module", "entry", "output", "native_entry", NULL};
            int k;
            for (k = 0; fields[k]; k++) {
                char *rel = cmc_json_field(ctx->arena, cand, fields[k]);
                const char *dir;
                size_t n;
                if (!rel || !*rel) continue;
                n = strlen(cand);
                dir = cmc_arena_strndup(ctx->arena, cand, n);
                while (n > 0 && dir[n-1] != '/' && dir[n-1] != '\\') n--;
                if (n) ((char *)dir)[n-1] = 0;
                cand = cmc_path_join(ctx->arena, dir, rel);
                p = cmc_try_path(ctx, cand);
                if (p) return p;
            }
        }
    }
    if (ctx->manifest && cmc_file_exists(ctx->manifest)) {
        static const char *fields[] = {"entry", "output", "native_entry", "main", NULL};
        int k;
        for (k = 0; fields[k]; k++) {
            char *rel = cmc_json_field(ctx->arena, ctx->manifest, fields[k]);
            if (!rel || !*rel) continue;
            p = cmc_try_path(ctx, rel);
            if (p) return p;
        }
    }
    /* upward node_modules / mochi_modules walk, like Node/mochinode */
    {
        char *dir = cmc_arena_strndup(ctx->arena, base ? base : ".", strlen(base ? base : "."));
        for (;;) {
            p = cmc_try_dir_module(ctx, dir, spec);
            if (p) return p;
            {
                size_t n = strlen(dir);
                while (n > 0 && dir[n-1] != '/' && dir[n-1] != '\\') n--;
                if (n == 0) break;
                n--;
                while (n > 0 && dir[n-1] != '/' && dir[n-1] != '\\') n--;
                if (n == 0) { dir[0] = '.'; dir[1] = 0; break; }
                dir[n] = 0;
            }
        }
    }
    return spec;
}
