/*
 * cmochicode_rt.h — micro runtime for cmochicode-generated C (<150 lines).
 *
 * The ONLY things a generated program borrows from a runtime are:
 *   - a memory allocator (CMC_ALLOC / CMC_FREE): host GC/arena when
 *     -DCMC_WITH_MOCHIBERRY, otherwise plain malloc/free.
 *   - small tagged-value + dynamic-array helpers for heterogeneous data.
 * Everything else is lowered to plain C99 (puts/printf, structs, math).
 *
 * LICENSE: MIT
 */
#ifndef CMOCHICODE_RT_H
#define CMOCHICODE_RT_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <setjmp.h>
#ifdef _WIN32
#include <windows.h>
#else
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <time.h>
#endif

#ifdef CMC_WITH_MOCHIBERRY
#include "mbjs_alloc.h"
#define CMC_ALLOC(sz) mbjs_gc_alloc((sz))
#define CMC_FREE(p)   ((void)(p))      /* owned by host GC / arena */
#else
#define CMC_ALLOC(sz) malloc((sz))
#define CMC_FREE(p)   free((p))
#endif

/* ---------- exceptions: setjmp/longjmp unwinding ---------- */
/* A throw longjmps to the innermost live try frame; the caught message is
 * copied into a static buffer so it survives the unwind (the throwing frame
 * is gone). Uncaught throws print and exit. */
typedef jmp_buf MochiJmpBuf;   /* jmp_buf is an array type; keep it as one */
/* The jump primitives. MSVCRT's longjmp() UNWINDS (RtlUnwindEx) on the way to
 * the target frame, and that unwind crashes on x64 whenever the target frame
 * was reached through inlined code - the inlined frame's unwind records do not
 * describe the real stack, so RtlVirtualUnwind walks into garbage (observed:
 * a SIGSEGV inside ntdll!RtlVirtualUnwind, non-deterministic per ASLR run).
 * Plain C has no destructors and no SEH handlers to run, so unwinding is pure
 * cost: __builtin_longjmp() jumps straight to the saved context with no unwind
 * at all. Verified: 12/12 deterministic runs instead of ~2/12. */
#if defined(__GNUC__) && (!defined(__clang__) || __has_builtin(__builtin_longjmp))
#define cmc_setjmp(jb)  __builtin_setjmp((jb))
#define mochi_longjmp(jb) __builtin_longjmp((void *)(jb), 1)
#else
#define cmc_setjmp(jb)  setjmp((jb))
#define mochi_longjmp(jb) longjmp((jb), 1)
#endif
#define MOCHI_TRY_MAX 32
static MochiJmpBuf *mochi_try_stack[MOCHI_TRY_MAX];
static int mochi_try_depth = 0;
static char mochi_thrown_buf[512];
static const char *mochi_last_thrown = 0;
/* Register/unregister the try frame. The setjmp itself MUST live in the same
 * function as the try body (a longjmp into a returned frame is UB), so the
 * generated code calls setjmp inline and only registers the buffer here. */
static void mochi_try_push(MochiJmpBuf *jb) {
    if (mochi_try_depth < MOCHI_TRY_MAX) mochi_try_stack[mochi_try_depth++] = jb;
}
static void mochi_try_pop(void) { if (mochi_try_depth > 0) mochi_try_depth--; }
static void mochi_throw(const char *msg) {
    if (!msg) msg = "";
    strncpy(mochi_thrown_buf, msg, sizeof(mochi_thrown_buf) - 1);
    mochi_thrown_buf[sizeof(mochi_thrown_buf) - 1] = 0;
    mochi_last_thrown = mochi_thrown_buf;
    if (mochi_try_depth > 0) {
        MochiJmpBuf *target = mochi_try_stack[mochi_try_depth - 1];
        mochi_longjmp(*target);
    }
    fprintf(stderr, "Exception: %s\n", mochi_thrown_buf);
    exit(1);
}

/* ---------- tagged value + dynamic array ---------- */
typedef struct { unsigned char t; double n; const char *s; void *p; } mochi_val;
static inline const char *mochi_val_str(mochi_val v);
static mochi_val mochi_undef(void);
static mochi_val mochi_last_thrown_value;
/* ---------- first-class function values ---------- */
typedef mochi_val (*mochi_fn_ptr)(int argc, mochi_val *argv, void *env);
#define CMC_FN_MAGIC 0x4d434646u
typedef struct MochiMapEntry MochiMapEntry;
typedef struct { MochiMapEntry *head; MochiMapEntry *tail; size_t len; } mochi_map;
typedef struct { unsigned magic; mochi_fn_ptr fn; void *env; const char *name; mochi_map *props; } mochi_fnrec;
#define CMC_FN_CACHE_MAX 128
typedef struct { mochi_fn_ptr fn; void *env; mochi_val v; } CmcFnCache;
static CmcFnCache cmc_fn_cache[CMC_FN_CACHE_MAX];
static int cmc_fn_cache_n = 0;
static mochi_val mochi_fn_box_n(mochi_fn_ptr fn, void *env, const char *name) {
    for (int i = 0; i < cmc_fn_cache_n; i++)
        if (cmc_fn_cache[i].fn == fn && cmc_fn_cache[i].env == env) return cmc_fn_cache[i].v;
    mochi_fnrec *r = (mochi_fnrec *)CMC_ALLOC(sizeof(mochi_fnrec));
    r->magic = CMC_FN_MAGIC; r->fn = fn; r->env = env; r->name = name;
    r->props = NULL;
    mochi_val v; v.t = 5; v.n = 0; v.s = NULL; v.p = r;
    if (cmc_fn_cache_n < CMC_FN_CACHE_MAX)
        cmc_fn_cache[cmc_fn_cache_n++] = (CmcFnCache){ fn, env, v };
    return v;
}
static mochi_val mochi_fn_box(mochi_fn_ptr fn, void *env) {
    return mochi_fn_box_n(fn, env, NULL);
}
static mochi_val mochi_call(mochi_val v, int argc, mochi_val *argv) {
    if (v.t == 5 && v.p && ((mochi_fnrec *)v.p)->magic == CMC_FN_MAGIC)
        return ((mochi_fnrec *)v.p)->fn(argc, argv, ((mochi_fnrec *)v.p)->env);
    fprintf(stderr, "TypeError: not a function\n");
    return mochi_undef();
}
static mochi_val mochi_undef(void);
static inline int mochi_val_strict_eq(mochi_val a, mochi_val b);
/* ---------- dynamic `this` binding ---------- */
#define CMC_THIS_MAX 32
static mochi_val mochi_this_stack[CMC_THIS_MAX];
static int mochi_this_depth = 0;
static mochi_val mochi_this(void) {
    return mochi_this_depth > 0 ? mochi_this_stack[mochi_this_depth - 1] : mochi_undef();
}
static void mochi_push_this(mochi_val v) {
    if (mochi_this_depth < CMC_THIS_MAX) mochi_this_stack[mochi_this_depth++] = v;
}
static void mochi_pop_this(void) { if (mochi_this_depth > 0) mochi_this_depth--; }
/* ---------- dynamic string-key map (overflow storage) ---------- */
/* A shape object may need to hold keys that were only ever written through a
 * runtime expression (obj[k] = v): the static struct fields are checked
 * first, then this lazily-allocated map keeps the rest. */
struct MochiMapEntry { const char *key; mochi_val val; struct MochiMapEntry *next; };
/* a Map stores its entries in the module's own map, which also carries the
 * internal `__name` / `__proto` properties - those are not JS entries, so
 * `size` counts only user keys. */
static double mochi_map_user_size(mochi_map *m) {
    if (!m) return 0;
    double n = 0;
    for (MochiMapEntry *e = m->head; e; e = e->next)
        if (e->key && e->key[0] != '_') n += 1;
    return n;
}
static const char *mochi_map_strdup(const char *s) {
    size_t n = strlen(s) + 1; char *d = (char *)CMC_ALLOC(n); memcpy(d, s, n); return d;
}
static mochi_map *mochi_map_new(void) {
    mochi_map *m = (mochi_map *)CMC_ALLOC(sizeof(mochi_map));
    m->head = NULL; m->tail = NULL; m->len = 0; return m;
}
static mochi_val mochi_map_get(mochi_map *m, const char *k) {
    for (MochiMapEntry *e = m->head; e; e = e->next)
        if (strcmp(e->key, k) == 0) return e->val;
    return mochi_undef();
}
static int mochi_map_has(mochi_map *m, const char *k) {
    for (MochiMapEntry *e = m->head; e; e = e->next)
        if (strcmp(e->key, k) == 0) return 1;
    return 0;
}
static void mochi_map_set(mochi_map *m, const char *k, mochi_val v) {
    if (!k) return;
    for (MochiMapEntry *e = m->head; e; e = e->next)
        if (strcmp(e->key, k) == 0) { e->val = v; return; }
    MochiMapEntry *e = (MochiMapEntry *)CMC_ALLOC(sizeof(MochiMapEntry));
    e->key = mochi_map_strdup(k); e->val = v; e->next = NULL;
    if (m->tail) m->tail->next = e; else m->head = e;
    m->tail = e; m->len++;
}
static void mochi_map_del(mochi_map *m, const char *k) {
    MochiMapEntry *prev = NULL, *e = m->head;
    while (e) {
        if (strcmp(e->key, k) == 0) {
            if (prev) prev->next = e->next; else m->head = e->next;
            if (m->tail == e) m->tail = prev;
            m->len--; return;
        }
        prev = e; e = e->next;
    }
}
static size_t mochi_map_len(mochi_map *m) { return m ? m->len : 0; }

/* ---------- module-shaped dynamic objects ---------- */
/* Node/mochi module values and unresolved external values are represented as
 * boxed CmcModule objects so arbitrary property reads/writes and method calls
 * lower to valid C instead of a bogus struct-field access. */
typedef struct CmcModule { unsigned magic; mochi_map *map; } CmcModule;
#define CMC_MODULE_MAGIC 0x4d434d44u
static int mochi_is_module(mochi_val v) {
    return v.t == 5 && v.p && ((CmcModule *)v.p)->magic == CMC_MODULE_MAGIC;
}
static int mochi_is_fn(mochi_val v) {
    return v.t == 5 && v.p && ((mochi_fnrec *)v.p)->magic == CMC_FN_MAGIC;
}
extern CmcModule *cmc_runtime_current(void);
extern CmcModule *cmc_runtime_require(const char *id);
static CmcModule *mochi_module_new(void) {
    CmcModule *m = (CmcModule *)CMC_ALLOC(sizeof(CmcModule));
    m->magic = CMC_MODULE_MAGIC;
    m->map = mochi_map_new();
    return m;
}
static mochi_val mochi_module_get(CmcModule *m, const char *k) {
    if (!m) return mochi_undef();
    if (!m->map) m->map = mochi_map_new();
    return mochi_map_get(m->map, k);
}
static void mochi_module_set(CmcModule *m, const char *k, mochi_val v) {
    if (!m) return;
    if (!m->map) m->map = mochi_map_new();
    mochi_map_set(m->map, k, v);
}
/* adapters let statically shaped C structs act as dynamic JS objects */
#define CMC_OBJ_ADAPTER_MAX 128
typedef struct { void *ptr; CmcModule *adapter; } CmcObjAdapter;
static CmcObjAdapter cmc_obj_adapters[CMC_OBJ_ADAPTER_MAX];
static int cmc_obj_adapter_n = 0;
static CmcModule *mochi_obj_adapter(void *ptr, int create) {
    if (!ptr) return NULL;
    for (int i = 0; i < cmc_obj_adapter_n; i++)
        if (cmc_obj_adapters[i].ptr == ptr) return cmc_obj_adapters[i].adapter;
    if (!create || cmc_obj_adapter_n >= CMC_OBJ_ADAPTER_MAX) return NULL;
    CmcModule *m = mochi_module_new();
    cmc_obj_adapters[cmc_obj_adapter_n].ptr = ptr;
    cmc_obj_adapters[cmc_obj_adapter_n].adapter = m;
    cmc_obj_adapter_n++;
    return m;
}
static void mochi_obj_adapter_set(void *ptr, const char *k, mochi_val v) {
    CmcModule *m = mochi_obj_adapter(ptr, 1);
    if (m) mochi_module_set(m, k, v);
}
static void mochi_throw_value(mochi_val v) {
    mochi_last_thrown_value = v;
    const char *msg = mochi_val_str(v);
    if (mochi_is_module(v)) {
        mochi_val mv = mochi_module_get((CmcModule *)v.p, "message");
        if (mv.t == 1 && mv.s) msg = mv.s;
    }
    mochi_throw(msg);
}
static mochi_val mochi_module_call(CmcModule *m, const char *k, int argc, mochi_val *argv) {
    mochi_val f = mochi_module_get(m, k);
    if (f.t == 5 && f.p) return mochi_call(f, argc, argv);
    return mochi_undef();
}
static mochi_val mochi_json_val_str(const char *s) {
    mochi_val x; x.t = 1; x.n = 0; x.s = s; x.p = 0; return x;
}
static mochi_val mochi_json_val_num(double n) {
    mochi_val x; x.t = 0; x.n = n; x.s = 0; x.p = 0; return x;
}
static CmcModule *mochi_json_parse(const char *src);
static const char *mochi_json_stringify(CmcModule *m);
static inline const char *mochi_val_str(mochi_val v);
typedef struct { int len, cap; mochi_val *items; } mochi_array;
static mochi_array *mochi_array_new(void);
static void mochi_array_push(mochi_array *a, mochi_val v);
static mochi_val mochi_arr_box(mochi_array *a);
static inline const char *mochi_array_json(mochi_array *a);
static inline mochi_val mochi_num(double v);
__attribute__((noinline)) static mochi_val mochi_str(const char *v);   /* see noinline comment at definition */
static inline mochi_val mochi_arr_box(mochi_array *a);
static inline double mochi_val_num(mochi_val v);
static inline const char *mochi_substring(const char *s, int st, int en);
static inline int mochi_index_of(const char *s, const char *needle, int from);
static inline mochi_array *mochi_split(const char *s, const char *sep);
static mochi_val mochi_array_get(mochi_array *a, int i);
static mochi_array *mochi_arr_or_empty(mochi_val v);
static inline mochi_array *mochi_array_slice(mochi_array *a, int s, int e);
static inline void mochi_array_push(mochi_array *a, mochi_val v);
static inline mochi_array *mochi_array_reverse(mochi_array *a);
static inline mochi_val mochi_array_shift(mochi_array *a);
static inline void mochi_array_unshift(mochi_array *a, mochi_val v);
static inline mochi_array *mochi_array_splice(mochi_array *a, int start, int del, mochi_array *ins);
static inline mochi_array *mochi_array_fill(mochi_array *a, mochi_val v, int s, int e);
static inline int mochi_array_index_of_val(mochi_array *a, mochi_val v);
static inline int mochi_array_includes_val(mochi_array *a, mochi_val v);
static inline const char *mochi_array_join(mochi_array *a, const char *sep);
static inline void mochi_array_set(mochi_array *a, int i, mochi_val v);
static mochi_val mochi_method_value(mochi_val v, const char *k);
/* Recursively flatten `v` into `dst` for Array.prototype.flat(depth). */
static void cmc_flat_into(mochi_array *dst, mochi_val v, int depth);
static inline int mochi_val_is_nullish(mochi_val v);
static inline int mochi_val_is_undef(mochi_val v);
static inline int mochi_val_is_null(mochi_val v);
static inline int mochi_val_is_num(mochi_val v);
static inline int mochi_val_is_str(mochi_val v);
static inline int mochi_val_is_bool(mochi_val v);
static inline int mochi_val_is_array(mochi_val v);
static inline int mochi_val_is_fn(mochi_val v);
static inline int mochi_val_is_obj(mochi_val v);
static inline int mochi_val_bool(mochi_val v);
static inline const char *mochi_val_typeof(mochi_val v);
static inline mochi_val mochi_bool(int b);
static inline mochi_val mochi_obj_box(void *o);
static mochi_val mochi_builtin_obj(const char *name);
static void cmc_flat_into(mochi_array *dst, mochi_val v, int depth) {
    if (depth <= 0) { mochi_array_push(dst, v); return; }
    if (mochi_val_is_array(v)) {
        mochi_array *src = mochi_arr_or_empty(v);
        for (int i = 0; i < src->len; i++) cmc_flat_into(dst, src->items[i], depth - 1);
        return;
    }
    mochi_array_push(dst, v);
}
static mochi_val mochi_val_get(mochi_val v, const char *k);
static mochi_val mochi_num_tofixed_shim(int argc, mochi_val *argv, void *env);
/* Promise combinators under the synchronous-thenable model used by this
 * backend: Promise.resolve(v) lowers to v itself and `.then(cb)` calls
 * cb(value) immediately (emit_expr.c), so Promise.all([p1,p2]) must resolve
 * to the array [p1,p2] — a real Promise object would never be inspected by
 * the synchronous .then. race/any take the first element; allSettled wraps
 * every element in {status:"fulfilled", value:v}. */
static mochi_val mochi_promise_all(mochi_val iter) {
    if (mochi_val_is_array(iter)) return iter;
    return mochi_arr_box(mochi_array_new());   /* non-array iterable: empty */
}
static mochi_val mochi_promise_first(mochi_val iter) {
    if (mochi_val_is_array(iter)) {
        mochi_array *a = mochi_arr_or_empty(iter);
        if (a->len > 0) return mochi_array_get(a, 0);
    }
    return mochi_undef();
}
static mochi_val mochi_promise_all_settled(mochi_val iter) {
    mochi_array *a = mochi_val_is_array(iter) ? mochi_arr_or_empty(iter) : NULL;
    mochi_array *out = mochi_array_new();
    for (int i = 0; a && i < a->len; i++) {
        CmcModule *m = mochi_module_new();
        mochi_module_set(m, "status", mochi_str("fulfilled"));
        mochi_module_set(m, "value", mochi_array_get(a, i));
        mochi_array_push(out, mochi_obj_box(m));
    }
    return mochi_arr_box(out);
}
static mochi_val mochi_invoke(mochi_val fn, mochi_val self, int argc, mochi_val *argv) {
    mochi_push_this(self);
    mochi_val r = mochi_call(fn, argc, argv);
    mochi_pop_this();
    return r;
}
static mochi_val mochi_dyn_call(mochi_val v, const char *k, int argc, mochi_val *argv) {
    if (mochi_is_module(v)) {
        CmcModule *m = (CmcModule *)v.p;
        mochi_val nv = mochi_module_get(m, "__name");
        const char *nm = nv.t == 1 ? nv.s : "";
        if (!strcmp(nm, "console") && !strcmp(k, "log")) {
            for (int i = 0; i < argc; i++) {
                if (i) fputc(' ', stdout);
                fputs(mochi_val_str(argv[i]), stdout);
            }
            fputc('\n', stdout);
            return mochi_undef();
        }
        if (!strcmp(nm, "Map")) {
            if (!strcmp(k, "set") && argc >= 2) {
                mochi_module_set(m, mochi_val_str(argv[0]), argv[1]);
                return v;
            }
            if (!strcmp(k, "get") && argc >= 1) return mochi_module_get(m, mochi_val_str(argv[0]));
            if (!strcmp(k, "has") && argc >= 1)
                return mochi_bool(mochi_map_has(m->map, mochi_val_str(argv[0])));
            if (!strcmp(k, "size")) return mochi_num(mochi_map_user_size(m->map));
            if (!strcmp(k, "delete") && argc >= 1) {
                int was = mochi_map_has(m->map, mochi_val_str(argv[0]));
                mochi_module_set(m, mochi_val_str(argv[0]), mochi_undef());
                return mochi_bool(was);
            }
        }
        if (!strcmp(nm, "Set")) {
            mochi_val iv = mochi_module_get(m, "__items");
            mochi_array *sa = (iv.t == 4 && iv.p) ? (mochi_array *)iv.p : NULL;
            if (!strcmp(k, "has") && argc >= 1) {
                for (int i = 0; sa && i < sa->len; i++)
                    if (mochi_val_strict_eq(sa->items[i], argv[0])) return mochi_bool(1);
                return mochi_bool(0);
            }
            if (!strcmp(k, "add") && argc >= 1) {
                for (int i = 0; sa && i < sa->len; i++)
                    if (mochi_val_strict_eq(sa->items[i], argv[0])) return v;
                if (!sa) { sa = mochi_array_new(); mochi_module_set(m, "__items", mochi_arr_box(sa)); }
                mochi_array_push(sa, argv[0]);
                return v;
            }
            if (!strcmp(k, "delete") && argc >= 1) {
                if (sa) for (int i = 0; i < sa->len; i++)
                    if (mochi_val_strict_eq(sa->items[i], argv[0])) {
                        for (int j = i + 1; j < sa->len; j++) sa->items[j - 1] = sa->items[j];
                        sa->len--;
                        return mochi_bool(1);
                    }
                return mochi_bool(0);
            }
        }
        if (!strcmp(nm, "Promise")) {
            /* the static combinators resolve to plain values under the
             * synchronous-thenable model (see the helpers above) */
            if (!strcmp(k, "resolve") && argc >= 1) return argv[0];
            if (!strcmp(k, "reject") && argc >= 1) return mochi_undef();
            if (!strcmp(k, "all") && argc >= 1) return mochi_promise_all(argv[0]);
            if (!strcmp(k, "race") && argc >= 1) return mochi_promise_first(argv[0]);
            if (!strcmp(k, "any") && argc >= 1) return mochi_promise_first(argv[0]);
            if (!strcmp(k, "allSettled") && argc >= 1) return mochi_promise_all_settled(argv[0]);
        }
        if (!strcmp(nm, "Reflect")) {
            if (!strcmp(k, "has") && argc >= 2) {
                mochi_val o = argv[0], keyv = argv[1];
                const char *key = mochi_val_str(keyv);
                if (mochi_is_module(o) && mochi_map_has(((CmcModule *)o.p)->map, key)) return mochi_bool(1);
                if (mochi_is_fn(o) && ((mochi_fnrec *)o.p)->props &&
                    mochi_map_has(((mochi_fnrec *)o.p)->props, key)) return mochi_bool(1);
                if (o.t == 5 && o.p && !mochi_is_module(o) && !mochi_is_fn(o)) {
                    CmcModule *ad = mochi_obj_adapter(o.p, 0);
                    if (ad && mochi_map_has(ad->map, key)) return mochi_bool(1);
                }
                return mochi_bool(0);
            }
            if (!strcmp(k, "get") && argc >= 2) return mochi_val_get(argv[0], mochi_val_str(argv[1]));
        }
        if (!strcmp(nm, "Array") && !strcmp(k, "from") && argc >= 1) {
            mochi_val src = argv[0];
            if (mochi_is_module(src)) {
                mochi_val iv = mochi_module_get((CmcModule *)src.p, "__items");
                if (iv.t == 4 && iv.p) return iv;
            }
            return mochi_arr_box(mochi_array_slice(mochi_arr_or_empty(src), 0, mochi_arr_or_empty(src)->len));
        }
        mochi_val f = mochi_module_get(m, k);
        if (!mochi_is_fn(f)) {
            mochi_val proto = mochi_module_get(m, "__proto");
            if (mochi_is_module(proto)) f = mochi_module_get((CmcModule *)proto.p, k);
        }
        if (mochi_is_fn(f)) return mochi_invoke(f, v, argc, argv);
        return mochi_undef();
    }
    if (v.t == 4 && v.p) {
        mochi_array *a = (mochi_array *)v.p;
        if (!strcmp(k, "join")) {
            const char *sep = argc > 0 ? mochi_val_str(argv[0]) : ",";
            size_t cap = 64, off = 0;
            for (int i = 0; i < a->len; i++) cap += strlen(mochi_val_str(a->items[i])) + strlen(sep) + 1;
            char *out = (char *)CMC_ALLOC(cap);
            out[0] = 0;
            for (int i = 0; i < a->len && off + 8 < cap; i++) {
                if (i) { size_t n = strlen(sep); memcpy(out + off, sep, n); off += n; }
                const char *s = mochi_val_str(a->items[i]);
                size_t n = strlen(s);
                if (off + n + 1 >= cap) n = cap - off - 1;
                memcpy(out + off, s, n); off += n;
            }
            out[off] = 0;
            return mochi_str(out);
        }
        if (!strcmp(k, "push") && argc > 0) { mochi_array_push(a, argv[0]); return mochi_num(a->len); }
        if (!strcmp(k, "pop") && a->len > 0) return a->items[--a->len];
        /* ---- generic array dispatch ----
         * The compiler emits a direct `a.map(cb)` as an inline loop at the call
         * site, but a method captured as a VALUE (`var m = a.map; m(cb)`, or a
         * callback that calls back into the array) arrives here through its
         * method box. Both paths must agree with node: the callback gets
         * (value, index, array), short-circuiters stop early, mutators mutate
         * in place, and unknown names stay silent-undefined (never a crash). */
        if (!strcmp(k, "shift")) return mochi_array_shift(a);
        if (!strcmp(k, "reverse")) { mochi_array_reverse(a); return v; }
        if (!strcmp(k, "unshift")) {
            mochi_array *t = mochi_array_new();
            for (int i = 0; i < argc; i++) mochi_array_push(t, argv[i]);
            for (int i = 0; i < a->len; i++) mochi_array_push(t, a->items[i]);
            a->len = 0;
            for (int i = 0; i < t->len; i++) mochi_array_push(a, t->items[i]);
            return mochi_num((double)a->len);
        }
        if (!strcmp(k, "fill")) {
            mochi_array_fill(a, argc > 0 ? argv[0] : mochi_undef(),
                             argc > 1 ? (int)mochi_val_num(argv[1]) : 0,
                             argc > 2 ? (int)mochi_val_num(argv[2]) : a->len);
            return v;
        }
        if (!strcmp(k, "indexOf"))
            return mochi_num((double)mochi_array_index_of_val(a, argc > 0 ? argv[0] : mochi_undef()));
        if (!strcmp(k, "lastIndexOf")) {
            int r = -1;
            for (int i = 0; i < a->len; i++)
                if (mochi_val_strict_eq(a->items[i], argc > 0 ? argv[0] : mochi_undef())) r = i;
            return mochi_num((double)r);
        }
        if (!strcmp(k, "includes"))
            return mochi_bool(mochi_array_includes_val(a, argc > 0 ? argv[0] : mochi_undef()));
        if (!strcmp(k, "slice")) {
            int s = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
            int e = argc > 1 ? (int)mochi_val_num(argv[1]) : a->len;
            if (s < 0) s += a->len;
            if (e < 0) e += a->len;
            if (s < 0) s = 0;
            if (e > a->len) e = a->len;
            if (e < s) e = s;
            return mochi_arr_box(mochi_array_slice(a, s, e));
        }
        if (!strcmp(k, "concat")) {
            mochi_array *out = mochi_array_new();
            for (int i = 0; i < a->len; i++) mochi_array_push(out, a->items[i]);
            for (int j = 0; j < argc; j++) {
                if (mochi_val_is_array(argv[j])) {
                    mochi_array *oa = mochi_arr_or_empty(argv[j]);
                    for (int t = 0; t < oa->len; t++) mochi_array_push(out, oa->items[t]);
                } else mochi_array_push(out, argv[j]);
            }
            return mochi_arr_box(out);
        }
        if (!strcmp(k, "at")) {
            int i = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
            if (i < 0) i += a->len;
            if (i < 0 || i >= a->len) return mochi_undef();
            return mochi_array_get(a, i);
        }
        if (!strcmp(k, "splice")) {
            int st = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
            int dl = argc > 1 ? (int)mochi_val_num(argv[1]) : a->len - st;
            mochi_array *ins = NULL;
            for (int j = 2; j < argc; j++) {
                if (!ins) ins = mochi_array_new();
                mochi_array_push(ins, argv[j]);
            }
            return mochi_arr_box(mochi_array_splice(a, st, dl, ins));
        }
        if (!strcmp(k, "sort")) {
            /* insertion sort: stable like V8's TimSort for small arrays, and
             * the only classic sort that never needs extra allocation */
            for (int i = 1; i < a->len; i++) {
                mochi_val key = a->items[i];
                int j = i - 1;
                while (j >= 0) {
                    int go;
                    if (argc > 0 && mochi_is_fn(argv[0])) {
                        mochi_val ca[2] = { a->items[j], key };
                        go = mochi_val_num(mochi_call(argv[0], 2, ca)) > 0;
                    } else {
                        go = strcmp(mochi_val_str(a->items[j]), mochi_val_str(key)) > 0;
                    }
                    if (!go) break;
                    a->items[j + 1] = a->items[j];
                    j--;
                }
                a->items[j + 1] = key;
            }
            return v;
        }
        if (!strcmp(k, "flat")) {
            int d = argc > 0 ? (int)mochi_val_num(argv[0]) : 1;
            mochi_array *out = mochi_array_new();
            for (int i = 0; i < a->len; i++) cmc_flat_into(out, mochi_array_get(a, i), d);
            return mochi_arr_box(out);
        }
        /* Array.prototype.with / toSorted / toReversed / toSpliced (ES2023):
         * the copy-on-write family — the boxed receivers get them too. */
        if (!strcmp(k, "with")) {
            int i = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
            if (i < 0) i += a->len;
            if (i < 0 || i > a->len) { fprintf(stderr, "RangeError: Invalid index\n"); return mochi_undef(); }
            mochi_array *out = mochi_array_new();
            for (int j = 0; j < a->len; j++) mochi_array_push(out, mochi_array_get(a, j));
            mochi_array_set(out, i, argc > 1 ? argv[1] : mochi_undef());
            return mochi_arr_box(out);
        }
        if (!strcmp(k, "toReversed")) {
            mochi_array *out = mochi_array_new();
            for (int j = a->len - 1; j >= 0; j--) mochi_array_push(out, mochi_array_get(a, j));
            return mochi_arr_box(out);
        }
        if (!strcmp(k, "toSorted")) {
            mochi_array *out = mochi_array_new();
            for (int j = 0; j < a->len; j++) mochi_array_push(out, mochi_array_get(a, j));
            for (int i = 1; i < out->len; i++) {
                mochi_val key = out->items[i];
                int j = i - 1;
                while (j >= 0 && strcmp(mochi_val_str(out->items[j]), mochi_val_str(key)) > 0) {
                    out->items[j + 1] = out->items[j];
                    j--;
                }
                out->items[j + 1] = key;
            }
            return mochi_arr_box(out);
        }
        if (!strcmp(k, "toSpliced")) {
            mochi_array *out = mochi_array_new();
            int st = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
            int dl = argc > 1 ? (int)mochi_val_num(argv[1]) : a->len - st;
            if (st < 0) st += a->len;
            if (dl < 0) dl = 0;
            for (int j = 0; j < a->len; j++) {
                if (j < st || j >= st + dl) mochi_array_push(out, mochi_array_get(a, j));
            }
            for (int j = 2; j < argc; j++) mochi_array_push(out, argv[j]);
            return mochi_arr_box(out);
        }
        if (!strcmp(k, "flatMap")) {
            if (!(argc > 0 && mochi_is_fn(argv[0]))) {
                fprintf(stderr, "TypeError: flatMap is not a function\n");
                return mochi_undef();
            }
            mochi_array *out = mochi_array_new();
            for (int i = 0; i < a->len; i++) {
                mochi_val av[3] = { mochi_array_get(a, i), mochi_num((double)i), v };
                mochi_val r = mochi_call(argv[0], 3, av);
                cmc_flat_into(out, r, 1);   /* one level, like node */
            }
            return mochi_arr_box(out);
        }
        if (!strcmp(k, "forEach") || !strcmp(k, "map") || !strcmp(k, "filter") ||
            !strcmp(k, "some") || !strcmp(k, "every") || !strcmp(k, "find") ||
            !strcmp(k, "findIndex") || !strcmp(k, "findLast") ||
            !strcmp(k, "findLastIndex") || !strcmp(k, "reduce") || !strcmp(k, "reduceRight")) {
            if (!(argc > 0 && mochi_is_fn(argv[0]))) {
                fprintf(stderr, "TypeError: %s is not a function\n", k);
                return mochi_undef();
            }
            int from_end = !strcmp(k, "findLast") || !strcmp(k, "findLastIndex") ||
                           !strcmp(k, "reduceRight");
            mochi_array *out = (!strcmp(k, "map") || !strcmp(k, "filter")) ? mochi_array_new() : NULL;
            mochi_val acc = mochi_undef();
            int has_acc = 0;
            int n = a->len;
            for (int step = 0; step < n; step++) {
                int i = from_end ? n - 1 - step : step;
                mochi_val cur = mochi_array_get(a, i);
                if (!strcmp(k, "reduce") || !strcmp(k, "reduceRight")) {
                    if (!has_acc) { acc = cur; has_acc = 1; continue; }
                    mochi_val av[4] = { acc, cur, mochi_num((double)i), v };
                    acc = mochi_call(argv[0], 4, av);
                    continue;
                }
                mochi_val av[3] = { cur, mochi_num((double)i), v };
                mochi_val r = mochi_call(argv[0], 3, av);
                if (!strcmp(k, "map")) mochi_array_push(out, r);
                else if (!strcmp(k, "filter")) { if (mochi_val_bool(r)) mochi_array_push(out, cur); }
                else if (!strcmp(k, "some")) { if (mochi_val_bool(r)) return mochi_bool(1); }
                else if (!strcmp(k, "every")) { if (!mochi_val_bool(r)) return mochi_bool(0); }
                else if (!strcmp(k, "find") || !strcmp(k, "findLast")) { if (mochi_val_bool(r)) return cur; }
                else if (!strcmp(k, "findIndex") || !strcmp(k, "findLastIndex")) {
                    if (mochi_val_bool(r)) return mochi_num((double)i);
                }
                /* forEach: the result is discarded */
            }
            if (out) return mochi_arr_box(out);
            if (!strcmp(k, "some")) return mochi_bool(0);
            if (!strcmp(k, "every")) return mochi_bool(1);
            if (!strcmp(k, "findIndex") || !strcmp(k, "findLastIndex")) return mochi_num(-1);
            if (!strcmp(k, "reduce") || !strcmp(k, "reduceRight")) return acc;
            return mochi_undef();
        }
        if (!strcmp(k, "toString") || !strcmp(k, "toLocaleString"))
            return mochi_str(mochi_array_join(a, ","));
        if (!strcmp(k, "keys")) {
            mochi_array *out = mochi_array_new();
            for (int i = 0; i < a->len; i++) mochi_array_push(out, mochi_num((double)i));
            return mochi_arr_box(out);
        }
        if (!strcmp(k, "values")) {
            mochi_array *out = mochi_array_new();
            for (int i = 0; i < a->len; i++) mochi_array_push(out, mochi_array_get(a, i));
            return mochi_arr_box(out);
        }
        if (!strcmp(k, "entries")) {
            mochi_array *out = mochi_array_new();
            for (int i = 0; i < a->len; i++) {
                mochi_array *pr = mochi_array_new();
                mochi_array_push(pr, mochi_num((double)i));
                mochi_array_push(pr, mochi_array_get(a, i));
                mochi_array_push(out, mochi_arr_box(pr));
            }
            return mochi_arr_box(out);
        }
        return mochi_undef();
    }
    if (v.t == 1) {
        const char *s = v.s ? v.s : "";
        if (!strcmp(k, "split"))
            return mochi_arr_box(mochi_split(s, argc > 0 ? mochi_val_str(argv[0]) : " "));
        if (!strcmp(k, "indexOf"))
            return mochi_num((double)mochi_index_of(s, argc > 0 ? mochi_val_str(argv[0]) : "", 0));
        if (!strcmp(k, "substring") || !strcmp(k, "slice")) {
            int a = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
            int b = argc > 1 ? (int)mochi_val_num(argv[1]) : (int)strlen(s);
            return mochi_str(mochi_substring(s, a, b));
        }
        if (!strcmp(k, "toString")) return mochi_str(s);
    }
    if (v.t == 5 && v.p && !mochi_is_module(v) && !mochi_is_fn(v)) {
        CmcModule *ad = mochi_obj_adapter(v.p, 0);
        if (ad) {
            mochi_val f = mochi_module_get(ad, k);
            if (mochi_is_fn(f)) return mochi_invoke(f, v, argc, argv);
        }
    }
    if (mochi_is_fn(v)) {
        if (!strcmp(k, "call") && argc > 0)
            return mochi_invoke(v, argv[0], argc - 1, argv + 1);
        if (!strcmp(k, "apply") && argc > 1)
            return mochi_invoke(v, argv[0], mochi_arr_or_empty(argv[1])->len,
                                mochi_arr_or_empty(argv[1])->items);
        if (!strcmp(k, "bind") && argc > 0) {
            mochi_val b = mochi_builtin_obj("BoundFunction");
            mochi_module_set((CmcModule *)b.p, "__fn", v);
            mochi_module_set((CmcModule *)b.p, "__this", argv[0]);
            return b;
        }
        return mochi_invoke(v, mochi_undef(), argc, argv);
    }
    return mochi_call(v, argc, argv);
}
static mochi_val mochi_val_get(mochi_val v, const char *k) {
    if (!k) return mochi_undef();
    if (mochi_is_fn(v)) {
        mochi_fnrec *f = (mochi_fnrec *)v.p;
        if (!strcmp(k, "name")) return mochi_str(f->name ? f->name : "");
        if (!f->props) f->props = mochi_map_new();
        if (!strcmp(k, "prototype")) {
            mochi_val p = mochi_map_get(f->props, "prototype");
            if (!mochi_is_module(p)) {
                p = mochi_obj_box(mochi_module_new());
                mochi_map_set(f->props, "prototype", p);
            }
            return p;
        }
        return mochi_map_get(f->props, k);
    }
    if (mochi_is_module(v)) {
        CmcModule *m = (CmcModule *)v.p;
        mochi_val nv = mochi_module_get(m, "__name");
        const char *nm = nv.t == 1 ? nv.s : "";
        if (!strcmp(nm, "Proxy") && strcmp(k, "__name")) {
            mochi_val h = mochi_module_get(m, "__handler");
            mochi_val t = mochi_module_get(m, "__target");
            mochi_val get = mochi_val_get(h, "get");
            if (mochi_is_fn(get)) {
                mochi_val a[3] = { t, mochi_str(k), t };
                return mochi_invoke(get, h, 3, a);
            }
        }
        if (!strcmp(nm, "Map") && !strcmp(k, "size")) {
            /* a Map's entries live in the module's own map, so `size` is the
             * entry count (not a stored property) */
            return mochi_num(mochi_map_user_size(m->map));
        }
        if (!strcmp(nm, "Set") && !strcmp(k, "size")) {
            mochi_val iv = mochi_module_get(m, "__items");
            return mochi_num(iv.t == 4 && iv.p ? (double)((mochi_array *)iv.p)->len : 0);
        }
        if (!strcmp(nm, "ArrayBuffer") && !strcmp(k, "byteLength")) {
            mochi_val iv = mochi_module_get(m, "__items");
            return mochi_num(iv.t == 4 && iv.p ? (double)((mochi_array *)iv.p)->len : 0);
        }
        if (!strcmp(nm, "Uint8Array")) {
            mochi_val b = mochi_module_get(m, "__buf");
            mochi_val iv = mochi_is_module(b) ? mochi_module_get((CmcModule *)b.p, "__items") : mochi_undef();
            mochi_array *a = iv.t == 4 && iv.p ? (mochi_array *)iv.p : NULL;
            if (!strcmp(k, "length") || !strcmp(k, "byteLength")) return mochi_num(a ? (double)a->len : 0);
            int idx = atoi(k);
            if (a && idx >= 0 && idx < a->len) return a->items[idx];
            return mochi_undef();
        }
        mochi_val out = mochi_module_get(m, k);
        if (mochi_val_is_nullish(out)) {
            mochi_val proto = mochi_module_get(m, "__proto");
            if (mochi_is_module(proto)) out = mochi_val_get(proto, k);
        }
        return out;
    }
    /* Number.prototype: numbers are unboxed doubles (t == 0), so a property
     * read on one used to fall through to undef. Serve the known methods. */
    if (v.t == 0 && k && !strcmp(k, "toFixed"))
        return mochi_fn_box_n(mochi_num_tofixed_shim, NULL, "toFixed");
    if (v.t == 4 && v.p && k) return mochi_array_get((mochi_array *)v.p, (int)atoi(k));
    if (v.t == 5 && v.p && !mochi_is_module(v) && !mochi_is_fn(v)) {
        CmcModule *ad = mochi_obj_adapter(v.p, 0);
        if (ad) return mochi_module_get(ad, k);
    }
    return mochi_undef();
}
static void mochi_val_set(mochi_val v, const char *k, mochi_val x) {
    if (!k) return;
    if (v.t == 4 && v.p) {
        /* boxed array (e.g. the `arguments` object): store by index. */
        mochi_array *a = (mochi_array *)v.p;
        int idx = atoi(k);
        if (idx < 0) return;
        while (a->len < idx) mochi_array_push(a, mochi_undef());
        if (idx < a->len) a->items[idx] = x;
        else mochi_array_push(a, x);
        return;
    }
    if (mochi_is_fn(v)) {
        mochi_fnrec *f = (mochi_fnrec *)v.p;
        if (!f->props) f->props = mochi_map_new();
        mochi_map_set(f->props, k, x);
        return;
    }
    if (mochi_is_module(v)) {
        CmcModule *m = (CmcModule *)v.p;
        mochi_val nv = mochi_module_get(m, "__name");
        const char *nm = nv.t == 1 ? nv.s : "";
        if (!strcmp(nm, "Uint8Array")) {
            mochi_val b = mochi_module_get(m, "__buf");
            mochi_val iv = mochi_is_module(b) ? mochi_module_get((CmcModule *)b.p, "__items") : mochi_undef();
            mochi_array *a = iv.t == 4 && iv.p ? (mochi_array *)iv.p : NULL;
            int idx = atoi(k);
            if (a && idx >= 0 && idx < a->len) { a->items[idx] = mochi_num(mochi_val_num(x)); return; }
        }
        mochi_module_set(m, k, x);
        return;
    }
    /* a statically-shaped object boxed as mochi_val: its dynamic properties
     * live in the per-pointer adapter (mochi_val_get's symmetric branch), so a
     * dynamic write `this.a = v` lands there too. Without this the setter of an
     * accessor property wrote into a stale CmcModule* and the field never
     * changed. */
    if (v.t == 5 && v.p && !mochi_is_fn(v)) {
        CmcModule *ad = mochi_obj_adapter(v.p, 1);
        if (ad) { mochi_module_set(ad, k, x); return; }
    }
}
static mochi_val mochi_val_call_method(mochi_val v, const char *k, int argc, mochi_val *argv) {
    /* A boxed array/string stores no function properties: its properties are
     * PROTOTYPE METHODS (dispatched through mochi_dyn_call / the method box)
     * or numeric indices. Looking the name up as a stored property first would
     * call element 0 whenever the array holds a function at index 0, and
     * mochi_val_get's atoi() path treats "map" as index 0 too. An all-digit key
     * IS an index read (`a[0]()`), so that case still consults mochi_val_get. */
    if (mochi_val_is_array(v)) {
        int allnum = k && *k;
        for (const char *p = k; p && *p; p++)
            if (*p < '0' || *p > '9') { allnum = 0; break; }
        if (allnum) {
            mochi_val f = mochi_val_get(v, k);
            if (mochi_is_fn(f)) return mochi_invoke(f, v, argc, argv);
        }
        return mochi_dyn_call(v, k, argc, argv);
    }
    if (mochi_val_is_str(v)) {
        /* strings: serve the method box first so every mochi_str_m_* shim is
         * reachable (the raw branch in mochi_dyn_call only covers five). */
        mochi_val mb = mochi_method_value(v, k);
        if (mochi_is_fn(mb)) return mochi_invoke(mb, v, argc, argv);
        return mochi_dyn_call(v, k, argc, argv);
    }
    mochi_val f = mochi_val_get(v, k);
    if (mochi_is_fn(f)) return mochi_invoke(f, v, argc, argv);
    /* no stored function property: builtins (Map/Set/ArrayBuffer/.../console) live
     * in mochi_dyn_call, which the plain dynamic lookup can never find. */
    return mochi_dyn_call(v, k, argc, argv);
}


static inline mochi_val mochi_num(double v)      { mochi_val x; x.t=0; x.n=v; x.s=0; x.p=0; return x; }
/* noinline: a real call is a barrier the compiler may not hoist across a
 * setjmp. When mochi_str is inlinable, gcc materialises the constant mochi_val
 * for a literal in a stack slot that is live across the setjmp; after a longjmp
 * unwinds back to that setjmp the slot is indeterminate (C standard: any
 * non-volatile automatic object modified between setjmp and longjmp has an
 * indeterminate value) and x.s reads as NULL. That made mochi_array_join()
 * call strlen(NULL) and segfault. __attribute__ is accepted even with
 * -std=c99 (it is a reserved-namespace extension, not a dialect feature). */
__attribute__((noinline)) static mochi_val mochi_str(const char *v) { mochi_val x; x.t=1; x.n=0; x.s=v; x.p=0; return x; }
static inline mochi_val mochi_bool(int b)        { mochi_val x; x.t=2; x.n=b; x.s=0; x.p=0; return x; }
static inline mochi_val mochi_null(void)         { mochi_val x; x.t=3; x.n=0; x.s=0; x.p=0; return x; }
static inline mochi_val mochi_undef(void)        { mochi_val x; x.t=6; x.n=0; x.s=0; x.p=0; return x; }
static inline int mochi_val_is_nullish(mochi_val v) { return v.t == 3 || v.t == 6; }
/* ---------- runtime type predicates (dynamic typing) ----------
 * tags: 0=number 1=string 2=bool 3=null 4=array 5=object 6=undefined
 * A boxed `function` shares tag 5 with plain objects, so the predicate
 * family distinguishes them through the function-record magic. */
static inline int mochi_val_is_undef (mochi_val v) { return v.t == 6; }
static inline int mochi_val_is_null  (mochi_val v) { return v.t == 3; }
static inline int mochi_val_is_num   (mochi_val v) { return v.t == 0; }
static inline int mochi_val_is_str   (mochi_val v) { return v.t == 1; }
static inline int mochi_val_is_bool  (mochi_val v) { return v.t == 2; }
static inline int mochi_val_is_array (mochi_val v) { return v.t == 4; }
static inline int mochi_val_is_fn(mochi_val v)    { return mochi_is_fn(v); }
static inline int mochi_val_is_callable(mochi_val v) { return mochi_is_fn(v); }
static inline int mochi_val_is_obj(mochi_val v) { return v.t == 5 && !mochi_is_fn(v); }
/* runtime `typeof` for boxed values — emitted when the operand's C type is not
 * known statically, so the answer cannot be folded away at compile time */
static inline const char *mochi_val_typeof(mochi_val v) {
    switch (v.t) {
        case 0:  return "number";
        case 1:  return "string";
        case 2:  return "boolean";
        case 3:  return "object";   /* typeof null === "object" (JS quirk) */
        case 4:  return "object";
        case 6:  return "undefined";
        default: break;
    }
    return mochi_is_fn(v) ? "function" : "object";
}
static inline mochi_val mochi_arr_box(mochi_array *a){ mochi_val x; x.t=4; x.n=0; x.s=0; x.p=a; return x; }
static inline mochi_val mochi_obj_box(void *o)   { mochi_val x; x.t=5; x.n=0; x.s=0; x.p=o; return x; }
static inline double mochi_val_num(mochi_val v)  {
    if (v.t == 6) return NAN;      /* undefined in arithmetic is NaN (JS); null stays 0 */
    return v.t==1 ? atof(v.s) : v.n;
}
/* JS ToNumber for a tagged value. Number({}) is NaN and Number([]) is 0, but
 * Number([n]) is n and Number([a,b]) is NaN (the array is stringified to
 * "a,b" first, which no longer parses as a number) — mochi_val_num returns the
 * union's raw .n (=0) for a boxed pointer, so unary + / numeric coercion of an
 * array or object needs this instead. */
/* JS Number(str): 0 for ""/whitespace, NaN for anything that is not a fully
 * numeric string. atof is lenient (atof("12abc")==12, atof("abc")==0), which
 * silently turns Number("abc") and "abc"*2 into 0 instead of NaN. */
static inline int mochi_is_ws(char c) {
    return c == 32 || c == 9 || c == 10 || c == 13 || c == 12 || c == 11;  /* chars 32 9 10 13 12 11: space tab nl CR FF VT */

}
/* JS Number(str): trim both ends, "" => 0, a fully numeric string => its value,
 * anything else => NaN. atof is lenient (atof("12abc")==12, atof("abc")==0) and
 * would silently turn Number("abc") into 0. */
static inline double mochi_str_to_num(const char *s) {
    if (!s) return NAN;
    const char *p = s;
    while (mochi_is_ws(*p)) p++;
    if (!*p) return 0;                       /* Number("") / Number("  ") === 0 */
    const char *end = p;
    while (*end) end++;
    while (end > p && mochi_is_ws(end[-1])) end--;
    int digits = 0, edigits = 0, seenp = 0, seene = 0;
    if (*p == '+' || *p == '-') p++;
    while (p < end) {                        /* manual advance: the 'e' branch consumes an extra char */
        if (*p >= '0' && *p <= '9') { digits++; if (seene) edigits++; p++; }
        else if (*p == '.' && !seenp && !seene) { seenp = 1; p++; }
        else if ((*p == 'e' || *p == 'E') && !seene && digits) { seene = 1; p++; if (p < end && (*p == '+' || *p == '-')) p++; }
        else return NAN;                     /* embedded/trailing garbage => NaN */
    }
    if (!digits || (seene && !edigits)) return NAN;
    return atof(s);                          /* validated above; atof parses the same value */
}
static inline double mochi_to_number(mochi_val v) {
    if (v.t == 4) {                          /* array */
        if (!v.p) return 0;
        mochi_array *a = (mochi_array *)v.p;
        if (a->len == 0) return 0;           /* "" -> 0 */
        if (a->len == 1) return mochi_to_number(a->items[0]);
        return NAN;                          /* "a,b" parses as NaN in JS */
    }
    if (v.t == 5) return NAN;                /* Number({}) === NaN */
    return mochi_val_num(v);
}
/* JS-style value repr: strings get quotes, numbers/bools/null as-is —
 * matches how node prints an object value. */
/* JSON rendering of a dynamic value: strings are quoted and escaped,
 * numbers/bools/null bare — what JSON.stringify emits. */
static inline const char *mochi_val_str(mochi_val v);
static inline const char *mochi_val_json(mochi_val v){
    if (v.t==5 && v.p && ((CmcModule *)v.p)->magic == CMC_MODULE_MAGIC)
        return mochi_json_stringify((CmcModule *)v.p);
    if (v.t==1 && v.s && (v.s[0]=='{' || v.s[0]=='[')) return v.s;
    if (v.t==4 && v.p) return mochi_array_json((mochi_array *)v.p);
    if (v.t==1) {
        static char sb[4][512]; static int si=0; si=(si+1)&3;
        int n = snprintf(sb[si], 512, "\"");
        for (const char *p = v.s; *p && n < 480; p++) {
            if (*p == '\"' || *p == '\\') n += snprintf(sb[si]+n, 512-n, "\\%c", *p);
            else if (*p == '\n') n += snprintf(sb[si]+n, 512-n, "\\n");
            else n += snprintf(sb[si]+n, 512-n, "%c", *p);
        }
        snprintf(sb[si]+n, 512-n, "\"");
        return sb[si];
    }
    return mochi_val_str(v);
}
static inline const char *mochi_val_str(mochi_val v);
/* JS-compatible number formatting (Number.prototype.toString):
 * integers print in full decimal (1000000, not 1e+06), non-integers use the
 * shortest representation that round-trips (0.1 stays "0.1"), and the
 * non-finite values use the JS spellings. */
static inline const char *mochi_fmt_num_js(double v) {
    static char b[4][40]; static int bi = 0; bi = (bi + 1) & 3;
    char *p = b[bi];
    if (v != v) { snprintf(p, 40, "NaN"); return p; }
    if (v > 1.7976931348623157e308) { snprintf(p, 40, "Infinity"); return p; }
    if (v < -1.7976931348623157e308) { snprintf(p, 40, "-Infinity"); return p; }
    /* range check BEFORE the cast: (long long)v is UB out of range */
    if (v >= -9.2233720368547758e18 && v <= 9.2233720368547758e18 &&
        v == (double)(long long)v) {
        snprintf(p, 40, "%lld", (long long)v);
        return p;
    }
    for (int prec = 15; prec <= 17; prec++) {
        snprintf(p, 40, "%.*g", prec, v);
        if (strtod(p, NULL) == v) break;
    }
    /* %g pads the exponent to 2 digits (1e-07); JS prints it plainly (1e-7).
     * Also handles MSVC's 3-digit exponent (1e-007 -> 1e-7). */
    for (char *e = p; (e = strchr(e, 'e')); e++) {
        char *d = e + 1;
        if (*d == '+' || *d == '-') d++;
        char *z = d;
        while (*z == '0') z++;
        if (*z) memmove(d, z, strlen(z) + 1);
    }
    return p;
}
static inline const char *mochi_val_str_js(mochi_val v){
    if (v.t==1) { static char sb[4][256]; static int si=0; si=(si+1)&3;
        snprintf(sb[si],256,"'%s'", v.s); return sb[si]; }
    return mochi_val_str(v);
}
static inline const char *mochi_val_str(mochi_val v){
    if (v.t==1) return v.s;
    if (v.t==0) { return mochi_fmt_num_js(v.n); }
    if (v.t==2) return v.n ? "true" : "false";
    if (v.t==3) return "null";
    if (v.t==4 && v.p) {
        mochi_array *a = (mochi_array *)v.p;
        static char abuf[4096];
        int off = 0;
        for (size_t i = 0; i < a->len && off < (int)sizeof(abuf) - 1; i++) {
            if (i) off += snprintf(abuf + off, sizeof(abuf) - off, ",");
            const char *s = mochi_val_str(a->items[i]);
            off += snprintf(abuf + off, sizeof(abuf) - off, "%s", s);
        }
        abuf[off] = 0;
        return abuf;
    }
    if (mochi_is_module(v)) {
        CmcModule *m = (CmcModule *)v.p;
        mochi_val nmv = mochi_module_get(m, "__name");
        const char *nm = nmv.t == 1 && nmv.s ? nmv.s : "";
        if (!strcmp(nm, "Error")) {
            mochi_val mv = mochi_module_get(m, "message");
            if (mv.t == 1 && mv.s) return mv.s;
        }
        return "[object Object]";
    }
    if (mochi_is_fn(v)) {
        const char *nm = ((mochi_fnrec *)v.p)->name;
        static char fb[64];
        if (nm) { snprintf(fb, sizeof fb, "[Function: %s]", nm); return fb; }
        return "[Function]";
    }
    if (v.t==5) return "[object Object]";
    if (v.t==6) return "undefined";
    return "";
}

/* ---------- console.log-style inspect (node's util.inspect form) ----------
 * mochi_val_str is JS ToString (arrays WITHOUT brackets: `2,4,6`), which is
 * right for `"" + arr` but wrong for console.log, where node prints
 * `[ 2, 4, 6 ]`. This renders the log form: arrays bracket and nest
 * recursively (node style, `[]` when empty), strings inside a container get
 * single quotes, everything else falls back to ToString.
 *
 * A small ROTATING POOL of buffers instead of one shared buffer: printf
 * evaluates all its arguments BEFORE writing, so sibling values in one print
 * each need their own text - a single shared buffer made
 * `console.log(a(), a(), a())` print the last value three times. Nested
 * containers render into the NEXT slot and are copied back, so each caller
 * keeps its own text alive. */
#define CMC_INSPECT_SLOTS 16   /* > max nesting depth, so slots never wrap */
#define CMC_INSPECT_SIZE  2048
static char *cmc_inspect_pool[CMC_INSPECT_SLOTS];
static size_t cmc_inspect_len[CMC_INSPECT_SLOTS];
static int cmc_inspect_slot = 0;
static void cmc_insp_put_at(int slot, const char *s) {
    char *b = cmc_inspect_pool[slot];
    if (!b) {
        b = cmc_inspect_pool[slot] = (char *)malloc(CMC_INSPECT_SIZE);
        if (!b) return;
        cmc_inspect_len[slot] = 0;
    }
    size_t n = strlen(s);
    if (n >= CMC_INSPECT_SIZE) n = CMC_INSPECT_SIZE - 1;   /* clamp, keep NUL */
    if (cmc_inspect_len[slot] + n + 1 > CMC_INSPECT_SIZE)
        n = CMC_INSPECT_SIZE - 1 - cmc_inspect_len[slot];
    if (cmc_inspect_len[slot] < CMC_INSPECT_SIZE - 1) {
        memcpy(b + cmc_inspect_len[slot], s, n);
        cmc_inspect_len[slot] += n;
        b[cmc_inspect_len[slot]] = 0;
    }
}
/* render v into pool[slot]; nested containers use the NEXT slots and are
 * copied back, so a caller may keep several sibling results alive at once */
static void cmc_inspect_val_at(int slot, mochi_val v, int depth) {
    if (v.t == 4 && v.p && depth < 10) {
        mochi_array *a = (mochi_array *)v.p;
        if (a->len == 0) { cmc_insp_put_at(slot, "[]"); return; }
        cmc_insp_put_at(slot, "[ ");
        for (size_t i = 0; i < a->len; i++) {
            cmc_insp_put_at(slot, i ? ", " : "");
            int sub = (slot + 1) % CMC_INSPECT_SLOTS;
            cmc_inspect_len[sub] = 0;
            cmc_inspect_val_at(sub, a->items[i], depth + 1);
            cmc_insp_put_at(slot, cmc_inspect_pool[sub] ? cmc_inspect_pool[sub] : "");
        }
        cmc_insp_put_at(slot, " ]");
        return;
    }
    if (v.t == 1 && depth > 0) {                 /* quoted inside a container */
        cmc_insp_put_at(slot, "'");
        cmc_insp_put_at(slot, v.s ? v.s : "");
        cmc_insp_put_at(slot, "'");
        return;
    }
    cmc_insp_put_at(slot, mochi_val_str(v));
}
static const char *mochi_val_inspect(mochi_val v) {
    int slot = cmc_inspect_slot;                     /* rotate per call */
    cmc_inspect_slot = (slot + 1) % CMC_INSPECT_SLOTS;
    if (!cmc_inspect_pool[slot]) {
        cmc_inspect_pool[slot] = (char *)malloc(CMC_INSPECT_SIZE);
        if (!cmc_inspect_pool[slot]) return "";
    }
    cmc_inspect_len[slot] = 0;
    cmc_insp_put_at(slot, "");
    cmc_inspect_val_at(slot, v, 0);
    cmc_inspect_pool[slot][cmc_inspect_len[slot]] = 0;
    return cmc_inspect_pool[slot];
}
/* tiny expression evaluator used by eval() and dynamically built Function() */
static void cmc_ev_ws(const char **p) {
    while (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r') (*p)++;
}
static mochi_val cmc_ev_expr(const char **p);
static mochi_val cmc_ev_factor(const char **p) {
    cmc_ev_ws(p);
    if (**p == '(') {
        (*p)++;
        mochi_val v = cmc_ev_expr(p);
        cmc_ev_ws(p);
        if (**p == ')') (*p)++;
        return v;
    }
    if (**p == '"' || **p == '\'') {
        char q = *(*p)++;
        char buf[512]; int n = 0;
        while (**p && **p != q && n < 510) buf[n++] = *(*p)++;
        if (**p == q) (*p)++;
        buf[n] = 0;
        return mochi_str(mochi_map_strdup(buf));
    }
    if (isdigit((unsigned char)**p) || **p == '-' || **p == '.') {
        char *end = NULL;
        double d = strtod(*p, &end);
        if (end != *p) { *p = end; return mochi_num(d); }
    }
    if (isalpha((unsigned char)**p)) {
        char id[64]; int n = 0;
        while (isalnum((unsigned char)**p) && n < 62) id[n++] = *(*p)++;
        id[n] = 0;
        if (!strcmp(id, "true")) return mochi_bool(1);
        if (!strcmp(id, "false")) return mochi_bool(0);
        if (!strcmp(id, "null")) return mochi_null();
        return mochi_undef();
    }
    if (**p) (*p)++;
    return mochi_undef();
}
static mochi_val cmc_ev_term(const char **p) {
    mochi_val a = cmc_ev_factor(p);
    for (;;) {
        cmc_ev_ws(p);
        char op = **p;
        if (op != '*' && op != '/') break;
        (*p)++;
        mochi_val b = cmc_ev_factor(p);
        if (op == '*') a = mochi_num(mochi_val_num(a) * mochi_val_num(b));
        else a = mochi_num(mochi_val_num(a) / mochi_val_num(b));
    }
    return a;
}
static mochi_val cmc_ev_expr(const char **p) {
    mochi_val a = cmc_ev_term(p);
    for (;;) {
        cmc_ev_ws(p);
        char op = **p;
        if (op != '+' && op != '-') break;
        (*p)++;
        mochi_val b = cmc_ev_term(p);
        if (op == '-') a = mochi_num(mochi_val_num(a) - mochi_val_num(b));
        else if (a.t == 1 && b.t == 1) {
            size_t la = strlen(a.s), lb = strlen(b.s);
            char *s = (char *)CMC_ALLOC(la + lb + 1);
            memcpy(s, a.s, la); memcpy(s + la, b.s, lb + 1);
            a = mochi_str(mochi_map_strdup(s));
            free(s);
        } else a = mochi_num(mochi_val_num(a) + mochi_val_num(b));
    }
    return a;
}
static mochi_val mochi_eval_src(const char *src) {
    if (!src) return mochi_undef();
    const char *p = src;
    cmc_ev_ws(&p);
    if (!strncmp(p, "return", 6)) {
        p += 6;
        cmc_ev_ws(&p);
    }
    return cmc_ev_expr(&p);
}
static mochi_val cmc_dynamic_fn_shim(int argc, mochi_val *argv, void *env) {
    (void)argc; (void)argv;
    return mochi_eval_src((const char *)env);
}
static mochi_val mochi_new_function(mochi_val bodyv) {
    const char *body = bodyv.t == 1 && bodyv.s ? bodyv.s : "";
    return mochi_fn_box_n(cmc_dynamic_fn_shim, (void *)mochi_map_strdup(body), "anonymous");
}
/* JS equality on tagged values.
 * strict (===): same tag, then value — strings by content, numbers/bools by
 *   value, arrays/objects/functions by IDENTITY (pointer). null !== undefined.
 * loose (==): null/undefined are equal ONLY to each other; strings to
 *   strings; objects by identity; everything else coerces via Number(). */
static inline int mochi_val_strict_eq(mochi_val a, mochi_val b) {
    if (a.t != b.t) return 0;
    switch (a.t) {
    case 0:  return a.n == b.n;
    case 1:  return strcmp(a.s, b.s) == 0;
    case 2:  return (a.n != 0) == (b.n != 0);
    case 3: case 6: return 1;              /* null / undefined (same tag only) */
    default: return a.p == b.p;            /* array / object / function identity */
    }
}
 static inline mochi_val mochi_cmc_promote(mochi_val a, mochi_val b) {
    const char *x = mochi_val_str(a), *y = mochi_val_str(b);
    int xn = !strcmp(x, "int") || !strcmp(x, "double");
    int yn = !strcmp(y, "int") || !strcmp(y, "double");
    int xo = !strncmp(x, "obj:", 4), yo = !strncmp(y, "obj:", 4);
    if (!strcmp(x, "string") || !strcmp(y, "string")) return mochi_str("string");
    if (!strcmp(x, "mochi_val") || !strcmp(y, "mochi_val")) return mochi_str("mochi_val");
    if (xn && yn) return mochi_str((!strcmp(x, "double") || !strcmp(y, "double")) ? "double" : "int");
    if (!strcmp(x, "null")) return mochi_str(y);
    if (!strcmp(y, "null")) return mochi_str(x);
    if (xo && yo && !strcmp(x, y)) return mochi_str(x);
    if (!strcmp(x, "arr") || !strcmp(y, "arr")) return mochi_str("arr");
    if (!strcmp(x, "void")) return mochi_str(y);
    if (!strcmp(y, "void")) return mochi_str(x);
    return mochi_str("unknown");
 }
 static inline int mochi_val_loose_eq(mochi_val a, mochi_val b) {

    int an = (a.t == 3 || a.t == 6), bn = (b.t == 3 || b.t == 6);
    if (an || bn) return an && bn;                     /* null/undefined: each other only */
    if (a.t == b.t) {
        if (a.t == 1) return strcmp(a.s, b.s) == 0;
        if (a.t == 0 || a.t == 2) return a.n == b.n;
        return a.p == b.p;                             /* object identity */
    }
    if (a.t == 4 || a.t == 5 || b.t == 4 || b.t == 5) return 0;  /* object vs primitive */
    return mochi_val_num(a) == mochi_val_num(b);       /* number/string/bool coerce */
}
/* JS truthiness: null/undefined are falsy, 0 and NaN are falsy, "" is falsy,
 * and EVERY other value (objects, arrays, functions) is truthy. The old form
 * fell through to the numeric test for boxed values, so a boxed function or
 * object came out FALSY (its .n is 0) - `x?.toFixed ? "has" : "no"` printed
 * "no" for a perfectly good method. */
static inline int mochi_val_bool(mochi_val v) {
    if (v.t == 2) return (int)v.n;
    if (v.t == 3 || v.t == 6) return 0;          /* null / undefined */
    if (v.t == 1) return (v.s && v.s[0] != 0);    /* string */
    if (v.t == 0) return (v.n != 0 && v.n == v.n); /* number, NaN is falsy */
    return 1;                                     /* objects, arrays, functions */
}

/* ---------- dynamic array ops ---------- */
static inline mochi_array *mochi_array_new(void) {
    mochi_array *a = (mochi_array *)CMC_ALLOC(sizeof(mochi_array));
    a->len = 0; a->cap = 4;
    a->items = (mochi_val *)CMC_ALLOC(sizeof(mochi_val) * 4);
    return a;
}
/* unbox a possibly-array mochi_val: NULL-safe empty array when not an array */
static mochi_array *mochi_arr_or_empty(mochi_val v) {
    static mochi_array *empty = NULL;
    if (v.t == 4 && v.p) return (mochi_array *)v.p;
    /* array-like module (e.g. a TemplateStringsArray): its "__items" backing
     * array is the iteration/join source, same convention Array.from uses */
    if (mochi_is_module(v)) {
        mochi_val iv = mochi_module_get((CmcModule *)v.p, "__items");
        if (iv.t == 4 && iv.p) return (mochi_array *)iv.p;
    }
    if (!empty) empty = mochi_array_new();
    return empty;
}
/* num.toString(10) / (0.1+0.2).toFixed(2): a fixed set of digit positions.
 * Returns a fresh (strdup'd) string so several calls in one expression do not
 * clobber each other through a shared buffer. */
static inline const char *mochi_num_fixed(double v, int digits) {
    char *buf = (char *)malloc(32);
    if (!buf) return "";
    if (digits < 0) digits = 0;
    if (digits > 20) digits = 20;
    snprintf(buf, 32, "%.*f", digits, v);
    return buf;
}
/* Number.prototype.toFixed as a first-class method value: `(1.5).toFixed(2)`
 * lowered as a *property read* (`x?.toFixed`) hands this boxed shim back. The
 * receiver arrives through the dynamic this-stack (mochi_invoke pushes it), so
 * the digits argument alone goes in argv. */
static mochi_val mochi_num_tofixed_shim(int argc, mochi_val *argv, void *env) {
    (void)env;
    double v = mochi_val_num(mochi_this());
    int digits = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
    return mochi_str(mochi_num_fixed(v, digits));
}

/* Array literal with spread elements. `mochi_spread_val()` tags a spliced
 * operand with t == 7; here those tags are replaced by the spliced items, so
 * `[...a, ...b, c]` behaves exactly like the JS concatenation. */
static inline mochi_array *mochi_array_lit_spread(mochi_val *items, size_t n) {
    mochi_array *a = mochi_array_new();
    for (size_t i = 0; i < n; i++) {
        if (items[i].t == 7) {
            mochi_array *src = (mochi_array *)items[i].p;
            if (src) for (size_t j = 0; j < src->len; j++) mochi_array_push(a, src->items[j]);
            continue;
        }
        mochi_array_push(a, items[i]);
    }
    return a;
}

static inline void mochi_array_push(mochi_array *a, mochi_val v) {
    if (a->len == a->cap) {
        int nc = a->cap * 2;
        mochi_val *ni = (mochi_val *)CMC_ALLOC(sizeof(mochi_val) * nc);
        if (a->len) memcpy(ni, a->items, sizeof(mochi_val) * a->len);
        a->items = ni; a->cap = nc;
    }
    a->items[a->len++] = v;
}
/* ---------- built-in object constructors ---------- */
static mochi_val mochi_builtin_obj(const char *name) {
    CmcModule *m = mochi_module_new();
    mochi_module_set(m, "__name", mochi_str(name));
    return mochi_obj_box(m);
}
static mochi_val mochi_new_map(mochi_val init) {
    mochi_val o = mochi_builtin_obj("Map");
    CmcModule *m = (CmcModule *)o.p;
    /* new Map([[k,v], ...]) — seed from an array of pairs; non-pair elements
     * are skipped (JS would throw, but silent-skip matches this runtime's
     * tolerant posture elsewhere) */
    if (init.t == 4 && init.p) {
        mochi_array *a = (mochi_array *)init.p;
        for (int i = 0; i < a->len; i++) {
            mochi_val pair = a->items[i];
            if (pair.t != 4 || !pair.p) continue;
            mochi_array *pr = (mochi_array *)pair.p;
            if (pr->len < 2) continue;
            mochi_module_set(m, mochi_val_str(pr->items[0]), pr->items[1]);
        }
    }
    return o;
}
static mochi_val mochi_new_set(mochi_val init) {
    mochi_val o = mochi_builtin_obj("Set");
    CmcModule *m = (CmcModule *)o.p;
    mochi_array *a = mochi_array_new();
    mochi_array *src = mochi_arr_or_empty(init);
    for (int i = 0; i < src->len; i++) {
        int dup = 0;
        for (int j = 0; j < a->len; j++)
            if (mochi_val_strict_eq(a->items[j], src->items[i])) { dup = 1; break; }
        if (!dup) mochi_array_push(a, src->items[i]);
    }
    mochi_module_set(m, "__items", mochi_arr_box(a));
    return o;
}
static mochi_val mochi_new_arraybuffer(mochi_val nv) {
    int n = (int)mochi_val_num(nv);
    if (!(n > 0)) n = 0;   /* NaN / negative -> 0 */
    mochi_val o = mochi_builtin_obj("ArrayBuffer");
    CmcModule *m = (CmcModule *)o.p;
    mochi_array *a = mochi_array_new();
    if (n < 0) n = 0;
    for (int i = 0; i < n; i++) mochi_array_push(a, mochi_num(0));
    mochi_module_set(m, "__items", mochi_arr_box(a));
    return o;
}
static mochi_val mochi_new_uint8(mochi_val buf) {
    mochi_val o = mochi_builtin_obj("Uint8Array");
    CmcModule *m = (CmcModule *)o.p;
    mochi_module_set(m, "__buf", buf);
    return o;
}
static mochi_val mochi_new_proxy(mochi_val target, mochi_val handler) {
    mochi_val o = mochi_builtin_obj("Proxy");
    CmcModule *m = (CmcModule *)o.p;
    mochi_module_set(m, "__target", target);
    mochi_module_set(m, "__handler", handler);
    return o;
}
static mochi_val mochi_new_error(mochi_val msgv) {
    mochi_val o = mochi_builtin_obj("Error");
    CmcModule *m = (CmcModule *)o.p;
    mochi_module_set(m, "message", msgv);
    return o;
}
static mochi_val mochi_new_fn_instance(mochi_val fn, int argc, mochi_val *argv) {
    mochi_val o = mochi_builtin_obj("Object");
    CmcModule *m = (CmcModule *)o.p;
    mochi_val proto = mochi_is_fn(fn) ? mochi_val_get(fn, "prototype") : mochi_undef();
    if (mochi_is_module(proto)) mochi_module_set(m, "__proto", proto);
    mochi_push_this(o);
    mochi_call(fn, argc, argv);
    mochi_pop_this();
    return o;
}
/* ---- spread support for array literals: `[...a, ...b, c]` ----
 * A spread element is tagged (`.t == 7`) and carries an already-built
 * mochi_array of the elements it contributes. Iterating a real array puts its
 * items in; iterating a string puts its one-character strings in; anything else
 * contributes the value itself (JS would throw for a non-iterable). */
static inline mochi_val mochi_spread_val(mochi_val v) {
    mochi_val x; x.t = 7; x.n = 0; x.s = 0; x.p = NULL;
    if (v.t == 4) { x.p = v.p; return x; }          /* array: splice its items */
    if (v.t == 1) {                                /* string: one char each */
        mochi_array *a = mochi_array_new();
        const char *s = v.s ? v.s : "";
        for (size_t i = 0; s[i]; i++) {
            char ch[2]; ch[0] = s[i]; ch[1] = 0;
            mochi_array_push(a, mochi_str(mochi_map_strdup(ch)));
        }
        x.p = a;
        return x;
    }
    {                                              /* not iterable: single item */
        mochi_array *a = mochi_array_new();
        mochi_array_push(a, v);
        x.p = a;
    }
    return x;
}

static inline mochi_array *mochi_array_lit(mochi_val *v, int n) {
    mochi_array *a = mochi_array_new();
    for (int i = 0; i < n; i++) mochi_array_push(a, v[i]);
    return a;
}
static inline mochi_val mochi_array_get(mochi_array *a, int i) {
    return (i >= 0 && i < a->len) ? a->items[i] : mochi_undef();
}
static inline mochi_val mochi_array_pop(mochi_array *a) {
    return a->len ? a->items[--a->len] : mochi_undef();
}
static inline void mochi_array_set(mochi_array *a, int i, mochi_val v) {
    if (i >= 0 && i < a->len) a->items[i] = v;
}
/* ---------- generator objects (yield values collected by the emitter) ---------- */
typedef struct { mochi_array *vals; int idx; } CmcGenState;
static mochi_val cmc_gen_next_shim(int argc, mochi_val *argv, void *env) {
    CmcGenState *g = (CmcGenState *)env;
    CmcModule *r = mochi_module_new();
    (void)argc; (void)argv;
    if (g && g->vals && g->idx < g->vals->len) {
        mochi_module_set(r, "value", mochi_array_get(g->vals, g->idx++));
        mochi_module_set(r, "done", mochi_bool(0));
    } else {
        mochi_module_set(r, "value", mochi_undef());
        mochi_module_set(r, "done", mochi_bool(1));
    }
    return mochi_obj_box(r);
}
static mochi_val cmc_generator_box(mochi_array *vals) {
    CmcGenState *g = (CmcGenState *)CMC_ALLOC(sizeof(CmcGenState));
    CmcModule *m = mochi_module_new();
    g->vals = vals; g->idx = 0;
    mochi_module_set(m, "next", mochi_fn_box_n(cmc_gen_next_shim, g, "next"));
    return mochi_obj_box(m);
}
static inline mochi_array *mochi_array_slice(mochi_array *a, int s, int e) {
    mochi_array *r = mochi_array_new();
    int n = a->len;
    if (s < 0) s = n + s;
    if (s < 0) s = 0;
    if (e < 0) e = n + e;
    if (e < 0) e = 0;
    if (e > n) e = n;
    for (int i = s; i < e; i++) mochi_array_push(r, a->items[i]);
    return r;
}
static inline mochi_array *mochi_array_from_argv(mochi_val *argv, int start, int argc) {
    mochi_array *r = mochi_array_new();
    for (int i = start; i < argc; i++) mochi_array_push(r, argv[i]);
    return r;
}
static inline mochi_array *mochi_array_reverse(mochi_array *a) {
    /* in place, JS-mutating semantics; returns the same array */
    for (int i = 0, j = a->len - 1; i < j; i++, j--) {
        mochi_val t = a->items[i]; a->items[i] = a->items[j]; a->items[j] = t;
    }
    return a;
}
static inline mochi_val mochi_array_shift(mochi_array *a) {
    if (!a->len) return mochi_undef();
    mochi_val v = a->items[0];
    for (int i = 1; i < a->len; i++) a->items[i-1] = a->items[i];
    a->len--; return v;
}
static inline void mochi_array_unshift(mochi_array *a, mochi_val v) {
    mochi_array_push(a, mochi_null());
    for (int i = a->len - 1; i > 0; i--) a->items[i] = a->items[i-1];
    a->items[0] = v;
}
static inline int mochi_val_cmp(mochi_val a, mochi_val b) {
    int na = (a.t == 0 || a.t == 2), nb = (b.t == 0 || b.t == 2);
    if (na && nb) return mochi_val_num(a) < mochi_val_num(b) ? -1 : (mochi_val_num(a) > mochi_val_num(b) ? 1 : 0);
    if (na) return -1;                 /* numbers sort before strings (JS) */
    if (nb) return 1;
    return strcmp(mochi_val_str(a), mochi_val_str(b));
}
/* JS splice: remove `del` items at `start`, insert `ins` (may be NULL),
 * return the removed items. */
static inline mochi_array *mochi_array_splice(mochi_array *a, int start, int del, mochi_array *ins) {
    int n = a->len;
    if (start < 0) start = n + start;
    if (start < 0) start = 0;
    if (start > n) start = n;
    if (del < 0) del = 0;
    if (del > n - start) del = n - start;
    mochi_array *rem = mochi_array_new(), *r = mochi_array_new();
    for (int i = 0; i < del; i++) mochi_array_push(rem, a->items[start + i]);
    for (int i = 0; i < start; i++) mochi_array_push(r, a->items[i]);
    if (ins) for (int i = 0; i < ins->len; i++) mochi_array_push(r, ins->items[i]);
    for (int i = start + del; i < n; i++) mochi_array_push(r, a->items[i]);
    a->items = r->items; a->len = r->len; a->cap = r->cap;
    return rem;
}
static inline mochi_array *mochi_array_concat(mochi_array *a, mochi_array *b) {
    mochi_array *r = mochi_array_new();
    for (int i = 0; i < a->len; i++) mochi_array_push(r, a->items[i]);
    if (b) for (int i = 0; i < b->len; i++) mochi_array_push(r, b->items[i]);
    return r;
}
static inline mochi_array *mochi_array_sort(mochi_array *a) {
    /* insertion sort: small arrays, stable, no qsort comparator context */
    for (int i = 1; i < a->len; i++) {
        mochi_val v = a->items[i]; int j = i - 1;
        while (j >= 0 && mochi_val_cmp(a->items[j], v) > 0) { a->items[j+1] = a->items[j]; j--; }
        a->items[j+1] = v;
    }
    return a;
}
static inline mochi_array *mochi_array_fill(mochi_array *a, mochi_val v, int s, int e) {
    int n = a->len;
    if (s < 0) s = n + s; if (s < 0) s = 0;
    if (e < 0) e = n + e; if (e > n) e = n;
    for (int i = s; i < e; i++) a->items[i] = v;
    return a;
}
static inline mochi_val mochi_array_at(mochi_array *a, int i) {
    if (i < 0) i += a->len;
    return (i >= 0 && i < a->len) ? a->items[i] : mochi_undef();
}
static inline int mochi_array_last_index_of(mochi_array *a, double v) {
    for (int i = a->len - 1; i >= 0; i--)
        if (a->items[i].t == 0 && mochi_val_num(a->items[i]) == v) return i;
    return -1;
}
static inline mochi_array *mochi_array_entries(mochi_array *a) {
    mochi_array *r = mochi_array_new();
    for (int i = 0; i < a->len; i++) {
        mochi_array *pair = mochi_array_new();
        mochi_array_push(pair, mochi_num((double)i));
        mochi_array_push(pair, a->items[i]);
        mochi_array_push(r, mochi_arr_box(pair));
    }
    return r;
}
/* String.raw`a\nb${x}c` - tagged template call: chunk text keeps its escape
 * sequences as written, and each substitution is String()-coerced. */
static mochi_val mochi_str_raw(int nq, const char *quasis[], int ns, mochi_val subs[]) {
    char *buf = (char *)malloc(1); size_t len = 0, cap = 1;
    buf[0] = 0;
    for (int i = 0; i < nq; i++) {
        if (!quasis[i]) continue;
        size_t l = strlen(quasis[i]);
        while (len + l + 1 > cap) { cap *= 2; char *nb = (char *)realloc(buf, cap); if (!nb) break; buf = nb; }
        memcpy(buf + len, quasis[i], l); len += l; buf[len] = 0;
        if (i < ns) {
            const char *s = mochi_val_str(subs[i]);
            if (s) { size_t sl = strlen(s);
                while (len + sl + 1 > cap) { cap *= 2; char *nb = (char *)realloc(buf, cap); if (!nb) break; buf = nb; }
                memcpy(buf + len, s, sl); len += sl; buf[len] = 0; }
        }
    }
    return mochi_str(mochi_map_strdup(buf));
}
/* A TemplateStringsArray for a generic tagged template: a boxed object whose
 * "0..n-1" properties are the cooked chunks, whose `raw` is a boxed array of
 * the raw (undecoded) chunks, and whose `length` is the chunk count — exactly
 * what `tag\`a${x}b\`` passes as its first argument in JS. */
static mochi_val mochi_template_strings(int nq, const char *cooked[], int nr, const char *raw[]) {
    CmcModule *m = mochi_module_new();
    for (int i = 0; i < nq; i++) {
        char k[16]; snprintf(k, sizeof k, "%d", i);
        mochi_module_set(m, k, mochi_str(cooked[i] ? cooked[i] : ""));
    }
    mochi_array *ra = mochi_array_new();
    for (int i = 0; i < nr; i++) mochi_array_push(ra, mochi_str(raw[i] ? raw[i] : ""));
    mochi_module_set(m, "raw", mochi_arr_box(ra));
    mochi_array *items = mochi_array_new();
    for (int i = 0; i < nq; i++) mochi_array_push(items, mochi_str(cooked[i] ? cooked[i] : ""));
    mochi_module_set(m, "__items", mochi_arr_box(items));
    mochi_module_set(m, "length", mochi_num((double)nq));
    return mochi_obj_box(m);
}
static void mochi_flat_into(mochi_array *out, mochi_array *a, int depth) {
    for (int i = 0; i < a->len; i++) {
        if (a->items[i].t == 4 && a->items[i].p && depth > 0) {
            mochi_flat_into(out, (mochi_array *)a->items[i].p, depth - 1);
        } else mochi_array_push(out, a->items[i]);
    }
}
static inline mochi_array *mochi_array_flat_depth(mochi_array *a, int depth) {
    mochi_array *r = mochi_array_new();
    mochi_flat_into(r, a, depth);
    return r;
}
static inline mochi_array *mochi_array_flat(mochi_array *a) {
    mochi_array *r = mochi_array_new();
    for (int i = 0; i < a->len; i++) {
        if (a->items[i].t == 4 && a->items[i].p) {
            mochi_array *in = (mochi_array *)a->items[i].p;
            for (int j = 0; j < in->len; j++) mochi_array_push(r, in->items[j]);
        } else mochi_array_push(r, a->items[i]);
    }
    return r;
}
static inline int mochi_array_index_of(mochi_array *a, double v) {
    for (int i = 0; i < a->len; i++)
        if (a->items[i].t == 0 && mochi_val_num(a->items[i]) == v) return i;
    return -1;
}
/* JS indexOf uses === (strict) per element, so a string/bool/object argument
 * must be compared by tag+value, never coerced to a number. */
static inline int mochi_array_index_of_val(mochi_array *a, mochi_val v) {
    for (int i = 0; i < a->len; i++)
        if (mochi_val_strict_eq(a->items[i], v)) return i;
    return -1;
}
static inline int mochi_array_includes_val(mochi_array *a, mochi_val v) {
    return mochi_array_index_of_val(a, v) >= 0;
}
/* console.log(...arr): node joins the spread elements with a single space and
 * prints each the same way console.log(x) would (an array element is shown
 * inspected, everything else via its string form). A raw array printed whole
 * shows as "[ ... ]" instead, which is NOT what `...arr` means. */
static inline const char *mochi_array_inspect(mochi_array *a);
static const char *mochi_array_log(mochi_array *a) {
    static char buf[8192];
    int off = 0;
    if (!a) { buf[0] = 0; return buf; }
    for (size_t i = 0; i < a->len && off < (int)sizeof(buf) - 1; i++) {
        mochi_val v = a->items[i];
        if (i) off += snprintf(buf + off, sizeof(buf) - off, " ");
        if (v.t == 4)
            off += snprintf(buf + off, sizeof(buf) - off, "%s", mochi_array_inspect((mochi_array *)v.p));
        else
            off += snprintf(buf + off, sizeof(buf) - off, "%s", mochi_val_str(v));
    }
    buf[off < (int)sizeof(buf) - 1 ? off : (int)sizeof(buf) - 1] = 0;
    return buf;
}
static inline int mochi_array_includes(mochi_array *a, double v) {
    return mochi_array_index_of(a, v) >= 0;
}
static inline const char *mochi_array_join(mochi_array *a, const char *sep) {
    size_t need = 1, sl = strlen(sep);
    for (int i = 0; i < a->len; i++) need += (a->items[i].t == 1 ? strlen(a->items[i].s) : 256) + sl;
    char *out = (char *)CMC_ALLOC(need); out[0] = 0; size_t o = 0;
    for (int i = 0; i < a->len; i++) {
        if (i) { memcpy(out + o, sep, sl); o += sl; }
        mochi_val iv = a->items[i];
        /* Array.prototype.join renders null/undefined as the EMPTY string,
         * a nested array flattened, and everything else like String(x). */
        const char *ns = (iv.t == 1) ? iv.s
                       : (iv.t == 3 || iv.t == 6) ? "" : mochi_val_str(iv);
        o += (size_t)snprintf(out + o, need - o, "%s", ns ? ns : "");
    }
    out[o] = 0; return out;
}
/* Node-style inspect: `[ 10, 20, 30 ]` with 'single' quotes for strings. */
static inline const char *mochi_array_json(mochi_array *a) {
    static char b[4][4096]; static int bi = 0; bi = (bi + 1) & 3;
    char *buf = b[bi]; int off = 0;
    off += snprintf(buf+off, 4096 - off, "[");
    if (a) for (int i = 0; i < a->len && off < 4000; i++) {
        if (i) off += snprintf(buf+off, 4096 - off, ",");
        off += snprintf(buf+off, 4096 - off, "%s", mochi_val_json(a->items[i]));
    }
    snprintf(buf+off, 4096 - off, "]");
    return buf;
}
static void mochi_json_ws(const char **pp) {
    while (**pp == ' ' || **pp == '\t' || **pp == '\r' || **pp == '\n') (*pp)++;
}
static int mochi_json_hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 0;
}
static const char *mochi_json_str(const char **pp) {
    const char *p = *pp;
    char *out = (char *)CMC_ALLOC(1024); size_t n = 0;
    if (*p == '"') p++;
    while (*p && *p != '"' && n < 1022) {
        if (*p == '\\') {
            p++;
            switch (*p) {
            case 'n': out[n++] = '\n'; p++; break;
            case 'r': out[n++] = '\r'; p++; break;
            case 't': out[n++] = '\t'; p++; break;
            case 'b': out[n++] = '\b'; p++; break;
            case 'f': out[n++] = '\f'; p++; break;
            case 'u': {
                int cp = 0; p++;
                for (int i = 0; i < 4 && *p; i++) cp = cp * 16 + mochi_json_hex(*p++);
                if (cp < 128) out[n++] = (char)cp;
                else if (cp < 2048) { out[n++] = (char)(0xc0 | (cp >> 6)); out[n++] = (char)(0x80 | (cp & 63)); }
                else { out[n++] = (char)(0xe0 | (cp >> 12)); out[n++] = (char)(0x80 | ((cp >> 6) & 63)); out[n++] = (char)(0x80 | (cp & 63)); }
                break;
            }
            default: out[n++] = *p++; break;
            }
        } else out[n++] = *p++;
    }
    if (*p) p++;
    *pp = p; out[n] = 0;
    return out;
}
static mochi_val mochi_json_value(const char **pp) {
    mochi_json_ws(pp);
    const char *p = *pp;
    if (*p == '"') return mochi_str(mochi_json_str(pp));
    if (*p == '{') {
        p++; mochi_json_ws(&p);
        CmcModule *m = mochi_module_new();
        if (*p == '}') { *pp = p + 1; return mochi_obj_box(m); }
        while (*p) {
            mochi_json_ws(&p);
            const char *key = mochi_json_str(&p);
            mochi_json_ws(&p);
            if (*p == ':') p++;
            mochi_module_set(m, key, mochi_json_value(&p));
            mochi_json_ws(&p);
            if (*p == ',') { p++; continue; }
            if (*p == '}') { p++; break; }
        }
        *pp = p; return mochi_obj_box(m);
    }
    if (*p == '[') {
        p++; mochi_json_ws(&p);
        mochi_array *a = mochi_array_new();
        if (*p == ']') { *pp = p + 1; return mochi_arr_box(a); }
        while (*p) {
            mochi_array_push(a, mochi_json_value(&p));
            mochi_json_ws(&p);
            if (*p == ',') { p++; continue; }
            if (*p == ']') { p++; break; }
        }
        *pp = p; return mochi_arr_box(a);
    }
    if (!strncmp(p, "true", 4)) { *pp = p + 4; return mochi_bool(1); }
    if (!strncmp(p, "false", 5)) { *pp = p + 5; return mochi_bool(0); }
    if (!strncmp(p, "null", 4)) { *pp = p + 4; return mochi_null(); }
    char *end = NULL; double v = strtod(p, &end);
    *pp = end && end > p ? end : p + 1;
    return mochi_num(v);
}
static CmcModule *mochi_json_parse(const char *src) {
    const char *p = src ? src : "";
    mochi_val v = mochi_json_value(&p);
    if (v.t == 5 && v.p && ((CmcModule *)v.p)->magic == CMC_MODULE_MAGIC)
        return (CmcModule *)v.p;
    CmcModule *m = mochi_module_new();
    mochi_module_set(m, "value", v);
    return m;
}
static const char *mochi_json_stringify(CmcModule *m) {
    static char b[4][4096]; static int bi = 0; bi = (bi + 1) & 3;
    char *buf = b[bi]; int off = 0;
    off += snprintf(buf, 4096, "{");
    int first = 1;
    for (MochiMapEntry *e = m && m->map ? m->map->head : NULL; e; e = e->next) {
        if (!strcmp(e->key, "__name")) continue;
        if (off >= 4000) break;
        if (!first) off += snprintf(buf + off, 4096 - off, ",");
        first = 0;
        off += snprintf(buf + off, 4096 - off, "%s:", mochi_val_json(mochi_str(e->key)));
        off += snprintf(buf + off, 4096 - off, "%s", mochi_val_json(e->val));
    }
    snprintf(buf + off, 4096 - off, "}");
    return buf;
}
/* The log form of a raw array pointer: identical semantics to
 * mochi_val_inspect on a boxed array — nested containers must recurse
 * (node prints `[ [ 1, 2 ], [ 3 ] ]`, the old per-type switch printed `...`
 * for any non-scalar element) and an empty array is `[]`, not `[  ]`.
 * Delegating to mochi_val_inspect also means one renderer and the same
 * rotating-buffer ownership, so several sibling prints can coexist. */
static inline const char *mochi_array_inspect(mochi_array *a) {
    mochi_val v; v.t = 4; v.n = 0; v.s = NULL; v.p = a;
    return mochi_val_inspect(v);
}

/* ---------- string helpers (only when the program uses them) ---------- */
static inline const char *mochi_concat(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    char *o = (char *)CMC_ALLOC(la + lb + 1);
    memcpy(o, a, la); memcpy(o + la, b, lb + 1); return o;
}
static inline const char *mochi_num_to_str(double v) {
    const char *src = mochi_fmt_num_js(v);
    size_t l = strlen(src);
    char *o = (char *)CMC_ALLOC(l + 1); memcpy(o, src, l + 1); return o;
}
static inline const char *mochi_toupper(const char *s) {
    size_t l = strlen(s); char *o = (char *)CMC_ALLOC(l + 1);
    for (size_t i = 0; i < l; i++) { char c = s[i]; o[i] = (c >= 'a' && c <= 'z') ? c - 32 : c; }
    o[l] = 0; return o;
}
/* --- dynamic receiver dispatch: a mochi_val may hold a string or an array,
 * so the method has to be chosen at runtime (JS semantics) --- */
static inline const char *mochi_slice(const char *s, int a, int b);
static inline mochi_array *mochi_array_slice(mochi_array *a, int s, int e);
static inline mochi_val mochi_array_at(mochi_array *a, int i);
static inline const char *mochi_str_at(const char *s, int i);
static inline int mochi_str_last_index_of(const char *s, const char *needle);
static inline const char *mochi_str_concat2(const char *a, const char *b);
static inline int mochi_index_of(const char *s, const char *needle, int from);
static inline int mochi_includes(const char *s, const char *sub);
static inline mochi_array *mochi_array_concat(mochi_array *a, mochi_array *b);
static inline int mochi_val_length(mochi_val v) {
    if (v.t == 4 && v.p) return ((mochi_array *)v.p)->len;
    if (v.t == 1 && v.s) return (int)strlen(v.s);
    if (mochi_is_module(v)) {
        CmcModule *m = (CmcModule *)v.p;
        /* A module answers .length via its own length property when present
         * (e.g. a TemplateStringsArray sets "length" to its chunk count). */
        mochi_val lv = mochi_module_get(m, "length");
        if (lv.t == 0) return (int)lv.n;
        mochi_val nv = mochi_module_get(m, "__name");
        const char *nm = nv.t == 1 ? nv.s : "";
        if (!strcmp(nm, "Set") || !strcmp(nm, "ArrayBuffer")) {
            mochi_val iv = mochi_module_get(m, "__items");
            return iv.t == 4 && iv.p ? ((mochi_array *)iv.p)->len : 0;
        }
        if (!strcmp(nm, "Uint8Array")) {
            mochi_val b = mochi_module_get(m, "__buf");
            if (mochi_is_module(b)) return mochi_val_length(b);
        }
    }
    return 0;
}
static inline mochi_val mochi_dyn_slice(mochi_val v, int a, int b) {
    if (v.t == 4 && v.p) return mochi_arr_box(mochi_array_slice((mochi_array *)v.p, a, b));
    if (v.t == 1 && v.s) return mochi_str(mochi_slice(v.s, a, b));
    return mochi_undef();
}
static inline int mochi_dyn_index_of(mochi_val v, const char *needle) {
    if (v.t == 4 && v.p) {
        mochi_array *a = (mochi_array *)v.p;
        for (int i = 0; i < a->len; i++)
            if (a->items[i].t == 1 && a->items[i].s && !strcmp(a->items[i].s, needle)) return i;
        return -1;
    }
    if (v.t == 1 && v.s) return mochi_index_of(v.s, needle, 0);
    return -1;
}
static inline int mochi_dyn_last_index_of(mochi_val v, const char *needle) {
    if (v.t == 4 && v.p) {
        mochi_array *a = (mochi_array *)v.p;
        for (int i = a->len - 1; i >= 0; i--)
            if (a->items[i].t == 1 && a->items[i].s && !strcmp(a->items[i].s, needle)) return i;
        return -1;
    }
    if (v.t == 1 && v.s) return mochi_str_last_index_of(v.s, needle);
    return -1;
}
static inline int mochi_dyn_includes(mochi_val v, const char *needle) {
    if (v.t == 4 && v.p) {
        mochi_array *a = (mochi_array *)v.p;
        for (int i = 0; i < a->len; i++)
            if (a->items[i].t == 1 && a->items[i].s && !strcmp(a->items[i].s, needle)) return 1;
        return 0;
    }
    if (v.t == 1 && v.s) return mochi_includes(v.s, needle);
    return 0;
}
static inline mochi_val mochi_dyn_at(mochi_val v, int i) {
    if (v.t == 4 && v.p) return mochi_array_at((mochi_array *)v.p, i);
    if (v.t == 1 && v.s) return mochi_str(mochi_str_at(v.s, i));
    return mochi_undef();
}
/* JS `+` on two tagged values: string + anything is CONCATENATION ("1"+"two"),
- * otherwise numeric addition. mochi_val_num(a)+mochi_val_num(b) alone loses
 * the string case (1+"two" would give 1 instead of "1two"). */
static inline mochi_val mochi_dyn_add(mochi_val a, mochi_val b) {
    if (a.t == 1 || b.t == 1)
        return mochi_str(mochi_str_concat2(mochi_val_str(a), mochi_val_str(b)));
    return mochi_num(mochi_val_num(a) + mochi_val_num(b));
}
static inline mochi_val mochi_dyn_concat(mochi_val v, mochi_val other) {
    if (v.t == 4 && v.p) {
        mochi_array *r = mochi_array_concat((mochi_array *)v.p, NULL);
        mochi_array_push(r, other);
        return mochi_arr_box(r);
    }
    if (v.t == 1 && v.s) {
        const char *o = other.t == 1 && other.s ? other.s : mochi_val_str(other);
        return mochi_str(mochi_str_concat2(v.s, o));
    }
    return mochi_undef();
}
/* unbox a mochi_val for string-typed callback shims */
static inline const char *mochi_str_or_empty(mochi_val v) {
    if (v.t == 1 && v.s) return v.s;
    /* JS string coercion of nullish is "null"/"undefined", not "" — a "" here
     * silently dropped the segment in `"" + nullish` and in shim params that
     * received fewer arguments than declared. */
    if (v.t == 3) return "null";
    if (v.t == 6) return "undefined";
    return mochi_val_str_js(v);
}
static inline const char *mochi_tolower(const char *s) {
    size_t l = strlen(s); char *o = (char *)CMC_ALLOC(l + 1);
    for (size_t i = 0; i < l; i++) { char c = s[i]; o[i] = (c >= 'A' && c <= 'Z') ? c + 32 : c; }
    o[l] = 0; return o;
}
static inline const char *mochi_char_at(const char *s, int i) {
    static char b[2];
    if (i < 0 || (size_t)i >= strlen(s)) return "";
    b[0] = s[i]; b[1] = 0; return b;
}
/* s[i]: a one-character string in range, undefined out of range (JS). charAt's
 * "" is NOT correct here -- that is charAt's own contract, bracket indexing
 * returns undefined. */
static inline mochi_val mochi_str_index(const char *s, int i) {
    if (i < 0 || (size_t)i >= strlen(s)) return mochi_undef();
    char b[2]; b[0] = s[i]; b[1] = 0;
    return mochi_str(b);
}
static inline const char *mochi_substr(const char *s, int st, int len) {
    size_t l = strlen(s);
    if (st < 0 || st >= (int)l) return "";
    if (len < 0 || len > (int)l - st) len = (int)l - st;
    char *o = (char *)CMC_ALLOC(len + 1); memcpy(o, s + st, len); o[len] = 0; return o;
}
static inline int mochi_index_of(const char *s, const char *needle, int from) {
    if (from < 0) from = 0; if ((size_t)from > strlen(s)) return -1;
    const char *p = strstr(s + from, needle);
    return p ? (int)(p - s) : -1;
}
static inline const char *mochi_trim(const char *s) {
    size_t l = strlen(s), a = 0, b = l;
    while (a < l && (s[a] == ' ' || s[a] == '\n' || s[a] == '\t' || s[a] == '\r')) a++;
    while (b > a && (s[b-1] == ' ' || s[b-1] == '\n' || s[b-1] == '\t' || s[b-1] == '\r')) b--;
    char *o = (char *)CMC_ALLOC(b - a + 1); memcpy(o, s + a, b - a); o[b - a] = 0; return o;
}
static inline int mochi_includes(const char *s, const char *sub) { return strstr(s, sub) != NULL; }
static inline int mochi_starts_with(const char *s, const char *pre) { return strncmp(s, pre, strlen(pre)) == 0; }
static inline int mochi_ends_with(const char *s, const char *suf) {
    size_t ls = strlen(s), lf = strlen(suf);
    return ls >= lf && strcmp(s + ls - lf, suf) == 0;
}
static inline const char *mochi_slice(const char *s, int st, int en) {
    size_t l = strlen(s);
    if (st < 0) st = (int)l + st; if (en < 0) en = (int)l + en;
    if (st < 0) st = 0; if (en > (int)l) en = (int)l; if (en < st) en = st;
    return mochi_substr(s, st, en - st);
}
static inline const char *mochi_repeat(const char *s, int n) {
    if (n <= 0) return "";
    size_t l = strlen(s);
    char *o = (char *)CMC_ALLOC(l * n + 1);
    for (int i = 0; i < n; i++) memcpy(o + i * l, s, l);
    o[l * n] = 0; return o;
}
static inline const char *mochi_replace(const char *s, const char *from, const char *to) {
    const char *p = strstr(s, from);
    if (!p) return s;
    size_t lf = strlen(from), lt = strlen(to);
    size_t before = (size_t)(p - s), l = strlen(s);
    char *o = (char *)CMC_ALLOC(l - lf + lt + 1);
    memcpy(o, s, before); memcpy(o + before, to, lt);
    memcpy(o + before + lt, p + lf, l - before - lf + 1);
    return o;
}
static inline const char *mochi_replace_first(const char *s, const char *from, const char *to) {
    /* JS String.prototype.replace: only the FIRST match is replaced. */
    const char *h = strstr(s, from);
    if (!h) return s;
    size_t lf = strlen(from), lt = strlen(to), l = strlen(s);
    size_t before = (size_t)(h - s);
    char *o = (char *)CMC_ALLOC(l + lt + 1);
    memcpy(o, s, before);
    memcpy(o + before, to, lt);
    memcpy(o + before + lt, h + lf, l - before - lf + 1);
    return o;
}
static inline const char *mochi_replace_all(const char *s, const char *from, const char *to) {
    if (!*from) return s;
    size_t lf = strlen(from), lt = strlen(to), l = strlen(s);
    size_t count = 0;
    for (const char *p = strstr(s, from); p; p = strstr(p + lf, from)) count++;
    if (!count) return s;
    char *o = (char *)CMC_ALLOC(l + count * (lt > lf ? lt - lf : 0) + 1);
    char *w = o;
    const char *p = s;
    for (const char *h = strstr(p, from); h; h = strstr(p, from)) {
        memcpy(w, p, (size_t)(h - p)); w += h - p;
        memcpy(w, to, lt); w += lt;
        p = h + lf;
    }
    size_t rest = strlen(p); memcpy(w, p, rest); w[rest] = 0;
    return o;
}
static inline int mochi_str_last_index_of(const char *s, const char *needle) {
    int ls = (int)strlen(s), ln = (int)strlen(needle);
    for (int i = ls - ln; i >= 0; i--)
        if (!strncmp(s + i, needle, (size_t)ln)) return i;
    return -1;
}
static inline double mochi_char_code_at(const char *s, int i) {   /* JS: NaN out of range, not -1 */
    if (i < 0 || (size_t)i >= strlen(s)) return NAN;
    return (double)(unsigned char)s[i];
}
static inline const char *mochi_str_concat2(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    char *o = (char *)CMC_ALLOC(la + lb + 1);
    memcpy(o, a, la); memcpy(o + la, b, lb); o[la + lb] = 0;
    return o;
}
static inline const char *mochi_str_at(const char *s, int i) {
    if (i < 0) i += (int)strlen(s);
    if (i < 0 || (size_t)i >= strlen(s)) return "undefined";
    static char b[2]; b[0] = s[i]; b[1] = 0; return b;
}
/* JS substring(start, end): end exclusive, negatives wrap, args swap */
static inline const char *mochi_substring(const char *s, int st, int en) {
    int l = (int)strlen(s);
    if (st < 0) st = 0; if (en < 0) en = 0;
    if (st > l) st = l; if (en > l) en = l;
    if (st > en) { int t = st; st = en; en = t; }
    return mochi_substr(s, st, en - st);
}
static inline mochi_array *mochi_split_limit(const char *s, const char *sep, int limit) {
    mochi_array *a = mochi_array_new();
    if (limit <= 0) return a;
    size_t sl = strlen(sep);
    const char *start = s;
    while (a->len < limit) {
        const char *p = sl ? strstr(start, sep) : NULL;
        if (!p) { mochi_array_push(a, mochi_str(start)); break; }
        size_t n = (size_t)(p - start);
        char *t = (char *)CMC_ALLOC(n + 1); memcpy(t, start, n); t[n] = 0;
        mochi_array_push(a, mochi_str(t));
        start = p + sl;
    }
    return a;
}
static inline mochi_array *mochi_split(const char *s, const char *sep) {
    mochi_array *a = mochi_array_new();
    size_t l = strlen(s), sl = strlen(sep);
    if (sl == 0) { mochi_array_push(a, mochi_str(s)); return a; }
    const char *start = s;
    while (1) {
        const char *p = strstr(start, sep);
        if (!p) { mochi_array_push(a, mochi_str(start)); break; }
        size_t n = (size_t)(p - start);
        char *t = (char *)CMC_ALLOC(n + 1); memcpy(t, start, n); t[n] = 0;
        mochi_array_push(a, mochi_str(t));
        start = p + sl;
    }
    return a;
}
static inline const char *mochi_pad_start(const char *s, int len, const char *fill) {
    const char *f = (fill && fill[0]) ? fill : " ";
    size_t sl = strlen(s), fl = strlen(f), need = (size_t)len + 1;
    char *out = (char *)CMC_ALLOC(need);
    if (sl >= (size_t)len) { memcpy(out, s, sl + 1); return out; }
    size_t k = 0;
    while (k < (size_t)len - sl) out[k++] = f[k % fl];
    memcpy(out + k, s, sl + 1);
    return out;
}
static inline const char *mochi_pad_end(const char *s, int len, const char *fill) {
    const char *f = (fill && fill[0]) ? fill : " ";
    size_t sl = strlen(s), fl = strlen(f), need = (size_t)len + 1;
    char *out = (char *)CMC_ALLOC(need);
    memcpy(out, s, sl + 1);
    size_t k = sl;
    if ((size_t)len > sl) while (k < (size_t)len) out[k++] = f[(k - sl) % fl];
    return out;
}
static inline double mochi_rand01(void) { return (double)rand() / (double)RAND_MAX; }

/* Date.now(): wall-clock milliseconds since the Unix epoch. */
static inline double mochi_now_ms(void) {
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    unsigned long long ticks = ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (double)(ticks / 10000ULL) - 11644473600000.0;
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
#endif
}

/* ---------- dynamic string-method dispatch ----------
 * `s[m](args)` names the method only at runtime, so the lookup itself must
 * return a boxed callable (t=5) that the emitter invokes through mochi_call.
 * One shim per method closes over the receiver (env) and reads the JS
 * arguments from argv, so behaviours stay identical to the static path. */
static mochi_val mochi_str_m_to_upper(int argc, mochi_val *argv, void *env) {
    (void)argv; return mochi_str(mochi_toupper((const char *)env));
}
static mochi_val mochi_str_m_to_lower(int argc, mochi_val *argv, void *env) {
    (void)argv; return mochi_str(mochi_tolower((const char *)env));
}
static mochi_val mochi_str_m_char_at(int argc, mochi_val *argv, void *env) {
    int i = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
    return mochi_str(mochi_char_at((const char *)env, i));
}
static mochi_val mochi_str_m_char_code_at(int argc, mochi_val *argv, void *env) {
    int i = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
    return mochi_num((double)mochi_char_code_at((const char *)env, i));
}
static mochi_val mochi_str_m_index_of(int argc, mochi_val *argv, void *env) {
    const char *needle = argc > 0 ? mochi_val_str(argv[0]) : "";
    return mochi_num((double)mochi_index_of((const char *)env, needle, 0));
}
static mochi_val mochi_str_m_last_index_of(int argc, mochi_val *argv, void *env) {
    const char *needle = argc > 0 ? mochi_val_str(argv[0]) : "";
    return mochi_num((double)mochi_str_last_index_of((const char *)env, needle));
}
static mochi_val mochi_str_m_includes(int argc, mochi_val *argv, void *env) {
    const char *sub = argc > 0 ? mochi_val_str(argv[0]) : "";
    return mochi_bool(mochi_includes((const char *)env, sub));
}
static mochi_val mochi_str_m_starts_with(int argc, mochi_val *argv, void *env) {
    const char *pre = argc > 0 ? mochi_val_str(argv[0]) : "";
    return mochi_bool(mochi_starts_with((const char *)env, pre));
}
static mochi_val mochi_str_m_ends_with(int argc, mochi_val *argv, void *env) {
    const char *suf = argc > 0 ? mochi_val_str(argv[0]) : "";
    return mochi_bool(mochi_ends_with((const char *)env, suf));
}
static mochi_val mochi_str_m_substring(int argc, mochi_val *argv, void *env) {
    int a = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
    int b = argc > 1 ? (int)mochi_val_num(argv[1]) : (int)strlen((const char *)env);
    return mochi_str(mochi_substring((const char *)env, a, b));
}
static mochi_val mochi_str_m_substr(int argc, mochi_val *argv, void *env) {
    int a = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
    int l = argc > 1 ? (int)mochi_val_num(argv[1]) : -1;
    return mochi_str(mochi_substr((const char *)env, a, l));
}
static mochi_val mochi_str_m_slice(int argc, mochi_val *argv, void *env) {
    int a = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
    int b = argc > 1 ? (int)mochi_val_num(argv[1]) : (int)strlen((const char *)env);
    return mochi_str(mochi_slice((const char *)env, a, b));
}
static mochi_val mochi_str_m_at(int argc, mochi_val *argv, void *env) {
    int i = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
    return mochi_str(mochi_str_at((const char *)env, i));
}
static mochi_val mochi_str_m_concat(int argc, mochi_val *argv, void *env) {
    const char *acc = (const char *)env;
    for (int i = 0; i < argc; i++)
        acc = mochi_str_concat2(acc, mochi_val_str(argv[i]));
    return mochi_str(acc);
}
static mochi_val mochi_str_m_replace_all(int argc, mochi_val *argv, void *env) {
    const char *from = argc > 0 ? mochi_val_str(argv[0]) : "";
    const char *to = argc > 1 ? mochi_val_str(argv[1]) : "";
    return mochi_str(mochi_replace_all((const char *)env, from, to));
}
static mochi_val mochi_str_m_replace(int argc, mochi_val *argv, void *env) {
    const char *from = argc > 0 ? mochi_val_str(argv[0]) : "";
    const char *to = argc > 1 ? mochi_val_str(argv[1]) : "";
    return mochi_str(mochi_replace_first((const char *)env, from, to));
}
static mochi_val mochi_str_m_pad_start(int argc, mochi_val *argv, void *env) {
    int len = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
    const char *fill = argc > 1 ? mochi_val_str(argv[1]) : " ";
    return mochi_str(mochi_pad_start((const char *)env, len, fill));
}
static mochi_val mochi_str_m_pad_end(int argc, mochi_val *argv, void *env) {
    int len = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
    const char *fill = argc > 1 ? mochi_val_str(argv[1]) : " ";
    return mochi_str(mochi_pad_end((const char *)env, len, fill));
}
static mochi_val mochi_str_m_repeat(int argc, mochi_val *argv, void *env) {
    int n = argc > 0 ? (int)mochi_val_num(argv[0]) : 0;
    return mochi_str(mochi_repeat((const char *)env, n));
}
static mochi_val mochi_str_m_trim(int argc, mochi_val *argv, void *env) {
    (void)argv; return mochi_str(mochi_trim((const char *)env));
}
static mochi_val mochi_str_m_trim_start(int argc, mochi_val *argv, void *env) {
    (void)argv;
    const char *s = (const char *)env;
    while (*s == ' ' || *s == 10 || *s == 9 || *s == 13) s++;
    return mochi_str(s);
}
static mochi_val mochi_str_m_trim_end(int argc, mochi_val *argv, void *env) {
    (void)argv;
    const char *t = mochi_map_strdup((const char *)env);
    size_t l = strlen(t);
    char *w = (char *)t;
    while (l > 0 && (w[l-1] == ' ' || w[l-1] == 10 || w[l-1] == 9 || w[l-1] == 13)) w[--l] = 0;
    return mochi_str(t);
}
static mochi_val mochi_str_m_split(int argc, mochi_val *argv, void *env) {
    const char *sep = argc > 0 ? mochi_val_str(argv[0]) : " ";
    return mochi_arr_box(mochi_split((const char *)env, sep));
}
static mochi_val mochi_str_m_to_string(int argc, mochi_val *argv, void *env) {
    (void)argv; return mochi_str((const char *)env);
}
/* the receiver string is strdup'd per call so the env can never dangle */
 /* name -> shim, or NULL. Pure lookup: no side effects, so a property READ
  * (`typeof s.trim`) never prints a TypeError the way a wrong CALL would. */
 static mochi_fn_ptr mochi_str_method_fn(const char *name) {
     if (!strcmp(name, "toUpperCase") || !strcmp(name, "toLocaleUpperCase")) return mochi_str_m_to_upper;
     if (!strcmp(name, "toLowerCase") || !strcmp(name, "toLocaleLowerCase")) return mochi_str_m_to_lower;
     if (!strcmp(name, "charAt")) return mochi_str_m_char_at;
     if (!strcmp(name, "charCodeAt")) return mochi_str_m_char_code_at;
     if (!strcmp(name, "indexOf")) return mochi_str_m_index_of;
     if (!strcmp(name, "lastIndexOf")) return mochi_str_m_last_index_of;
     if (!strcmp(name, "includes")) return mochi_str_m_includes;
     if (!strcmp(name, "startsWith")) return mochi_str_m_starts_with;
     if (!strcmp(name, "endsWith")) return mochi_str_m_ends_with;
     if (!strcmp(name, "substring")) return mochi_str_m_substring;
     if (!strcmp(name, "substr")) return mochi_str_m_substr;
     if (!strcmp(name, "slice")) return mochi_str_m_slice;
     if (!strcmp(name, "at")) return mochi_str_m_at;
     if (!strcmp(name, "concat")) return mochi_str_m_concat;
     if (!strcmp(name, "replaceAll")) return mochi_str_m_replace_all;
     if (!strcmp(name, "replace")) return mochi_str_m_replace;
     if (!strcmp(name, "padStart")) return mochi_str_m_pad_start;
     if (!strcmp(name, "padEnd")) return mochi_str_m_pad_end;
     if (!strcmp(name, "repeat")) return mochi_str_m_repeat;
     if (!strcmp(name, "trim")) return mochi_str_m_trim;
     if (!strcmp(name, "trimStart")) return mochi_str_m_trim_start;
     if (!strcmp(name, "trimEnd")) return mochi_str_m_trim_end;
     if (!strcmp(name, "split")) return mochi_str_m_split;
     if (!strcmp(name, "toString") || !strcmp(name, "valueOf")) return mochi_str_m_to_string;
     return NULL;
 }
 static mochi_val mochi_str_method(const char *s, const char *name) {
     const char *self = mochi_map_strdup(s ? s : "");
     mochi_fn_ptr fn = mochi_str_method_fn(name);
     if (!fn) {
         fprintf(stderr, "TypeError: %s is not a function\n", name);
         return mochi_undef();
     }
     return mochi_fn_box_n(fn, (void *)self, name);
 }
 /* ---------- method values: reading `a.map` / `s.trim` as a VALUE ----------
  * In JS a property read yields either a function (typeof "function") or
  * undefined. The typed fall-through in the compiler's member reader used to
  * emit a bogus `a.nope` whose static type made `typeof a.nope` answer
  * "number" and `a.nope === undefined` answer false. mochi_method_value is the
  * single lowering for both: a boxed method for every name the runtime can
  * dispatch, silent undefined otherwise. The box re-enters mochi_dyn_call at
  * call time, so a captured method runs the same code as the direct call. */
 typedef struct { const char *name; } CmcMethEnv;
 static mochi_val cmc_meth_shim(int argc, mochi_val *argv, void *env) {
     CmcMethEnv *e = (CmcMethEnv *)env;
     /* An unbound prototype method: the receiver is the call-time `this`
      * (pushed by mochi_invoke for `.call`/`.apply`/direct member call), never
      * the array the method was extracted from. A detached call (`var m =
      * a.map; m(cb)`) has `this` undefined — throw like node, instead of
      * silently operating on the captured array. */
     mochi_val self = mochi_this();
     if (!mochi_val_is_array(self) && !mochi_val_is_str(self)) {
         /* throw, not exit: mochi_throw unwinds via setjmp/longjmp to the
          * innermost live try frame, so `try { m(cb) } catch(e) {}` catches
          * this exactly like node does. */
         char msg[128];
         snprintf(msg, sizeof msg, "TypeError: %s called on null or undefined", e->name);
         mochi_throw(msg);
     }
     return mochi_dyn_call(self, e->name, argc, argv);
 }
 static int cmc_is_arr_method(const char *k) {
     static const char *names[] = {
         "push","pop","shift","unshift","splice","sort","fill","flat","flatMap",
         "reverse","map","filter","reduce","reduceRight","forEach","some","every",
         "find","findIndex","findLast","findLastIndex","join","concat","slice","at",
         "indexOf","lastIndexOf","includes","keys","values","entries","toSorted",
         "toString","toLocaleString","with","toReversed","toSpliced",NULL};
     for (int i = 0; names[i]; i++) if (!strcmp(k, names[i])) return 1;
     return 0;
 }
 static mochi_val mochi_method_value(mochi_val v, const char *k) {
     if (!k) return mochi_undef();
     if (mochi_val_is_array(v)) {
         if (!cmc_is_arr_method(k)) return mochi_undef();   /* a.nope -> undefined */
         CmcMethEnv *e = (CmcMethEnv *)CMC_ALLOC(sizeof *e);
         e->name = mochi_map_strdup(k);
         return mochi_fn_box_n(cmc_meth_shim, e, k);
     }
     if (mochi_val_is_str(v)) {
         mochi_fn_ptr fn = mochi_str_method_fn(k);
         if (!fn) return mochi_undef();                     /* "s".nope -> undefined */
         return mochi_fn_box_n(fn, (void *)mochi_map_strdup(v.s ? v.s : ""), k);
     }
     return mochi_undef();
 }
/* ---------- small backtracking regex engine (ES subset) ----------
 * Supports literals, ., \d \w \s, (group|alternation), + * ? quantifiers.
 * The matcher is a continuation-passing backtracker: seq/reps/atom each take
 * the failure-continuation invariant by returning 0 on failure, and a group's
 * alternatives are driven BY THE CONTINUATION, not by "first branch whose body
 * matched" — so (ab|a)b on "ab" can backtrack from the ab branch into the a
 * branch when the trailing b would otherwise fail. */
#define CMC_RE_MAX_GROUPS 10
typedef struct { int start[CMC_RE_MAX_GROUPS]; int end[CMC_RE_MAX_GROUPS]; } CmcReCaps;
typedef struct {
    const char *s; int slen, plen;
    const char *p;
    int ngroups;
} CmcReEnv;
/* continuation: 1 = match succeeded, 0 = fail (unwind to try alternatives) */
typedef int (*CmcReCont)(const CmcReEnv *env, int si, CmcReCaps *caps, void *ctx);
typedef struct {
    int pi, atom_end, start_si, left, need, stop;
    CmcReCont cont; void *ctx;
    CmcReCaps save;
} CmcReReps;
typedef struct {
    int g, close;
    CmcReCont cont; void *ctx;
    CmcReCaps save;
} CmcReGroup;
static int cmc_re_seq2(const CmcReEnv *env, int pi, int si, CmcReCaps *caps, int stop,
                       CmcReCont cont, void *ctx);
static int cmc_re_reps2(const CmcReEnv *env, int pi, int si, CmcReCaps *caps,
                        int atom_end, int left, int need, int stop,
                        CmcReCont cont, void *ctx);
static int cmc_re_atom2(const CmcReEnv *env, int pi, int si, CmcReCaps *caps, int stop,
                        CmcReCont cont, void *ctx);
static int cmc_re_alt_end(const char *p, int pi, int limit) {
    int depth = 0, br = 0;
    for (int i = pi; i < limit; i++) {
        char c = p[i];
        if (br) { if (c == ']') br = 0; continue; }
        if (c == '[') { br = 1; continue; }
        if (c == '(') { depth++; continue; }
        if (c == ')') { if (depth == 0) return -1; depth--; continue; }
        if (c == '|' && depth == 0) return i;
    }
    return -1;
}
static int cmc_re_find_close(const char *p, int pi, int len) {
    int depth = 0;
    for (int i = pi; i < len; i++) {
        if (p[i] == '(') depth++;
        else if (p[i] == ')') { if (--depth == 0) return i; }
    }
    return -1;
}
static int cmc_re_group_index(const char *p, int pi) {
    int g = 0;
    for (int i = 0; i < pi; i++) if (p[i] == '(') g++;
    return g + 1;
}
static int cmc_re_class_match(char c, char k);
/* a bracket expression spans [ ... ] with no nesting and no escaping except
 * backslash, so the matching close is the first unescaped ]. */
static int cmc_re_find_bracket(const char *p, int pi, int len) {
    for (int i = pi + 1; i < len; i++) {
        if (p[i] == '\\' && i + 1 < len) { i++; continue; }
        if (p[i] == ']') return i;
    }
    return -1;
}

/* Does character c satisfy the class written between the delimiters (start =
 * just past [, end = the ])? Supports negation ([^...]), ranges (a-z, A-Z,
 * 0-9), the same escapes the atom matcher supports (\d \w \s) and plain
 * literal members. */
static int cmc_re_bracket_match(char c, const char *p, int start, int end) {
    int neg = 0;
    if (start < end && p[start] == '^') { neg = 1; start++; }
    int in = 0;
    for (int i = start; i < end; ) {
        char a;
        int j = i;
        if (j < end && p[j] == '\\' && j + 1 < end) { j++; a = p[j++]; }
        else { a = p[j++]; }
        /* a..-b.. range */
        if (j + 1 < end && p[j] == '-' && p[j + 1] != ']') {
            char b;
            int k = j + 1;
            if (k < end && p[k] == '\\' && k + 1 < end) { k++; b = p[k++]; }
            else { b = p[k++]; }
            if ((unsigned char)c >= (unsigned char)a &&
                (unsigned char)c <= (unsigned char)b) in = 1;
            i = k;
            continue;
        }
        if (c == a) in = 1;
        else if (cmc_re_class_match(c, a) != 0) in = 1;
        i = j;
    }
    return (neg ? !in : in) ? 1 : 0;
}
static int cmc_re_class_match(char c, char k) {
    if (k == 'd') return c >= '0' && c <= '9';
    if (k == 'w') return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                         (c >= 'A' && c <= 'Z') || c == '_';
    if (k == 's') return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    return c == k;
}
/* continuation after one successful atom iteration inside a quantifier:
 * try more reps first, else hand the atom back and continue past it */
static int cmc_re_after_atom(const CmcReEnv *env, int si, CmcReCaps *caps, void *vctx) {
    CmcReReps *rc = (CmcReReps *)vctx;
    if (si != rc->start_si) {
        if (cmc_re_reps2(env, rc->pi, si, caps, rc->atom_end, rc->left - 1,
                         rc->need - 1, rc->stop, rc->cont, rc->ctx))
            return 1;
    }
    *caps = rc->save;                    /* give this atom back */
    if (rc->need <= 0)
        return cmc_re_seq2(env, rc->atom_end, rc->start_si, caps, rc->stop,
                           rc->cont, rc->ctx);
    return 0;
}
static int cmc_re_reps2(const CmcReEnv *env, int pi, int si, CmcReCaps *caps,
                        int atom_end, int left, int need, int stop,
                        CmcReCont cont, void *ctx) {
    if (left == 0) {
        if (need > 0) return 0;
        return cmc_re_seq2(env, atom_end, si, caps, stop, cont, ctx);
    }
    CmcReReps rc;
    rc.pi = pi; rc.atom_end = atom_end; rc.start_si = si;
    rc.left = left; rc.need = need; rc.stop = stop;
    rc.cont = cont; rc.ctx = ctx;
    rc.save = *caps;
    if (cmc_re_atom2(env, pi, si, caps, stop, cmc_re_after_atom, &rc))
        return 1;
    /* the atom cannot match at si: the quantifier stops with whatever it has
     * already matched, and the rest of the pattern runs from si (this is the
     * same "fewer reps" fall-through the pre-CPS matcher had) */
    *caps = rc.save;
    if (need <= 0)
        return cmc_re_seq2(env, atom_end, si, caps, stop, cont, ctx);
    return 0;
}
/* continuation after a group branch body matched: close the group capture,
 * then run the continuation the group's caller supplied */
static int cmc_re_group_done(const CmcReEnv *env, int si, CmcReCaps *caps, void *vctx) {
    CmcReGroup *gc = (CmcReGroup *)vctx;
    if (gc->g >= 0) caps->end[gc->g] = si;
    return gc->cont(env, si, caps, gc->ctx);
}
static int cmc_re_atom2(const CmcReEnv *env, int pi, int si, CmcReCaps *caps, int stop,
                        CmcReCont cont, void *ctx) {
    const char *s = env->s, *p = env->p;
    int slen = env->slen, plen = env->plen;
    if (p[pi] == '[') {
        int close = cmc_re_find_bracket(p, pi, plen);
        if (close < 0 || si >= slen) return 0;
        if (!cmc_re_bracket_match(s[si], p, pi + 1, close)) return 0;
        return cont(env, si + 1, caps, ctx);
    }
    if (p[pi] == '(') {
        int close = cmc_re_find_close(p, pi, plen);
        if (close < 0) return 0;
        int g = cmc_re_group_index(p, pi);
        if (g >= CMC_RE_MAX_GROUPS) g = -1;   /* beyond the cap: uncaptured */
        /* try each top-level alternative of the body: branch [bstart, bend)
         * where bend is the next depth-0 '|' or close. The caller's cont runs
         * INSIDE the branch attempt, so a branch is only accepted when the
         * rest of the pattern also matches; otherwise caps are restored and
         * the next branch is tried. */
        int bstart = pi + 1;
        for (;;) {
            int alt = cmc_re_alt_end(p, bstart, close);
            int bend = (alt < 0) ? close : alt;
            CmcReGroup gc;
            CmcReCaps save = *caps;
            gc.g = g; gc.close = close; gc.cont = cont; gc.ctx = ctx;
            gc.save = save;
            if (g >= 0) caps->start[g] = si;
            if (cmc_re_seq2(env, bstart, si, caps, bend, cmc_re_group_done, &gc))
                return 1;
            *caps = save;         /* branch (and its tail) failed as a whole */
            if (alt < 0) return 0;
            bstart = alt + 1;  /* skip the '|' */
        }
    }
    if (si >= slen) return 0;
    if (p[pi] == '\\' && pi + 1 < plen)
        return cmc_re_class_match(s[si], p[pi + 1]) ? cont(env, si + 1, caps, ctx) : 0;
    if (p[pi] == '.') return cont(env, si + 1, caps, ctx);
    return s[si] == p[pi] ? cont(env, si + 1, caps, ctx) : 0;
}
static int cmc_re_seq2(const CmcReEnv *env, int pi, int si, CmcReCaps *caps, int stop,
                       CmcReCont cont, void *ctx) {
    const char *p = env->p;
    int plen = env->plen;
    if (pi >= stop) return cont(env, si, caps, ctx);
    if (p[pi] == ')' || p[pi] == '|') return cont(env, si, caps, ctx);
    /* anchors: ^ matches only at the string start, $ only at the end */
    if (p[pi] == '^') {
        if (si != 0) return 0;
        return cmc_re_seq2(env, pi + 1, si, caps, stop, cont, ctx);
    }
    if (p[pi] == '$') {
        if (si != env->slen) return 0;
        return cmc_re_seq2(env, pi + 1, si, caps, stop, cont, ctx);
    }
    /* a bracket expression consumes one character; it is a normal atom so the
     * quantifier machinery below applies to it too ([a-z]+, [0-9]*, ...). */
    int atom_end;
    if (p[pi] == '(') {
        int close = cmc_re_find_close(p, pi, plen);
        if (close < 0) return 0;
        atom_end = close + 1;
    } else if (p[pi] == '[') {
        int close = cmc_re_find_bracket(p, pi, plen);
        if (close < 0) return 0;
        atom_end = close + 1;
    } else if (p[pi] == '\\' && pi + 1 < plen) atom_end = pi + 2;
    else atom_end = pi + 1;
    char q = 0;
    if (atom_end < stop && (p[atom_end] == '+' || p[atom_end] == '*' || p[atom_end] == '?'))
        q = p[atom_end++];
    int need = q == '+' ? 1 : 0;
    int left = q == '?' ? 1 : (env->slen - si);
    if (!q) { need = 1; left = 1; }
    if (left > env->slen - si) left = env->slen - si;
    if (left < need) return 0;
    return cmc_re_reps2(env, pi, si, caps, atom_end, left, need, stop, cont, ctx);
}
static int cmc_re_top_cont(const CmcReEnv *env, int si, CmcReCaps *caps, void *ctx) {
    (void)env; (void)caps;
    *(int *)ctx = si;
    return 1;
}
static int cmc_re_first(const char *s, const char *pat, int from, int *ms, int *me,
                        CmcReCaps *caps, int *ngroups) {
    int slen = (int)strlen(s), plen = (int)strlen(pat);
    *ngroups = 0;
    for (int i = 0; i < plen; i++) if (pat[i] == '(') (*ngroups)++;
    if (*ngroups > CMC_RE_MAX_GROUPS) *ngroups = CMC_RE_MAX_GROUPS;
    CmcReEnv env; env.s = s; env.slen = slen; env.p = pat; env.plen = plen;
    env.ngroups = *ngroups;
    for (int st = from; st <= slen; st++) {
        for (int g = 0; g < CMC_RE_MAX_GROUPS; g++) { caps->start[g] = -1; caps->end[g] = -1; }
        int endpos = -1;
        if (cmc_re_seq2(&env, 0, st, caps, plen, cmc_re_top_cont, &endpos)) {
            *ms = st; *me = endpos; return 1;
        }
    }
    return 0;
}
static mochi_array *mochi_regex_match(const char *s, const char *pat) {
    mochi_array *a = mochi_array_new();
    int ms, me, ng; CmcReCaps caps;
    if (!cmc_re_first(s, pat, 0, &ms, &me, &caps, &ng)) return a;
    mochi_array_push(a, mochi_str(mochi_substr(s, ms, me - ms)));
    for (int g = 1; g <= ng; g++)
        mochi_array_push(a, caps.start[g] >= 0
            ? mochi_str(mochi_substr(s, caps.start[g], caps.end[g] - caps.start[g]))
            : mochi_undef());
    return a;
}
static const char *mochi_regex_replace(const char *s, const char *pat, const char *rep) {
    int slen = (int)strlen(s);
    size_t cap = (size_t)slen + strlen(rep) * 8 + 128;
    char *out = (char *)CMC_ALLOC(cap);
    size_t o = 0; out[0] = 0;
    int pos = 0;
    while (pos <= slen) {
        int ms, me, ng; CmcReCaps caps;
        if (!cmc_re_first(s, pat, pos, &ms, &me, &caps, &ng)) {
            size_t n = (size_t)(slen - pos);
            if (o + n + 1 >= cap) n = cap - o - 1;
            memcpy(out + o, s + pos, n); o += n; break;
        }
        size_t n = (size_t)(ms - pos);
        if (o + n + 1 >= cap) n = cap - o - 1;
        memcpy(out + o, s + pos, n); o += n;
        for (const char *r = rep; *r && o + 2 < cap; r++) {
            if (*r == '$' && r[1] >= '1' && r[1] <= '9') {
                int g = r[1] - '0'; r++;
                if (g <= ng && caps.start[g] >= 0) {
                    const char *v = mochi_substr(s, caps.start[g], caps.end[g] - caps.start[g]);
                    size_t vn = strlen(v);
                    if (o + vn + 1 >= cap) vn = cap - o - 1;
                    memcpy(out + o, v, vn); o += vn;
                }
            } else out[o++] = *r;
        }
        out[o] = 0;
        if (me == ms) {
            if (o + 1 < cap && ms < slen) out[o++] = s[ms];
            out[o] = 0;
            pos = ms + 1;
        } else pos = me;
    }
    out[o] = 0;
    return out;
}

/* RegExp literal support: /pattern/flags boxes into a tiny object, like the
 * other builtin constructors (Map/Set/Error) that produce a boxed runtime
 * value. The emitter types it CT_MOCHI_VAL (so a variable can hold it), wraps
 * the object pointer with mochi_obj_box, and dispatches .test/.match/.replace
 * off the EStr's "RegExp" struct_name at compile time. The matching backend
 * is the same cmc_re_* engine the string .match/.replace paths already use. */
typedef struct { const char *pattern; const char *flags; } CmcRegexObj;

static mochi_val mochi_regex_box(const char *pattern, const char *flags) {
    CmcRegexObj *r = (CmcRegexObj *)CMC_ALLOC(sizeof *r);
    if (!r) return mochi_undef();
    r->pattern = mochi_map_strdup(pattern ? pattern : "");
    r->flags   = mochi_map_strdup(flags ? flags : "");
    return mochi_obj_box(r);
}
static const char *mochi_regex_pattern(mochi_val v) {
    if (v.t != 5 || !v.p) return "";
    return ((const CmcRegexObj *)v.p)->pattern;
}
static int mochi_regex_test(mochi_val v, const char *s) {
    if (v.t != 5 || !v.p) return 0;
    const char *pat = ((const CmcRegexObj *)v.p)->pattern;
    int ms, me, ng; CmcReCaps caps;
    return cmc_re_first(s, pat, 0, &ms, &me, &caps, &ng);
}

#endif /* CMOCHICODE_RT_H */
