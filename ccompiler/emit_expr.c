/* emit_expr.c — expression/function emitters (literals, calls, arrows, objects).
 * Part of the stage-4 C99 emitter. */
#include "emit_internal.h"

/* Which JS *type* a static CmcType represents — equality must never coerce
 * across two of these. `undefined` and `null` are separate kinds (JS: null ===
 * undefined is false) even though both are falsy bottom values. */
static int expr_has_nullish(CmcNode *n);
static int expr_param_nullish(CmcNode *n, const char *name);
/* destructuring-param helpers (defined near emit_function; used by the call
 * emitter too, which is compiled earlier in this file) */
static int param_is_pattern(CmcNode *p);
static const char *param_shape_at(CmcNode *fn, int i);
static int cmc_js_kind(CmcType t) {
    switch (t) {
    case CT_INT: case CT_INT64: case CT_DOUBLE: return 0;   /* number */
    case CT_STR:  return 1;                                /* string */
    case CT_BOOL: return 2;                                /* boolean */
    case CT_NULL: return 3;                                /* null */
    case CT_UNDEF: return 4;                               /* undefined */
    case CT_OBJ: case CT_ARR:  return 5;                   /* object / array */
    default:       return 6;   /* MOCHI_VAL / UNKNOWN / VOID: only tagged at runtime */
    }
}


/* True when `mshape` is `want`'s shape or the shape of one of `want`'s base
   classes. Class methods are registered in the method table under the shape
   of the class that DECLARES them; a call on a derived instance must walk
   the base chain or the member lookup falls through to `obj->prop(...)` on a
   struct that has no such member. */
static int shape_is_same_or_base(Emit *em, const char *want, const char *mshape) {
    if (!want || !mshape) return 0;
    if (!strcmp(want, mshape)) return 1;
    /* Base-class names to start the walk from: a registered class whose
     * struct is `want` (post-registration, e.g. call sites in main), or the
     * class currently being emitted (its cl_* entry does not exist until the
     * method pass finishes). */
    const char *start[2];
    int ns = 0;
    for (int ci = 0; ci < em->cl_n; ci++)
        if (em->cl_struct[ci] && !strcmp(em->cl_struct[ci], want) && em->cl_base[ci]) {
            start[ns++] = em->cl_base[ci];
            break;
        }
    if (ns == 0 && em->cur_class && em->cur_class->obj && em->cur_class->obj->kind == N_IDENT) {
        CmcSym *ths = cmc_env_lookup(&em->env, "this");
        if (ths && ths->struct_name && !strcmp(ths->struct_name, want))
            start[ns++] = em->cur_class->obj->name;
    }
    for (int si = 0; si < ns; si++) {
        const char *base = start[si];
        for (int depth = 0; depth < 16 && base && *base; depth++) {
            const char *bshape = NULL, *gbase = NULL;
            for (int ci = 0; ci < em->cl_n; ci++)
                if (em->cl_name[ci] && !strcmp(em->cl_name[ci], base)) {
                    bshape = em->cl_struct[ci]; gbase = em->cl_base[ci]; break;
                }
            if (!bshape) break;
            if (!strcmp(bshape, mshape)) return 1;
            base = gbase;
        }
    }
    return 0;
}

EStr emit_literal(Emit *em, CmcNode *n) {
    Buf b; b_init(&b);
    switch (n->kind) {
        case N_NUM:
            if (n->num == (long long)n->num) {
                long long iv = (long long)n->num;
                if (iv >= INT32_MIN && iv <= INT32_MAX) { num_lit(&b, iv); return estr(b.s, CT_INT, 0, 0, NULL); }
                num_lit(&b, iv);
                return estr(b.s, CT_INT64, 0, 0, NULL);
            }
            num_lit(&b, n->num);
            return estr(b.s, CT_DOUBLE, 0, 0, NULL);
        case N_BIGINT: b_putf(&b, "%lldLL", n->bigint); return estr(b.s, CT_INT64, 0, 0, NULL);
        case N_STR:
            if (n->is_regex) {
                const char *flags = n->regex_flags ? n->regex_flags : "";
                Buf pb; b_init(&pb); c_lit_n(&pb, n->str, n->str_len ? n->str_len : strlen(n->str));
                Buf fb; b_init(&fb); c_lit(&fb, flags);
                b_putf(&b, "mochi_regex_box(%s, %s)", pb.s, fb.s);
                free(pb.s); free(fb.s);
                return estr(b.s, CT_OBJ, 0, 0, "RegExp");
            }
            c_lit_n(&b, n->str, n->str_len ? n->str_len : strlen(n->str)); return estr(b.s, CT_STR, 0, 1, NULL);
        case N_BOOL: return estr(n->boolval ? "1" : "0", CT_BOOL, 0, 0, NULL);
        case N_NULL: return estr("NULL", CT_NULL, 0, 1, NULL);
        case N_UNDEF: return estr("0", CT_UNDEF, 0, 0, NULL);
        default: return estr("0", CT_INT, 0, 0, NULL);
    }
}

EStr emit_ident(Emit *em, CmcNode *n) {
    if (n->name && !strcmp(n->name, "this"))
        return estr("mochi_this()", CT_MOCHI_VAL, 0, 0, NULL);
    /* a name captured from an enclosing function: read through the upvalue */
    if (em->cur_up && em->cur_ncapt > 0) {
        for (int i = 0; i < em->cur_ncapt; i++) {
            if (em->cur_capt[i] && !strcmp(em->cur_capt[i], n->name)) {
                char cb[128];
                if (em->cur_capt_ref[i])
                    snprintf(cb, sizeof cb, "*((struct %s *)__env)->%s", em->cur_up, n->name);
                else
                    snprintf(cb, sizeof cb, "((struct %s *)__env)->%s", em->cur_up, n->name);
                return estr(cmc_arena_strndup(em->ctx->arena, cb, strlen(cb)),
                            em->cur_capt_type[i], 0, 0, NULL);
            }
        }
    }
    CmcSym *s = cmc_env_lookup(&em->env, n->name);
    if (s) {
        if (s->kind == SYM_FUNC) {
            /* a function used as a value: box it into a callable (t=5) */
            char buf[128];
            snprintf(buf, sizeof buf, "mochi_fn_box_n(__shim_%s, NULL, \"%s\")", s->cname, n->name);
            const char *box = cmc_arena_strndup(em->ctx->arena, buf, strlen(buf));
            return estr(box, CT_MOCHI_VAL, 0, 0, NULL);
        }
        int ptr = s->heap || s->type == CT_STR || s->type == CT_OBJ || s->type == CT_ARR;
        return estr(s->cname, s->type, s->heap, ptr, s->struct_name);
    }
    /* An identifier that resolves to nothing is not a zero. Emitting the bare
     * name produced `require(atof("fs"))`-style garbage that only collapsed
     * much later, as a confusing C error far from the JS cause — so fail here,
     * naming the identifier and the usual reason. */
    /* globals the emitter recognises by name (console.log, Math.max, ...): the
     * type-inference pass walks through them, so a bare use must still pass. */
    static const char *runtime_globals[] = {"console","Math","JSON","Object","Array",
        "String","Number","Boolean","Date","RegExp","Symbol","Map","Set",
        "NaN","Infinity","globalThis","Promise","Error","BigInt",
        "parseInt","parseFloat","isNaN","isFinite","encodeURIComponent",
        "decodeURIComponent", NULL};

    for (int i = 0; runtime_globals[i]; i++)
        if (!strcmp(n->name, runtime_globals[i])) {
            if (!strcmp(n->name, "NaN")) { em->need_math = 1; return estr("NAN", CT_DOUBLE, 0, 0, NULL); }
            if (!strcmp(n->name, "Infinity")) { em->need_math = 1; return estr("INFINITY", CT_DOUBLE, 0, 0, NULL); }
            em->need_modules = 1;
            char buf[192];
            snprintf(buf, sizeof buf, "cmochi_undefined(\"%s\")", n->name);
            return estr(cmc_arena_strndup(em->ctx->arena, buf, strlen(buf)),
                        CT_MOCHI_VAL, 0, 0, NULL);
        }
    /* CommonJS / ESM module objects are now recognised instead of rejected. */
    if (!strcmp(n->name, "module") || !strcmp(n->name, "exports")) {
        em->need_modules = 1;
        return estr("cmochi_module_root()", CT_OBJ, 0, 0, "CmcModule");
    }
    if (!strcmp(n->name, "__dirname"))
        return estr("\".\"", CT_STR, 0, 1, NULL);
    if (!strcmp(n->name, "__filename"))
        return estr("\"<input>\"", CT_STR, 0, 1, NULL);
    {
        static const char *nodeish[] = {"require","import","module","exports",
            "Buffer","global","fs","path","os","http","https","url","crypto",
            "events","stream","util","zlib","child_process","net","tls",
            "querystring","assert","buffer", NULL};
        int is_nodeish = 0;
        for (int i = 0; nodeish[i]; i++)
            if (!strcmp(n->name, nodeish[i])) { is_nodeish = 1; break; }
        if (is_nodeish) {
            char buf[192];
            em->need_modules = 1;
            snprintf(buf, sizeof buf, "cmochi_undefined(\"%s\")", n->name);
            return estr(cmc_arena_strndup(em->ctx->arena, buf, strlen(buf)),
                        CT_MOCHI_VAL, 0, 0, NULL);
        }
    }
    /* Unresolved names become undefined mochi values instead of aborting the
     * whole translation; set CMC_WARN_UNDEFINED to audit them. */
    if (getenv("CMC_WARN_UNDEFINED"))
        fprintf(stderr, "cmochi: warning: '%s' is unresolved; emitted as undefined\n", n->name);
    {
        char buf[256];
        em->need_modules = 1;
        snprintf(buf, sizeof buf, "cmochi_undefined(\"%s\")", n->name);
        return estr(cmc_arena_strndup(em->ctx->arena, buf, strlen(buf)),
                    CT_MOCHI_VAL, 0, 0, NULL);
    }
}

void ensure_dk_helpers(Emit *em, const char *sn);
const char *fn_return_shape(Emit *em, CmcNode *fn);
void cmc_emit_str_helper(Emit *em, const char *sn);
void cmc_emit_json_helper(Emit *em, const char *sn);

static int capt_is_ref(Emit *em, const char *name);
static const char *capt_lvalue(Emit *em, const char *name);
static int fn_uses_arguments(CmcNode *n);
EStr emit_member_field(Emit *em, EStr o, CmcNode *obj_node, const char *prop, int optional) {
    /* function.length: params before the first default / rest — must be
     * checked FIRST, because a function name used as a value is now boxed
     * to CT_MOCHI_VAL (the callable), which would otherwise take the generic
     * dynamic-length path and return 0. */
    if (strcmp(prop, "length") == 0 && obj_node && obj_node->kind == N_IDENT) {
        CmcSym *s = cmc_env_lookup(&em->env, obj_node->name);
        if (s && s->kind == SYM_FUNC && s->func_node) {
            int cnt = 0;
            for (int i = 0; i < s->func_node->nparams; i++) {
                CmcNode *pn = s->func_node->params[i];
                if (pn->is_rest || pn->kind == N_ASSIGN) break;
                cnt++;
            }
            char nb[32]; snprintf(nb, sizeof nb, "%d", cnt);
            return estr(cmc_arena_strndup(em->ctx->arena, nb, strlen(nb)), CT_INT, 0, 0, NULL);
        }
    }
    if (cmc_is_val_code(o.code)) {
        o.type = CT_MOCHI_VAL;
        o.struct_name = NULL;
        o.ptr = 0;
    } else if (obj_node && obj_node->kind == N_IDENT) {
        CmcSym *vs = cmc_env_lookup(&em->env, obj_node->name);
        if (vs && vs->type == CT_MOCHI_VAL) {
            o.type = CT_MOCHI_VAL;
            o.struct_name = NULL;
            o.ptr = 0;
        }
    }
    if (o.struct_name && !strcmp(o.struct_name, "CmcModule")) {
        Buf b; b_init(&b);
        Buf k; b_init(&k); c_lit(&k, prop);
        b_putf(&b, "mochi_module_get(%s, %s)", o.code, k.s);
        free(k.s);
        return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
    }
    if (o.type == CT_ARR && strcmp(prop, "length") == 0) {
        Buf b; b_init(&b);
        b_putf(&b, "(int)(%s%slen)", o.code, o.ptr ? "->" : ".");
        return estr(b.s, CT_INT, 0, 0, NULL);
    }
    if (o.type == CT_STR && strcmp(prop, "length") == 0) {
            em->need_string = 1;
            Buf b; b_init(&b);
            b_putf(&b, "(int)strlen(%s)", o.code);
            return estr(b.s, CT_INT, 0, 0, NULL);
        }
    if (o.type == CT_MOCHI_VAL && strcmp(prop, "length") == 0) {
            Buf b; b_init(&b);
            b_putf(&b, "mochi_val_get(%s, \"length\")", o.code);
            return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
        }
    if (o.type == CT_MOCHI_VAL) {
        Buf b; b_init(&b);
        Buf k; b_init(&k); c_lit(&k, prop);
        b_putf(&b, "mochi_val_get(%s, %s)", o.code, k.s);
        free(k.s);
        return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
    }
    if (o.struct_name) {
        for (int mi = 0; mi < em->m_n; mi++) {
            if (em->m_is_getter[mi] && em->m_shape[mi] && shape_is_same_or_base(em, o.struct_name, em->m_shape[mi]) &&
                strcmp(em->m_field[mi], prop) == 0) {
                Buf gb; b_init(&gb);
                if (strcmp(em->m_shape[mi], o.struct_name) != 0)
                    b_putf(&gb, "%s((struct %s *)%s)", em->m_fn[mi], em->m_shape[mi], o.code);
                else
                    b_putf(&gb, "%s(%s)", em->m_fn[mi], o.code);
                return estr(gb.s, em->m_ret[mi], 0, 0,
                            em->m_ret[mi] == CT_OBJ ? em->m_shape[mi] : NULL);
            }
        }
    }
    if (o.type == CT_OBJ) {
        /* Unknown static key: dispatch via the shape's get helper so the
         * dynamic overflow map is consulted instead of a bogus field read. */
        const char *fkey = cmc_field_ident(prop);
        const char *hasf = o.struct_name ? cmc_struct_field_type(o.struct_name, fkey) : NULL;
        if (!hasf && o.struct_name) {
            ensure_dk_helpers(em, o.struct_name);
            Buf b; b_init(&b);
            b_putf(&b, "%s_get(%s, \"%s\")", o.struct_name, o.code, prop);
            return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
        }
        Buf b; b_init(&b);
        member_base(em, &b, o);
        b_put(&b, fkey);
        const char *ft = hasf;
        if (!ft) ft = "double"; /* missing property -> 0 (undefined) */
        CmcType t = CT_UNKNOWN;
        if (o.struct_name && cmc_struct_field_kind(o.struct_name, fkey) == CT_BOOL) t = CT_BOOL;
        else if (strcmp(ft, "int") == 0) t = CT_INT;
        else if (strcmp(ft, "int64_t") == 0) t = CT_INT64;
        else if (strcmp(ft, "double") == 0) t = CT_DOUBLE;
        else if (strcmp(ft, "const char *") == 0) t = CT_STR;
        else if (strcmp(ft, "mochi_array *") == 0) t = CT_ARR;
        else if (strcmp(ft, "mochi_val") == 0) t = CT_MOCHI_VAL;
        else if (strncmp(ft, "struct ", 7) == 0) t = CT_OBJ;
        else t = CT_UNKNOWN;
        const char *inner_sn = (t == CT_OBJ && o.struct_name)
            ? cmc_struct_field_shape(o.struct_name, fkey) : NULL;
        /* optional chaining `user?.id`: yield 0/NULL instead of crashing */
        if (optional) {
                    Buf w; b_init(&w);
                    if (t == CT_STR || t == CT_ARR || t == CT_OBJ)
                        b_putf(&w, "(%s != NULL ? %s : NULL)", o.code, b.s);
                    else if (t == CT_MOCHI_VAL)
                        b_putf(&w, "(%s != NULL ? %s : mochi_undef())", o.code, b.s);
                    else b_putf(&w, "(%s != NULL ? %s : 0)", o.code, b.s);
                    free(b.s);
                    return estr(w.s, t, 0,
                                t == CT_STR || t == CT_ARR || t == CT_OBJ ? 1 : 0, inner_sn);
                }
        /* object/array fields hold POINTERS: member_base must use `->` */
        return estr(b.s, t, 0, (t == CT_OBJ || t == CT_ARR) ? 1 : 0, inner_sn);
    }
    /* numeric receiver: a double is not a struct, so `x.toFixed` cannot be a
             * field. Number.prototype methods are served by the runtime instead. */
            if ((o.type == CT_DOUBLE || o.type == CT_INT || o.type == CT_INT64)
                    && prop && !strcmp(prop, "toFixed")) {
                return estr("mochi_fn_box_n(mochi_num_tofixed_shim, NULL, \"toFixed\")",
                                  CT_MOCHI_VAL, 0, 0, NULL);
            }
            if ((o.type == CT_DOUBLE || o.type == CT_INT || o.type == CT_INT64)
                    && prop && !strcmp(prop, "toString")) {
                return estr("mochi_fn_box_n(mochi_num_tostring_shim, NULL, \"toString\")",
                                  CT_MOCHI_VAL, 0, 0, NULL);
            }
            /* Primitive numeric receiver: only Number.prototype methods exist.
             * Any OTHER property read is undefined in JS. The previous
             * fallback emitted `<num>->field` (C error) for `.length` and a
             * folded `0` under `typeof`; both must be `mochi_undef()`. */
            if ((o.type == CT_DOUBLE || o.type == CT_INT || o.type == CT_INT64
                    || o.type == CT_BOOL) && prop) {
                return estr("mochi_undef()", CT_MOCHI_VAL, 0, 0, NULL);
            }
        Buf b; b_init(&b);
        member_base(em, &b, o);
        b_put(&b, cmc_field_ident(prop));
        return estr(b.s, CT_UNKNOWN, o.escapes, o.ptr, NULL);
    }

/* ---- dynamic string-key dispatch for objects ----
 * `obj[k]` with a runtime (non-const) key cannot be a static struct field
 * access. We emit one pair of static helpers per shape that dispatch on the
 * key string against the shape's known fields and box/unbox a mochi_val.
 * Unknown keys read as null / write as no-op (the shape has no such field).
 * This is the dynamic-typing path: statically-known keys still lower to a
 * direct struct field access (the fast path); only genuinely runtime keys
 * pay for the dispatch. */
static char *dk_box(CmcType k, const char *expr) {
    if (k == CT_MOCHI_VAL) return strdup(expr);  /* already a mochi_val */
    if (k == CT_STR) { Buf b; b_init(&b); b_putf(&b, "mochi_str(%s)", expr); return b.s; }
    if (k == CT_BOOL) { Buf b; b_init(&b); b_putf(&b, "mochi_bool(%s)", expr); return b.s; }
    if (k == CT_ARR) { Buf b; b_init(&b); b_putf(&b, "mochi_arr_box(%s)", expr); return b.s; }
    if (k == CT_OBJ) { Buf b; b_init(&b); b_putf(&b, "mochi_obj_box(%s)", expr); return b.s; }
    Buf b; b_init(&b); b_putf(&b, "mochi_num(%s)", expr); return b.s;
}
static const char *dk_unbox(CmcType k) {
    if (k == CT_MOCHI_VAL) return "v";   /* keep the tagged value as-is */
    if (k == CT_STR) return "mochi_val_str(v)";
    if (k == CT_BOOL) return "mochi_val_bool(v)";
    if (k == CT_ARR) return "v.p";   /* void* -> mochi_array* (implicit) */
    if (k == CT_OBJ) return "v.p";   /* void* -> struct X* (implicit) */
    return "mochi_val_num(v)";
}
/* A string formatter for a shape: the static fields first, then (for dk
 * shapes) the runtime map entries, so console.log(o) matches node. Object and
 * array fields print recursively (their own _str / mochi_array_inspect). */
void cmc_emit_str_helper(Emit *em, const char *sn) {
    Buf g; b_init(&g);
    b_putf(&g, "static const char *%s_str(const struct %s *o) {\n", sn, sn);
    b_putf(&g, "    static char buf[512];\n");
    b_putf(&g, "    int off = 0; int first = 1;\n");
    b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"{ \");\n");
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(sn, f);
        if (!fn) break;
        const char *ft = cmc_struct_field_type_n(sn, f);
        CmcType fk = cmc_struct_field_kind(sn, fn);
        b_putf(&g, "    if (!first) off += snprintf(buf + off, sizeof buf - off, \", \"); first = 0;\n");
        b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"%s: \");\n", fn);
        /* dispatch on the C type string first: a nested object field's KIND
         * may be unknown even though its type is `struct X *` */
        if (ft && strncmp(ft, "struct ", 7) == 0) {
            const char *st = ft + 7;
            char inner[64]; int ii = 0;
            while (st[ii] && st[ii] != ' ' && st[ii] != '*' && ii < 63) { inner[ii] = st[ii]; ii++; }
            inner[ii] = 0;
            b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"%%s\", %s_str(o->%s));\n", inner, fn);
        }
        else if (ft && strcmp(ft, "mochi_array *") == 0)
            b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"%%s\", mochi_array_inspect(o->%s));\n", fn);
        else if (ft && strcmp(ft, "const char *") == 0)
            b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"'%%s'\", o->%s);\n", fn);
        else if (ft && (strcmp(ft, "int") == 0 || strcmp(ft, "int64_t") == 0)) {
            if (fk == CT_BOOL)
                b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"%%s\", o->%s ? \"true\" : \"false\");\n", fn);
            else
                b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"%%lld\", (long long)o->%s);\n", fn);
        }
        else if (ft && strcmp(ft, "double") == 0)
            b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"%%s\", mochi_fmt_num_js(o->%s));\n", fn);
        else
            b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"%%s\", mochi_val_str_js(o->%s));\n", fn);
    }
    if (cmc_dk_is(sn)) {
        b_put(&g, "    for (MochiMapEntry *e = o->extra ? o->extra->head : NULL; e; e = e->next) {\n");
        b_put(&g, "        if (!first) off += snprintf(buf + off, sizeof buf - off, \", \"); first = 0;\n");
        b_put(&g, "        off += snprintf(buf + off, sizeof buf - off, \"%s: %s\", e->key, mochi_val_str_js(e->val));\n");
        b_put(&g, "    }\n");
    }
    b_put(&g, "    snprintf(buf + off, sizeof buf - off, \" }\");\n");
    b_put(&g, "    return buf;\n}\n\n");
    b_put(&em->fn_extra, g.s);
    free(g.s);
}
/* JSON.stringify form for a shape: {"k":v,...} with JSON quoting. Object
 * fields recurse through their own _json, array fields through
 * mochi_array_json, and the overflow map entries are included too. */
void cmc_emit_json_helper(Emit *em, const char *sn) {
    Buf g; b_init(&g);
    b_putf(&g, "static const char *%s_json(const struct %s *o) {\n", sn, sn);
    b_putf(&g, "    static char buf[1024];\n");
    b_putf(&g, "    int off = 0; int first = 1;\n");
    b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"{\");\n");
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(sn, f);
        if (!fn) break;
        const char *ft = cmc_struct_field_type_n(sn, f);
        CmcType fk = cmc_struct_field_kind(sn, fn);
        int is_mval = ft && strcmp(ft, "mochi_val") == 0;
        if (!is_mval) {
        b_putf(&g, "    if (!first) off += snprintf(buf + off, sizeof buf - off, \",\"); first = 0;\n");
        b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"\\\"%s\\\":\", \"%s\");\n", fn, fn);
        }
        if (ft && strncmp(ft, "struct ", 7) == 0) {
            const char *st = ft + 7;
            char inner[64]; int ii = 0;
            while (st[ii] && st[ii] != ' ' && st[ii] != '*' && ii < 63) { inner[ii] = st[ii]; ii++; }
            inner[ii] = 0;
            b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"%%s\", %s_json(o->%s));\n", inner, fn);
        }
        else if (ft && strcmp(ft, "mochi_array *") == 0)
            b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"%%s\", mochi_array_json(o->%s));\n", fn);
        else if (ft && strcmp(ft, "const char *") == 0)
            b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"%%s\", mochi_val_json(mochi_str(o->%s)));\n", fn);
        else if (ft && (strcmp(ft, "int") == 0 || strcmp(ft, "int64_t") == 0)) {
            if (fk == CT_BOOL)
                b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"%%s\", o->%s ? \"true\" : \"false\");\n", fn);
            else
                b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"%%lld\", (long long)o->%s);\n", fn);
        }
        else if (ft && strcmp(ft, "double") == 0)
            b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"%%s\", mochi_fmt_num_js(o->%s));\n", fn);
        else if (is_mval) {
            /* mochi_val field: JSON.stringify omits function and undefined values */
            b_putf(&g, "    if (mochi_is_fn(o->%s) || mochi_val_is_undef(o->%s)) { /* omit */ }\n", fn, fn);
            b_putf(&g, "    else {\n");
            b_putf(&g, "        if (!first) off += snprintf(buf + off, sizeof buf - off, \",\"); first = 0;\n");
            b_putf(&g, "        off += snprintf(buf + off, sizeof buf - off, \"\\\"%s\\\":\", \"%s\");\n", fn, fn);
            b_putf(&g, "        off += snprintf(buf + off, sizeof buf - off, \"%%s\", mochi_val_json(o->%s));\n", fn);
            b_putf(&g, "    }\n");
        }
        else
            b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"%%s\", mochi_val_json(o->%s));\n", fn);
    }
    if (cmc_dk_is(sn)) {
        b_put(&g, "    for (MochiMapEntry *e = o->extra ? o->extra->head : NULL; e; e = e->next) {\n");
        b_put(&g, "        if (e->key && e->key[0] == '#') { /* internal: accessor slots */\n");
        b_put(&g, "            if (strncmp(e->key, \"#get:\", 5) == 0) {\n");
        b_put(&g, "                mochi_val __gv = mochi_invoke(e->val, mochi_obj_box((void *)o), 0, NULL);\n");
        b_put(&g, "                if (!first) off += snprintf(buf + off, sizeof buf - off, \",\"); first = 0;\n");
        b_put(&g, "                off += snprintf(buf + off, sizeof buf - off, \"%s:%s\", mochi_val_json(mochi_str(e->key + 5)), mochi_val_json(__gv));\n");
        b_put(&g, "            }\n");
        b_put(&g, "            continue;\n");
        b_put(&g, "        }\n");
        b_put(&g, "        if (!first) off += snprintf(buf + off, sizeof buf - off, \",\"); first = 0;\n");
        b_put(&g, "        off += snprintf(buf + off, sizeof buf - off, \"%%s:%%s\", e->key, mochi_val_json(e->val));\n");
        b_put(&g, "    }\n");
    }
    b_put(&g, "    snprintf(buf + off, sizeof buf - off, \"}\");\n");
    b_put(&g, "    return buf;\n}\n\n");
    b_put(&em->fn_extra, g.s);
    free(g.s);
}
/* Runtime key list for a shape: the static field names, then the overflow
 * map keys — exactly JS enumeration order. Powers for-in over an object and
 * Object.keys(obj); the static-field-only list the old for-in used missed
 * every runtime key. */
void ensure_keys_helpers(Emit *em, const char *sn) {
    if (!sn) return;
    for (int i = 0; i < em->keys_n; i++)
        if (strcmp(em->keys_shapes[i], sn) == 0) return;
    if (em->keys_n < 64) em->keys_shapes[em->keys_n++] = sn;
    Buf g; b_init(&g);
    b_putf(&g, "static mochi_array *%s_keys(const struct %s *o) {\n", sn, sn);
    b_putf(&g, "    mochi_array *k = mochi_array_new();\n");
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(sn, f);
        if (!fn) break;
        /* a field widened to mochi_val can be "deleted" (set to undef); a
         * deleted key must disappear from Object.keys, like node */
        if (cmc_struct_field_kind(sn, fn) == CT_MOCHI_VAL)
            b_putf(&g, "    if (!mochi_val_is_nullish(o->%s)) mochi_array_push(k, mochi_str(\"%s\"));\n", fn, fn);
        else
            b_putf(&g, "    mochi_array_push(k, mochi_str(\"%s\"));\n", fn);
    }
    if (cmc_dk_is(sn))
            b_put(&g, "    for (MochiMapEntry *e = o->extra ? o->extra->head : NULL; e; e = e->next)\n"
                      "        if (e->key && e->key[0] == '#') { if (strncmp(e->key, \"#get:\", 5) == 0) mochi_array_push(k, mochi_str(e->key + 5)); }\n"
                      "        else mochi_array_push(k, mochi_str(e->key));\n");
    b_put(&g, "    return k;\n}\n\n");
    /* membership test: `key in obj` */
    b_putf(&g, "static int %s_has(const struct %s *o, const char *k) {\n", sn, sn);
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(sn, f);
        if (!fn) break;
        if (cmc_struct_field_kind(sn, fn) == CT_MOCHI_VAL)
            b_putf(&g, "    if (!strcmp(k, \"%s\") && !mochi_val_is_nullish(o->%s)) return 1;\n", fn, fn);
        else
            b_putf(&g, "    if (!strcmp(k, \"%s\")) return 1;\n", fn);
    }
    if (cmc_dk_is(sn)) {
        b_put(&g, "    if (o->extra) { char __hk[512]; snprintf(__hk, sizeof __hk, \"#get:%s\", k); if (mochi_map_has(o->extra, __hk)) return 1; return mochi_map_has(o->extra, k); }\n");
    }
    b_put(&g, "    return 0;\n}\n\n");
    /* values in key order: Object.values(obj) */
    b_putf(&g, "static mochi_array *%s_values(const struct %s *o) {\n", sn, sn);
    b_put(&g, "    mochi_array *v = mochi_array_new();\n");
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(sn, f);
        if (!fn) break;
        Buf rhs; b_init(&rhs); b_putf(&rhs, "o->%s", fn);
        char *bx = dk_box(cmc_struct_field_kind(sn, fn), rhs.s);
        if (cmc_struct_field_kind(sn, fn) == CT_MOCHI_VAL)
            b_putf(&g, "    if (!mochi_val_is_nullish(o->%s)) mochi_array_push(v, %s);\n", fn, bx);
        else
            b_putf(&g, "    mochi_array_push(v, %s);\n", bx);
        free(bx); free(rhs.s);
    }
    if (cmc_dk_is(sn))
        b_put(&g, "    for (MochiMapEntry *e = o->extra ? o->extra->head : NULL; e; e = e->next)\n"
                  "        if (e->key && e->key[0] == '#') { if (strncmp(e->key, \"#get:\", 5) == 0) mochi_array_push(v, mochi_invoke(e->val, mochi_obj_box((void *)o), 0, NULL)); }\n"
                  "        else mochi_array_push(v, e->val);\n");
    b_put(&g, "    return v;\n}\n\n");
    /* [key, value] pairs: Object.entries(obj) */
    b_putf(&g, "static mochi_array *%s_entries(const struct %s *o) {\n", sn, sn);
    b_put(&g, "    mochi_array *e = mochi_array_new();\n");
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(sn, f);
        if (!fn) break;
        Buf rhs; b_init(&rhs); b_putf(&rhs, "o->%s", fn);
        char *bx = dk_box(cmc_struct_field_kind(sn, fn), rhs.s);
        if (cmc_struct_field_kind(sn, fn) == CT_MOCHI_VAL)
            b_putf(&g, "    if (!mochi_val_is_nullish(o->%s)) { mochi_array *pair = mochi_array_new(); mochi_array_push(pair, mochi_str(\"%s\")); "
                       "mochi_array_push(pair, %s); mochi_array_push(e, mochi_arr_box(pair)); }\n", fn, fn, bx);
        else
            b_putf(&g, "    { mochi_array *pair = mochi_array_new(); mochi_array_push(pair, mochi_str(\"%s\")); "
                       "mochi_array_push(pair, %s); mochi_array_push(e, mochi_arr_box(pair)); }\n", fn, bx);
        free(bx); free(rhs.s);
    }
    if (cmc_dk_is(sn))
            b_put(&g, "    for (MochiMapEntry *m = o->extra ? o->extra->head : NULL; m; m = m->next) {\n"
                      "        if (m->key && m->key[0] == '#') { if (strncmp(m->key, \"#get:\", 5) != 0) continue;\n"
                      "            mochi_array *pair = mochi_array_new();\n"
                      "            mochi_array_push(pair, mochi_str(m->key + 5)); mochi_array_push(pair, mochi_invoke(m->val, mochi_obj_box((void *)o), 0, NULL));\n"
                      "            mochi_array_push(e, mochi_arr_box(pair)); continue; }\n"
                      "        mochi_array *pair = mochi_array_new();\n"
                      "        mochi_array_push(pair, mochi_str(m->key)); mochi_array_push(pair, m->val);\n"
                      "        mochi_array_push(e, mochi_arr_box(pair)); }\n");
    b_put(&g, "    return e;\n}\n\n");
    b_put(&em->fn_extra, g.s);
    free(g.s);
}
void ensure_dk_helpers(Emit *em, const char *sn) {
    if (!sn) return;
    for (int i = 0; i < em->dk_n; i++)
        if (strcmp(em->dk_shapes[i], sn) == 0) return;
    if (em->dk_n < 64) em->dk_shapes[em->dk_n++] = sn;
    cmc_dk_register(sn);
    Buf g; b_init(&g);
    b_putf(&g, "static mochi_val %s_get(const struct %s *o, const char *k) {\n", sn, sn);
    /* class accessors answer dynamic reads: obj["prop"] runs the getter */
    for (int mi = 0; mi < em->m_n; mi++) {
        if (!em->m_is_getter[mi] || !em->m_shape[mi] || !em->m_fn[mi]) continue;
        if (strcmp(em->m_shape[mi], sn) != 0) continue;
        Buf call; b_init(&call);
        b_putf(&call, "%s(o)", em->m_fn[mi]);
        char *bx = dk_box(em->m_ret[mi], call.s);
        b_putf(&g, "    if (!strcmp(k, \"%s\")) return %s;\n", em->m_field[mi], bx);
        free(bx); free(call.s);
    }
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(sn, f);
        if (!fn) break;
        Buf rhs; b_init(&rhs); b_putf(&rhs, "o->%s", fn);
        char *bx = dk_box(cmc_struct_field_kind(sn, fn), rhs.s);
        b_putf(&g, "    if (!strcmp(k, \"%s\")) return %s;\n", fn, bx);
        free(bx); free(rhs.s);
    }
    b_put(&g, "    if (o->extra) { char __gk[512]; snprintf(__gk, sizeof __gk, \"#get:%s\", k); mochi_val __gf = mochi_map_get(o->extra, __gk); if (!mochi_val_is_nullish(__gf)) return mochi_invoke(__gf, mochi_obj_box((void *)o), 0, NULL); }\n");
    b_put(&g, "    if (o->extra) return mochi_map_get(o->extra, k);\n");
    b_put(&g, "    return mochi_undef();\n}\n");
    b_putf(&g, "static void %s_set(struct %s *o, const char *k, mochi_val v) {\n", sn, sn);
    /* class accessors own dynamic writes too: obj["prop"] = x runs the setter */
    for (int mi = 0; mi < em->m_n; mi++) {
        if (!em->m_is_setter[mi] || !em->m_shape[mi] || !em->m_fn[mi]) continue;
        if (strcmp(em->m_shape[mi], sn) != 0) continue;
        const char *ub = dk_unbox(em->m_ret[mi]);
        b_putf(&g, "    if (!strcmp(k, \"%s\")) { %s(o, %s); return; }\n",
               em->m_field[mi], em->m_fn[mi], ub);
    }
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(sn, f);
        if (!fn) break;
        const char *ub = dk_unbox(cmc_struct_field_kind(sn, fn));
        b_putf(&g, "    if (!strcmp(k, \"%s\")) { o->%s = %s; mochi_obj_adapter_set((void *)o, \"%s\", v); return; }\n", fn, fn, ub, fn);
    }
    b_put(&g, "    if (o->extra) { char __sk[512]; snprintf(__sk, sizeof __sk, \"#set:%s\", k); mochi_val __sf = mochi_map_get(o->extra, __sk); if (!mochi_val_is_nullish(__sf)) { mochi_invoke(__sf, mochi_obj_box((void *)o), 1, &v); return; } }\n");
        b_put(&g, "    if (!o->extra) o->extra = mochi_map_new();\n");
        b_put(&g, "    mochi_map_set(o->extra, k, v); mochi_obj_adapter_set((void *)o, k, v);\n}\n\n");
    b_put(&em->fn_extra, g.s);
    free(g.s);
}

EStr emit_member(Emit *em, CmcNode *n) {
    EStr o = emit_expr(em, n->obj);
    if (n->computed) {
        EStr idx = emit_expr(em, n->prop);
        if (n->prop && n->prop->kind == N_IDENT) {
            CmcSym *is = cmc_env_lookup(&em->env, n->prop->name);
            if (is) idx.type = is->type;
        }
        if (o.type == CT_ARR) {
            Buf b, iv; b_init(&b); b_init(&iv);
            co_int(&iv, idx);
            b_putf(&b, "mochi_array_get(%s, %s)", o.code, iv.s);
            free(iv.s);
            return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
        }
        if (o.type == CT_STR && !(n->third && n->third->kind == N_CALL)) {
                            /* `s[i]` is charAt; `s[m]` where m is a runtime STRING is
                             * a dynamic method dispatch (s.toUpperCase, s.trim, ...).
                             * The name is only known at runtime, so the lookup itself
                             * must be boxed: `s[m](args)` goes through mochi_call. */
                            if (!(idx.type == CT_STR || cmc_is_str_code(idx.code))) {
                                Buf b, iv; b_init(&b); b_init(&iv);
                                co_int(&iv, idx);
                                b_putf(&b, "mochi_str_index(%s, %s)", o.code, iv.s);
                                                                free(iv.s);
                                                                return estr(b.s, CT_MOCHI_VAL, 0, 1, NULL);  /* s[i] is undefined OOB, not "" */
                            }
                            Buf ks; b_init(&ks); co_str(em, &ks, idx);
                            Buf b; b_init(&b);
                            b_putf(&b, "mochi_str_method(%s, %s)", o.code, ks.s);
                            free(ks.s);
                            return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
                        }
        /* object + compile-time constant key -> static field access */
        if (o.type == CT_OBJ) {
            const char *k = kfold(em, n->prop);
            if (k) return emit_member_field(em, o, n->obj, k, n->optional);
            /* runtime key: dispatch via the shape's get helper (dynamic typing) */
            if (o.struct_name) {
                ensure_dk_helpers(em, o.struct_name);
                Buf ks; b_init(&ks); co_str(em, &ks, idx);
                Buf b; b_init(&b);
                b_putf(&b, "%s_get(%s, %s)", o.struct_name, o.code, ks.s);
                free(ks.s);
                return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
            }
            fprintf(stderr, "cmochi:%d:%d: warning: dynamic computed key on object unsupported (no static shape)\n", n->line, n->col);
            return estr("0", CT_UNKNOWN, 0, 0, NULL);
        }
        Buf b; b_init(&b);
        if (o.type == CT_MOCHI_VAL || cmc_is_val_code(o.code)) {
            Buf k; b_init(&k); co_str(em, &k, idx);
            b_putf(&b, "mochi_val_get(%s, %s)", o.code, k.s);
            free(k.s);
            return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
        }
        b_putf(&b, "%s", o.code);
        return estr(b.s, CT_UNKNOWN, o.escapes, o.ptr, NULL);
    }
    const char *prop = n->prop ? n->prop->name : "";
        /* Static constants of the numeric built-in globals are compile-time literals
         * in JS. Reading them as a property of the empty cmochi_undefined() pseudo
         * object yields undefined (=> NaN in any arithmetic, so
         * Number.MAX_SAFE_INTEGER + 1 === 9007199254740992 was false). They are
         * folded here to their literal values instead. A local shadowing Math or
         * Number is not expected in real programs. */
        if (n->obj && n->obj->kind == N_IDENT && n->obj->name) {
            const char *g = n->obj->name; double cn = 0; int is_const = 1;
            if (strcmp(g, "Number") == 0) {
                if (strcmp(prop, "MAX_SAFE_INTEGER") == 0) cn = 9007199254740991.0;
                else if (strcmp(prop, "MIN_SAFE_INTEGER") == 0) cn = -9007199254740991.0;
                else if (strcmp(prop, "MAX_VALUE") == 0) cn = 1.7976931348623157e308;
                else if (strcmp(prop, "MIN_VALUE") == 0) cn = 5e-324;
                else if (strcmp(prop, "EPSILON") == 0) cn = 2.220446049250313e-16;
                else if (strcmp(prop, "POSITIVE_INFINITY") == 0) return estr(strdup("(1.0/0.0)"), CT_DOUBLE, 0, 0, NULL);
                else if (strcmp(prop, "NEGATIVE_INFINITY") == 0) return estr(strdup("(-1.0/0.0)"), CT_DOUBLE, 0, 0, NULL);
                else if (strcmp(prop, "NaN") == 0) return estr(strdup("(0.0/0.0)"), CT_DOUBLE, 0, 0, NULL);
                else is_const = 0;
            } else if (strcmp(g, "Math") == 0) {
                if (strcmp(prop, "PI") == 0) cn = 3.141592653589793;
                else if (strcmp(prop, "E") == 0) cn = 2.718281828459045;
                else if (strcmp(prop, "LN2") == 0) cn = 0.6931471805599453;
                else if (strcmp(prop, "LN10") == 0) cn = 2.302585092994046;
                else if (strcmp(prop, "LOG2E") == 0) cn = 1.4426950408889634;
                else if (strcmp(prop, "LOG10E") == 0) cn = 0.4342944819032518;
                else if (strcmp(prop, "SQRT2") == 0) cn = 1.4142135623730951;
                else if (strcmp(prop, "SQRT1_2") == 0) cn = 0.7071067811865476;
                else is_const = 0;
            } else is_const = 0;
            if (is_const) {
                char buf[48]; snprintf(buf, sizeof buf, "(%.17g)", cn);
                return estr(strdup(buf), CT_DOUBLE, 0, 0, NULL);
            }
        }
        return emit_member_field(em, o, n->obj, prop, n->optional);
    }

static void collect_cat_operands(Emit *em, CmcNode *n, CmcNode ***ops, int *cnt, int *cap) {
    if (n && n->kind == N_BIN && n->op == TK_PLUS &&
        cmc_type_of(em->ctx, &em->env, n) == CT_STR) {
        collect_cat_operands(em, n->lhs, ops, cnt, cap);
        collect_cat_operands(em, n->rhs, ops, cnt, cap);
        return;
    }
    if (*cnt >= *cap) {
        *cap = *cap ? *cap * 2 : 8;
        *ops = (CmcNode **)realloc(*ops, sizeof(CmcNode *) * (size_t)*cap);
    }
    (*ops)[(*cnt)++] = n;
}

EStr emit_bin(Emit *em, CmcNode *n) {
    if (n->op == TK_PLUS && cmc_type_of(em->ctx, &em->env, n) == CT_STR) {
        CmcNode **ops = NULL; int nops = 0, cap = 0;
        collect_cat_operands(em, n, &ops, &nops, &cap);
        Buf chain; b_init(&chain);
        for (int i = 0; i < nops; i++) {
            EStr e = emit_expr(em, ops[i]);
            Buf cs; b_init(&cs);
            co_str(em, &cs, e);
            const char *tn = tmp_name(em, "__cat");
            Buf decl; b_init(&decl);
            /* A CT_STR lvalue can hold NULL when a nullish value was coerced
             * into the slot (e.g. a param receiving `undefined` for a missing
             * argument). JS string concat of that is "undefined"/"null", so a
             * plain strdup would silently drop the segment. Only lvalue nodes
             * are safe to evaluate twice; call results typed CT_STR are real
             * strings and are never NULL. */
            if (e.type == CT_STR && !expr_has_side_effect(ops[i]))
                b_putf(&decl, "const char *%s = mochi_map_strdup(%s ? %s : \"undefined\");", tn, cs.s, cs.s);
            else
                b_putf(&decl, "const char *%s = mochi_map_strdup(%s);", tn, cs.s);
            e_preline(em, decl.s);
            free(decl.s); free(cs.s);
            if (i == 0) b_put(&chain, tn);
            else {
                Buf next; b_init(&next);
                b_putf(&next, "mochi_concat(%s, %s)", chain.s, tn);
                free(chain.s); chain = next;
            }
        }
        free(ops);
        return estr(chain.s, CT_STR, 1, 1, NULL);
    }
    EStr l = emit_expr(em, n->lhs);
    EStr r = emit_expr(em, n->rhs);
    Buf b; b_init(&b);
    switch (n->op) {
        case TK_PLUS: {
            if (l.type == CT_STR || r.type == CT_STR) {
                Buf ls, rs; b_init(&ls); b_init(&rs);
                if (expr_has_side_effect(n->lhs)) {
                    const char *tn = tmp_name(em, "__binl");
                    const char *ty = cmc_type_name(l.type);
                    if (l.type == CT_VOID) ty = "int";
                    Buf decl; b_init(&decl);
                    b_putf(&decl, "%s %s = %s;", ty, tn, l.code);
                    e_preline(em, decl.s);
                    free(decl.s);
                    l = estr(tn, l.type, 0, 0, l.struct_name);
                }
                if (expr_has_side_effect(n->rhs)) {
                    const char *tn = tmp_name(em, "__binr");
                    const char *ty = cmc_type_name(r.type);
                    if (r.type == CT_VOID) ty = "int";
                    Buf decl; b_init(&decl);
                    b_putf(&decl, "%s %s = %s;", ty, tn, r.code);
                    e_preline(em, decl.s);
                    free(decl.s);
                    r = estr(tn, r.type, 0, 0, r.struct_name);
                }
                flush_pre(em);
                co_str(em, &ls, l); co_str(em, &rs, r);
                b_putf(&b, "mochi_concat(%s, %s)", ls.s, rs.s);
                free(ls.s); free(rs.s);
                return estr(b.s, CT_STR, 1, 1, NULL);
            }
            Buf ln, rn; b_init(&ln); b_init(&rn);
                        co_num(em, &ln, l); co_num(em, &rn, r);
                        /* A tagged (mochi_val) operand could be a string at runtime, so `+`
                         * must keep JS semantics: if either side is a string the result is
                         * a CONCATENATION ("1"+"two" = "1two"), else numeric. The result is
                         * itself tagged (a boxed number or string). */
                        if (l.type == CT_MOCHI_VAL || r.type == CT_MOCHI_VAL) {
                            Buf lb, rb; b_init(&lb); b_init(&rb);
                            co_box(&lb, l); co_box(&rb, r);
                            b_putf(&b, "mochi_dyn_add(%s, %s)", lb.s, rb.s);
                            free(lb.s); free(rb.s); free(ln.s); free(rn.s);
                            return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
                        }
                        b_putf(&b, "(%s + %s)", ln.s, rn.s);
            free(ln.s); free(rn.s);
            int nullish = (l.type == CT_NULL || l.type == CT_UNDEF ||
                           r.type == CT_NULL || r.type == CT_UNDEF);
            int as_bool = (l.type == CT_BOOL || r.type == CT_BOOL);
            CmcType t = (l.type == CT_DOUBLE || r.type == CT_DOUBLE ||
                         l.type == CT_INT64 || r.type == CT_INT64 ||
                         nullish || as_bool) ? CT_DOUBLE : CT_INT;
            return estr(b.s, t, 0, 0, NULL);
        }
        case TK_MINUS: case TK_STAR: {
            Buf ln, rn; b_init(&ln); b_init(&rn);
            co_num(em, &ln, l); co_num(em, &rn, r);
            b_putf(&b, "(%s %s %s)", ln.s, n->op == TK_MINUS ? "-" : "*", rn.s);
            free(ln.s); free(rn.s);
            return estr(b.s, CT_DOUBLE, 0, 0, NULL);
        }
        case TK_SLASH: {
            Buf ln, rn; b_init(&ln); b_init(&rn);
            co_num(em, &ln, l); co_num(em, &rn, r);
            /* JS division is always floating point: 7 / 2 == 3.5 */
            b_putf(&b, "((double)(%s) / (double)(%s))", ln.s, rn.s);
            free(ln.s); free(rn.s);
            return estr(b.s, CT_DOUBLE, 0, 0, NULL);
        }
        case TK_PERCENT: {
            if (l.type == CT_INT && r.type == CT_INT) { b_putf(&b, "(%s %% %s)", l.code, r.code); return estr(b.s, CT_INT, 0, 0, NULL); }
            b_putf(&b, "fmod(%s, %s)", l.code, r.code);
            return estr(b.s, CT_DOUBLE, 0, 0, NULL);
        }
        case TK_STARSTAR: {
            b_putf(&b, "pow(%s, %s)", l.code, r.code);
            return estr(b.s, CT_DOUBLE, 0, 0, NULL);
        }
        case TK_EQEQ: case TK_EQEQEQ: case TK_NE: case TK_NEEQ: {
            /* JS equality: === never coerces across types, == coerces but
             * null/undefined are equal ONLY to each other. */
            int strict = (n->op == TK_EQEQEQ || n->op == TK_NEEQ);
            int neg    = (n->op == TK_NE || n->op == TK_NEEQ);
            int lk = cmc_js_kind(l.type), rk = cmc_js_kind(r.type);
            int lnullish = (lk == 3 || lk == 4), rnullish = (rk == 3 || rk == 4);
            Buf eqb; b_init(&eqb);
            if (lk == 6 || rk == 6) {
                /* one side is only known at runtime: compare tagged values */
                Buf lv, rv; b_init(&lv); b_init(&rv);
                if (l.type == CT_MOCHI_VAL) b_put(&lv, l.code); else co_box(&lv, l);
                if (r.type == CT_MOCHI_VAL) b_put(&rv, r.code); else co_box(&rv, r);
                b_putf(&eqb, "mochi_val_%s_eq(%s, %s)", strict ? "strict" : "loose", lv.s, rv.s);
                free(lv.s); free(rv.s);
            } else if (lnullish && rnullish) {
                /* null/undefined: loosely equal to each other, strictly only
                 * when both are the same one */
                b_putf(&eqb, "%d", strict ? (lk == rk) : 1);
            } else if (lnullish || rnullish) {
                b_put(&eqb, "0");               /* bottom value vs anything else */
            } else if (strict && lk != rk) {
                b_put(&eqb, "0");               /* === across two JS types is false */
            } else if (lk == 5 && rk == 5) {
                /* reference identity — cast to void* so two different struct
                 * shapes compare cleanly instead of warning */
                b_putf(&eqb, "((const void *)(%s) == (const void *)(%s))", l.code, r.code);
            } else if (l.type == CT_STR && r.type == CT_STR) {
                em->need_string = 1;
                b_putf(&eqb, "(strcmp(%s, %s) == 0)", l.code, r.code);
            } else {
                Buf ln, rn; b_init(&ln); b_init(&rn);
                co_num(em, &ln, l); co_num(em, &rn, r);
                b_putf(&eqb, "(%s == %s)", ln.s, rn.s);
                free(ln.s); free(rn.s);
            }
            if (neg) b_putf(&b, "(!(%s))", eqb.s); else b_putf(&b, "(%s)", eqb.s);
            free(eqb.s);
            return estr(b.s, CT_BOOL, 0, 0, NULL);
        }
        case TK_LT: case TK_LE: case TK_GT: case TK_GE: {
            const char *op = n->op == TK_LT ? "<" : n->op == TK_LE ? "<=" :
                             n->op == TK_GT ? ">" : ">=";
            if (l.type == CT_STR && r.type == CT_STR) {
                em->need_string = 1;
                b_putf(&b, "(strcmp(%s, %s) %s 0)", l.code, r.code, op);
            } else {
                Buf ln, rn; b_init(&ln); b_init(&rn);
                co_num(em, &ln, l); co_num(em, &rn, r);
                b_putf(&b, "(%s %s %s)", ln.s, op, rn.s);
                free(ln.s); free(rn.s);
            }
            return estr(b.s, CT_BOOL, 0, 0, NULL);
        }
        case TK_INSTANCEOF: {
            /* `x instanceof C`: the right side names a class. Instances are
             * shaped structs, so the test is "the instance's shape is that class
             * or any of its bases" - resolved at compile time from the class
             * registry. A boxed (dynamically typed) left side has no shape, so
             * it answers false rather than guessing. */
            int match = 0;
            if (n->rhs && n->rhs->kind == N_IDENT && n->rhs->name) {
                const char *sh = l.struct_name;
                for (int guard = 0; guard < 16 && sh; guard++) {
                    const char *cn = NULL, *cb = NULL;
                    for (int ci = 0; ci < em->cl_n; ci++)
                        if (em->cl_struct[ci] && !strcmp(em->cl_struct[ci], sh)) {
                            cn = em->cl_name[ci]; cb = em->cl_base[ci]; break;
                        }
                    if (!cn) break;
                    if (!strcmp(cn, n->rhs->name)) { match = 1; break; }
                    sh = NULL;
                    for (int ci = 0; ci < em->cl_n; ci++)
                        if (em->cl_name[ci] && cb && !strcmp(em->cl_name[ci], cb)) {
                            sh = em->cl_struct[ci]; break;
                        }
                }
            }
            b_putf(&b, "(%d)", match ? 1 : 0);
            return estr(b.s, CT_BOOL, 0, 0, NULL);
        }
        case TK_IN: {
            /* `key in obj`: runtime membership over the shape's fields and
             * its overflow map */
            if (r.type == CT_OBJ && r.struct_name) {
                ensure_keys_helpers(em, r.struct_name);
                Buf ks; b_init(&ks); co_str(em, &ks, l);
                b_putf(&b, "%s_has(%s, %s)", r.struct_name, r.code, ks.s);
                free(ks.s);
                return estr(b.s, CT_BOOL, 0, 0, NULL);
            }
            fprintf(stderr, "cmochi: warning: the `in` operator needs an object on the right side\n");
            b_putf(&b, "(0)");
            return estr(b.s, CT_BOOL, 0, 0, NULL);
        }
        case TK_AND: case TK_OR: case TK_XOR:
            b_putf(&b, "(%s %s %s)", l.code, n->op == TK_AND ? "&" : n->op == TK_OR ? "|" : "^", r.code);
            return estr(b.s, CT_INT, 0, 0, NULL);
        case TK_SHL: b_putf(&b, "(%s << %s)", l.code, r.code); return estr(b.s, CT_INT, 0, 0, NULL);
        case TK_SHR: b_putf(&b, "(%s >> %s)", l.code, r.code); return estr(b.s, CT_INT, 0, 0, NULL);
        case TK_SHRU: b_putf(&b, "((unsigned)%s >> %s)", l.code, r.code); return estr(b.s, CT_INT, 0, 0, NULL);
        case TK_ANDAND: case TK_OROR: {
                    /* JS returns an operand, not a coerced boolean. Coerce both sides
                     * for the C truth test, but keep a boxed/dynamic result type so a
                     * following member read stays on the runtime-value path.
                     * The plain C `&&`/`||` path is only safe when BOTH sides are
                     * booleans: `3 && 5` is 3 in JS, never `true`. */
                    int both_bool = (l.type == CT_BOOL && r.type == CT_BOOL);
                    Buf lb, rb; b_init(&lb); b_init(&rb);
                    co_bool(em, &lb, l); co_bool(em, &rb, r);
                    CmcType rt = CT_BOOL;
                    if (!both_bool)
                        rt = CT_MOCHI_VAL;
                    if (rt == CT_BOOL) {
                const char *op = n->op == TK_ANDAND ? "&&" : "||";
                b_putf(&b, "((%s) %s (%s))", lb.s, op, rb.s);
            } else {
                Buf lv, rv; b_init(&lv); b_init(&rv);
                co_box(&lv, l); co_box(&rv, r);
                if (n->op == TK_ANDAND)
                    b_putf(&b, "((%s) ? (%s) : (%s))", lb.s, rv.s, lv.s);
                else
                    b_putf(&b, "((%s) ? (%s) : (%s))", lb.s, lv.s, rv.s);
                free(lv.s); free(rv.s);
            }
            free(lb.s); free(rb.s);
            return estr(b.s, rt, 0, 0, NULL);
        }
        case TK_NULLISH: {
            /* `a ?? rhs` — if `a` is a nullish-guarded param, use its has_X;
             * if it's a pointer type, test NULL; numbers are never nullish. */
            const char *has = NULL;
            if (n->lhs && n->lhs->kind == N_IDENT) {
                CmcSym *s = cmc_env_lookup(&em->env, n->lhs->name);
                if (s && s->has_name) has = s->has_name;
            }
            Buf rb; b_init(&rb);
            if (l.type == CT_MOCHI_VAL) co_box(&rb, r);
            else b_put(&rb, r.code);
            if (has) b_putf(&b, "(%s ? (%s) : (%s))", has, l.code, rb.s);
            else if (l.type == CT_MOCHI_VAL)
                b_putf(&b, "(mochi_val_is_nullish(%s) ? (%s) : (%s))", l.code, rb.s, l.code);
            else if (l.type == CT_OBJ || l.type == CT_STR || l.type == CT_ARR)
                b_putf(&b, "((%s) != NULL ? (%s) : (%s))", l.code, l.code, rb.s);
            else if (l.type == CT_NULL || l.type == CT_UNDEF) b_put(&b, rb.s);
            else b_put(&b, l.code);
            free(rb.s);
            return estr(b.s, l.type == CT_MOCHI_VAL ? CT_MOCHI_VAL : l.type, 0, 0, NULL);
        }
        default:
                    /* an operator with no lowering: emit a warning and a compile-time
                     * false. (The old form printed three %s for two arguments, which
                     * is undefined behaviour and produced garbage C.) */
                    fprintf(stderr, "cmochi: warning: operator (op %d) is not lowered; emitting 0\n", (int)n->op);
                    b_putf(&b, "(0)");
                    return estr(b.s, CT_BOOL, 0, 0, NULL);
    }
}

EStr emit_unary(Emit *em, CmcNode *n) {
    if (n->op == TK_TYPEOF) {
        EStr a = emit_expr(em, n->lhs);
        const char *t = "number";
        /* Unknown / boxed / callable operands must be decided at RUNTIME:
         * folding the compile-time guess would freeze the answer at "object"
         * for every dynamic value and lie about functions/undefined. */
        if (a.type == CT_UNKNOWN || a.type == CT_VOID || cmc_is_boxed(a.type)) {
            Buf b; b_init(&b);
            b_putf(&b, "mochi_val_typeof(");
            { Buf c; b_init(&c); co_box(&c, a); b_put(&b, c.s); free(c.s); }
            b_put(&b, ")");
            return estr(b.s, CT_STR, 0, 1, NULL);
        }
        if (a.type == CT_STR) t = "string";
        else if (a.type == CT_OBJ || a.type == CT_ARR || a.type == CT_NULL ||
                 a.type == CT_MOCHI_VAL ||
                 (n->lhs && n->lhs->kind == N_IDENT && n->lhs->name &&
                  (!strcmp(n->lhs->name, "Temporal") || !strcmp(n->lhs->name, "Promise") ||
                   !strcmp(n->lhs->name, "Math") || !strcmp(n->lhs->name, "JSON") ||
                   !strcmp(n->lhs->name, "Object") || !strcmp(n->lhs->name, "Array") ||
                   !strcmp(n->lhs->name, "console")))) t = "object";
        else if (a.type == CT_UNDEF) t = "undefined";
        else if (a.type == CT_BOOL) t = "boolean";
        Buf b; b_init(&b); c_lit(&b, t);
        return estr(b.s, CT_STR, 0, 1, NULL);
    }
    EStr a = emit_expr(em, n->lhs);
    Buf b; b_init(&b);
    switch (n->op) {
        case TK_AWAIT: return a;
        case TK_NOT: { Buf c; b_init(&c); co_bool(em, &c, a); b_putf(&b, "(!(%s))", c.s); free(c.s); return estr(b.s, CT_BOOL, 0, 0, NULL); }
        case TK_TILDE: b_putf(&b, "(~(%s))", a.code); return estr(b.s, CT_INT, 0, 0, NULL);
        case TK_MINUS: { Buf c; b_init(&c); co_num(em, &c, a); b_putf(&b, "(-(%s))", c.s); free(c.s); return estr(b.s, a.type == CT_DOUBLE ? CT_DOUBLE : CT_INT, 0, 0, NULL); }
        case TK_PLUS: { Buf c; b_init(&c); co_num(em, &c, a); b_putf(&b, "(+(%s))", c.s); free(c.s); return estr(b.s, CT_DOUBLE, 0, 0, NULL); }
        case TK_DELETE: {
            /* delete obj[k] / obj.key:
             *  - a runtime key lives in the overflow map -> mochi_map_del
             *  - a static field cannot vanish from the C struct, so it widens
             *    to mochi_val and is set to undefined (JS reads undefined) */
            CmcNode *lhs = n->lhs;
            if (lhs && lhs->kind == N_MEMBER && lhs->obj) {
                EStr o = emit_expr(em, lhs->obj);
                if (o.type == CT_OBJ && o.struct_name) {
                    const char *sn = o.struct_name;
                    const char *key = NULL;
                    if (lhs->computed) key = kfold(em, lhs->prop);
                    else if (lhs->prop) key = lhs->prop->name;
                    if (lhs->computed && !key) {
                        ensure_dk_helpers(em, sn);
                        EStr idx = emit_expr(em, lhs->prop);
                        Buf ks; b_init(&ks); co_str(em, &ks, idx);
                        b_putf(&b, "(mochi_map_del(%s->extra, %s), 1)", o.code, ks.s);
                        free(ks.s);
                        return estr(b.s, CT_BOOL, 0, 0, NULL);
                    }
                    if (key) {
                        const char *ft = cmc_struct_field_type(sn, key);
                        if (!ft) {
                            ensure_dk_helpers(em, sn);
                            b_putf(&b, "(mochi_map_del(%s->extra, \"%s\"), 1)", o.code, key);
                            return estr(b.s, CT_BOOL, 0, 0, NULL);
                        }
                        if (strcmp(ft, "mochi_val") != 0)
                            cmc_shape_widen_field(sn, key, CT_MOCHI_VAL);
                        b_putf(&b, "(%s->%s = mochi_undef(), 1)", o.code, key);
                        return estr(b.s, CT_BOOL, 0, 0, NULL);
                    }
                }
                fprintf(stderr, "cmochi: warning: delete on a non-object property is not supported\n");
            }
            b_putf(&b, "(1)");
            return estr(b.s, CT_BOOL, 0, 0, NULL);
        }
        case TK_VOID: b_putf(&b, "(0)"); return estr(b.s, CT_UNDEF, 0, 0, NULL);
        default: b_put(&b, a.code); return estr(b.s, a.type, a.escapes, a.ptr, NULL);
    }
}

/* The hybrid static/dynamic typing rule: a field's static type can only be
 * kept when the assigned value fits it faithfully. int -> double / int64 is
 * a static promotion (fast path kept); any genuinely incompatible pair (a
 * number field given a string, a string field given a number, etc.) widens
 * to CT_MOCHI_VAL — the dynamic tagged value. */
static CmcType widen_field_type(CmcType fk, CmcType rt) {
    if (fk == rt) return fk;
    if (rt == CT_UNKNOWN) return fk;
    if (fk == CT_INT && rt == CT_DOUBLE) return CT_DOUBLE;
    if (fk == CT_INT && rt == CT_INT64) return CT_INT64;
    if (fk == CT_BOOL && rt == CT_DOUBLE) return CT_DOUBLE;
    if (fk == CT_BOOL && rt == CT_INT) return CT_INT;
    if (fk == CT_BOOL && rt == CT_INT64) return CT_INT64;
    if (fk == CT_MOCHI_VAL) return CT_MOCHI_VAL;
    if (fk == CT_NULL || fk == CT_UNDEF) return fk;
    if (cmc_is_numeric(fk) && (rt == CT_STR || rt == CT_BOOL || rt == CT_ARR ||
        rt == CT_OBJ || rt == CT_NULL || rt == CT_UNDEF || rt == CT_MOCHI_VAL)) return CT_MOCHI_VAL;
    if (fk == CT_STR && (cmc_is_numeric(rt) || rt == CT_BOOL || rt == CT_ARR ||
        rt == CT_OBJ || rt == CT_NULL || rt == CT_UNDEF || rt == CT_MOCHI_VAL)) return CT_MOCHI_VAL;
    if ((fk == CT_ARR || fk == CT_OBJ) && !(rt == CT_ARR || rt == CT_OBJ || rt == CT_NULL || rt == CT_UNDEF))
        return CT_MOCHI_VAL;
    return fk;
}

static void emit_member_assign(Emit *em, Buf *b, EStr o, const char *prop, EStr r) {
    /* a class setter (`set value(x)`) owns the store: assigning to the
     * property is a method call, not a data write, and must not add a
     * struct field that would shadow the accessor for dynamic key reads. */
    if (o.struct_name) {
        for (int mi = 0; mi < em->m_n; mi++) {
            if (!em->m_is_setter[mi] || !em->m_shape[mi] || !em->m_fn[mi]) continue;
            if (!shape_is_same_or_base(em, o.struct_name, em->m_shape[mi])) continue;
            if (strcmp(em->m_field[mi], prop) != 0) continue;
            Buf rv; b_init(&rv);
            CmcType srt = em->m_ret[mi];
            if (srt == CT_STR) co_str(em, &rv, r);
            else if (srt == CT_MOCHI_VAL || srt == CT_OBJ || srt == CT_ARR) co_box(&rv, r);
            else if (srt == CT_BOOL) co_bool(em, &rv, r);
            else co_num(em, &rv, r);
            if (strcmp(em->m_shape[mi], o.struct_name) != 0)
                b_putf(b, "%s((struct %s *)%s, %s)", em->m_fn[mi], em->m_shape[mi], o.code, rv.s);
            else
                b_putf(b, "%s(%s, %s)", em->m_fn[mi], o.code, rv.s);
            free(rv.s);
            return;
        }
    }
    Buf base; b_init(&base); member_base(em, &base, o);
    Buf rv; b_init(&rv);
    const char *ft = o.struct_name ? cmc_struct_field_type(o.struct_name, prop) : NULL;
    if (!ft && o.struct_name && cmc_dk_is(o.struct_name)) {
        /* The shape has a dynamic overflow map: keep this key OUT of the
         * struct so the map preserves JS insertion order (and so a literal
         * key and a runtime key interleave the way JS does). */
        ensure_dk_helpers(em, o.struct_name);
        Buf v; b_init(&v); co_box(&v, r);
        b_putf(b, "%s_set(%s, \"%s\", %s)", o.struct_name, o.code, prop, v.s);
        free(v.s); free(base.s);
        return;
    }
    if (!ft && o.struct_name) {
        /* JS allows point.label = "P" on a shape that only had {x, y}:
         * merge the field into the registered shape so the struct def
         * (emitted at assembly) grows to include it. */
        CmcType vt = r.type;
        if (vt == CT_UNKNOWN) vt = CT_DOUBLE;
        cmc_shape_add_field(o.struct_name, prop, vt);
        cmc_shape_mark_promoted(o.struct_name, prop);
        ft = cmc_struct_field_type(o.struct_name, prop);
    }
    if (o.struct_name && ft && strcmp(ft, "mochi_val") != 0) {
        CmcType fk = cmc_struct_field_kind(o.struct_name, prop);
        CmcType target = widen_field_type(fk, r.type);
        if (target != fk) {
            cmc_shape_widen_field(o.struct_name, prop, target);
            ft = cmc_struct_field_type(o.struct_name, prop);
        }
    }
    if (ft && strcmp(ft, "mochi_val") == 0) co_box(&rv, r);
    else if (ft && strcmp(ft, "const char *") == 0) co_str(em, &rv, r);
    else if (ft && strcmp(ft, "int") == 0) co_int(&rv, r);
    else if (ft && strcmp(ft, "int64_t") == 0) { if (r.type == CT_INT64) b_put(&rv, r.code); else b_putf(&rv, "(int64_t)(%s)", r.code); }
    else if (ft && strcmp(ft, "double") == 0) co_num(em, &rv, r);
    else if (r.type == CT_STR) co_str(em, &rv, r);
    else if (cmc_is_numeric(r.type)) co_num(em, &rv, r);
    else b_put(&rv, r.code);
    b_putf(b, "%s%s = %s", base.s, prop, rv.s);
    free(base.s); free(rv.s);
}

/* The static element type of an array-valued expression: from an array
 * literal's first element, or from the symbol's recorded elem_type when the
 * expression is a variable. This is what makes `var alias = arr` keep the
 * element type of `arr` (a string array stays a string array). */
CmcType cmc_expr_elem_type(Emit *em, CmcNode *n) {
    if (!n) return CT_UNKNOWN;
    if (n->kind == N_ARR && n->nelems > 0) {
        /* Element type is the common type of ALL members, not just the first:
         * `[1,2,3]` stays CT_INT and `["a","b"]` stays CT_STR (existing
         * behaviour), but a mixed literal like `[1,"two"]` is a *dynamic*
         * array — its higher-order callbacks must receive the tagged mochi_val,
         * never the first element's concrete C type (which silently coerces
         * "two"→0 via mochi_val_num). */
        CmcType t0 = cmc_type_of(em->ctx, &em->env, n->elems[0]);
        int all_same = 1, all_num = 1;
        for (int i = 1; i < n->nelems; i++) {
            CmcType ti = cmc_type_of(em->ctx, &em->env, n->elems[i]);
            if (ti != t0) all_same = 0;
            if (!cmc_is_numeric(ti)) all_num = 0;
        }
        if (all_same) return t0;
        if (all_num) return CT_DOUBLE;
        return CT_MOCHI_VAL;
    }
    if (n->kind == N_IDENT) {
        CmcSym *s = cmc_env_lookup(&em->env, n->name);
        if (s && s->type == CT_ARR) return s->elem_type;
    }
    return CT_UNKNOWN;
}

EStr emit_assign(Emit *em, CmcNode *n) {
    EStr r = emit_expr(em, n->rhs);
    Buf b; b_init(&b);
    if (n->lhs->kind == N_IDENT) {
        const char *cap = capt_lvalue(em, n->lhs->name);
        if (cap) {
            char cb2[128];
            if (capt_is_ref(em, n->lhs->name))
                snprintf(cb2, sizeof cb2, "*((struct %s *)__env)->%s", cap, n->lhs->name);
            else
                snprintf(cb2, sizeof cb2, "((struct %s *)__env)->%s", cap, n->lhs->name);
            CmcType ct = CT_UNKNOWN;
            for (int i = 0; i < em->cur_ncapt; i++)
                if (!strcmp(em->cur_capt[i], n->lhs->name)) ct = em->cur_capt_type[i];
            if (n->op == TK_EQ) {
                b_putf(&b, "%s = ", cb2);
                Buf rv; b_init(&rv);
                if (ct == CT_STR) co_str(em, &rv, r);
                else if (cmc_is_numeric(ct)) co_num(em, &rv, r);
                else b_put(&rv, r.code);
                b_put(&b, rv.s);
                free(rv.s);
            } else {
                Buf rv; b_init(&rv);
                if (ct == CT_STR && n->op == TK_PLUSEQ) {
                    co_str(em, &rv, r);
                    b_putf(&b, "%s = mochi_concat(%s, %s)", cb2, cb2, rv.s);
                } else if (ct == CT_MOCHI_VAL && n->op == TK_PLUSEQ) {
                    co_box(&rv, r);
                    b_putf(&b, "%s = mochi_dyn_concat(%s, %s)", cb2, cb2, rv.s);
                } else {
                    if (cmc_is_numeric(ct) || cmc_is_numeric(r.type)) co_num(em, &rv, r);
                    else b_put(&rv, r.code);
                    const char *cop = n->op == TK_MINUSEQ ? "-" : n->op == TK_STAREQ ? "*" :
                                      n->op == TK_SLASHEQ ? "/" : n->op == TK_PERCENTEQ ? "%" : "+";
                    b_putf(&b, "%s = (%s %s %s)", cb2, cb2, cop, rv.s);
                }
                free(rv.s);
            }
            CmcType ct2 = CT_UNKNOWN;
            for (int i = 0; i < em->cur_ncapt; i++)
                if (!strcmp(em->cur_capt[i], n->lhs->name)) ct2 = em->cur_capt_type[i];
            return estr(b.s, ct2 == CT_UNKNOWN ? CT_DOUBLE : ct2, 0, 0, NULL);
        }
        CmcSym *s = cmc_env_lookup(&em->env, n->lhs->name);
        const char *target = s ? s->cname : n->lhs->name;
        CmcType t = s ? s->type : r.type;
        if (s && s->kind == SYM_GLOBAL && s->storage_type != CT_UNKNOWN) t = s->storage_type;
        if (t == CT_UNKNOWN) t = r.type;
        if (t == CT_ARR && n->op == TK_EQ && s) {
            CmcType et = cmc_expr_elem_type(em, n->rhs);
            if (et != CT_UNKNOWN) s->elem_type = et;
        }
        if (n->op == TK_EQ) {
            /* `name = arrow` also names the box (JS name inference) */
            if (n->rhs->kind == N_ARROW && r.code && strstr(r.code, "mochi_fn_box_n(")) {
                size_t len = strlen(r.code);
                if (len > 3 && r.code[len - 1] == ')' && r.code[len - 2] == '\"') {
                    size_t close = len - 2, open = close;
                    while (open > 0 && r.code[open - 1] != '\"') open--;
                    if (open > 0) {
                        size_t nl = strlen(n->lhs->name);
                        char *nc = (char *)malloc(open + nl + 2 + (len - close) + 1);
                        if (nc) {
                            memcpy(nc, r.code, open);
                            memcpy(nc + open, n->lhs->name, nl);
                            strcpy(nc + open + nl, r.code + close);
                            r.code = nc;
                        }
                    }
                }
            }
            Buf rv; b_init(&rv);
            if (t == CT_STR) co_str(em, &rv, r);
            else if (t == CT_BOOL) co_bool(em, &rv, r);
            else if (t == CT_MOCHI_VAL) co_box(&rv, r);
            else if (cmc_is_numeric(t)) co_num(em, &rv, r);
            else b_put(&rv, r.code);
            b_putf(&b, "%s = %s", target, rv.s);
            free(rv.s);
        } else {
            const char *cop = n->op == TK_PLUSEQ ? "+" : n->op == TK_MINUSEQ ? "-" :
                              n->op == TK_STAREQ ? "*" : n->op == TK_ANDEQ ? "&" :
                              n->op == TK_OREQ ? "|" : n->op == TK_XOREQ ? "^" : "+";
            if (t == CT_STR && n->op == TK_PLUSEQ) {
                Buf rv; b_init(&rv); co_str(em, &rv, r);
                b_putf(&b, "%s = mochi_concat(%s, %s)", target, target, rv.s);
                free(rv.s);
            } else {
            Buf rv; b_init(&rv);
            if (t == CT_MOCHI_VAL) co_box(&rv, r);
            else if (t == CT_STR) co_str(em, &rv, r);
            else co_num(em, &rv, r);
            if (t == CT_MOCHI_VAL) {
                if (n->op == TK_OROREQ)      b_putf(&b, "%s = (mochi_val_bool(%s) ? (%s) : (%s))", target, target, target, rv.s);
                else if (n->op == TK_ANDANDEQ) b_putf(&b, "%s = (mochi_val_bool(%s) ? (%s) : (%s))", target, target, rv.s, target);
                else if (n->op == TK_NULLISHEQ) b_putf(&b, "%s = (mochi_val_is_nullish(%s) ? (%s) : (%s))", target, target, rv.s, target);
                else b_putf(&b, "%s %s= %s", target, cop, rv.s);
            } else if (n->op == TK_OROREQ)      { b_putf(&b, "%s = ((%s) ? (%s) : (%s))", target, target, target, rv.s); }
            else if (n->op == TK_ANDANDEQ){ b_putf(&b, "%s = ((%s) ? (%s) : (%s))", target, target, rv.s, target); }
            else if (n->op == TK_NULLISHEQ) {
                if (t == CT_STR || t == CT_OBJ || t == CT_ARR || t == CT_NULL || t == CT_UNDEF)
                    b_putf(&b, "%s = ((%s) != NULL ? (%s) : (%s))", target, target, target, rv.s);
                else
                    b_putf(&b, "(void)(%s)", target);   /* numbers are never nullish */
            }
            else if (n->op == TK_SLASHEQ) b_putf(&b, "%s = (%s / %s)", target, target, rv.s);
            else if (n->op == TK_PERCENTEQ) b_putf(&b, "%s = fmod(%s, %s)", target, target, rv.s);
            else b_putf(&b, "%s %s= %s", target, cop, rv.s);
            free(rv.s);
            }
        }
        return estr(b.s, t, r.escapes, r.ptr, s ? s->struct_name : NULL);
    }
    if (n->lhs->kind == N_MEMBER) {
            CmcNode *m = n->lhs;
            EStr o = emit_expr(em, m->obj);
            /* Compound assignment to a member is a READ-MODIFY-WRITE: without this
             * the op is dropped and `o.n += 1` overwrites the field with 1. */
            if (n->op != TK_EQ && !m->computed && m->prop && m->prop->kind == N_IDENT) {
                EStr cur = emit_member_field(em, o, m->obj, m->prop->name, 0);
                CmcType ct = (cur.type == CT_UNKNOWN || cur.type == CT_NULL ||
                              cur.type == CT_UNDEF) ? CT_DOUBLE : cur.type;
                if (ct == CT_STR || ct == CT_MOCHI_VAL || cmc_is_numeric(ct)) {
                    Buf rv; b_init(&rv);
                    if (ct == CT_STR && n->op == TK_PLUSEQ) co_str(em, &rv, r);
                                    else if (ct == CT_MOCHI_VAL) co_box(&rv, r);
                                    else co_num(em, &rv, r);
                    Buf val; b_init(&val);
                    if (ct == CT_STR && n->op == TK_PLUSEQ) {
                        b_putf(&val, "mochi_concat(%s, %s)", cur.code, rv.s);
                    } else if (ct == CT_MOCHI_VAL) {
                        if (n->op == TK_PLUSEQ)
                            b_putf(&val, "mochi_dyn_add(%s, %s)", cur.code, rv.s);
                        else if (n->op == TK_OROREQ)
                            b_putf(&val, "(mochi_val_bool(%s) ? (%s) : (%s))", cur.code, cur.code, rv.s);
                        else if (n->op == TK_ANDANDEQ)
                            b_putf(&val, "(mochi_val_bool(%s) ? (%s) : (%s))", cur.code, rv.s, cur.code);
                        else if (n->op == TK_NULLISHEQ)
                            b_putf(&val, "(mochi_val_is_nullish(%s) ? (%s) : (%s))", cur.code, rv.s, cur.code);
                        else
                            b_putf(&val, "mochi_dyn_add(%s, %s)", cur.code, rv.s);
                    } else {
                        const char *cop = n->op == TK_MINUSEQ ? "-" : n->op == TK_STAREQ ? "*" :
                                          n->op == TK_SLASHEQ ? "/" : n->op == TK_PERCENTEQ ? "%" :
                                          n->op == TK_ANDEQ ? "&" : n->op == TK_OREQ ? "|" :
                                          n->op == TK_XOREQ ? "^" : "+";
                        b_putf(&val, "(%s %s %s)", cur.code, cop, rv.s);
                    }
                    free(rv.s);
                    CmcType vt = (ct == CT_STR) ? CT_STR
                                : (ct == CT_MOCHI_VAL) ? CT_MOCHI_VAL : ct;
                    emit_member_assign(em, &b, o, m->prop->name, estr(val.s, vt, 0, 0, NULL));
                    free(val.s);
                    return estr(b.s, vt, 0, 0, NULL);
                }
            }
            if ((o.struct_name && !strcmp(o.struct_name, "CmcModule")) || o.type == CT_MOCHI_VAL) {
            Buf key, val; b_init(&key); b_init(&val);
            if (m->computed) {
                const char *k = kfold(em, m->prop);
                if (k) c_lit(&key, k);
                else { EStr idx = emit_expr(em, m->prop); co_str(em, &key, idx); }
            } else c_lit(&key, m->prop && m->prop->name ? m->prop->name : "");
            co_box(&val, r);
            if (o.type == CT_MOCHI_VAL)
                b_putf(&b, "mochi_val_set(%s, %s, %s)", o.code, key.s, val.s);
            else
                b_putf(&b, "mochi_module_set(%s, %s, %s)", o.code, key.s, val.s);
            free(key.s); free(val.s);
            return estr(b.s, CT_UNKNOWN, 0, 0, NULL);
        }
        if (m->computed) {
            EStr idx = emit_expr(em, m->prop);
            /* object + compile-time constant key -> static field assignment */
            if (o.type == CT_OBJ) {
                const char *k = kfold(em, m->prop);
                if (k) {
                    emit_member_assign(em, &b, o, k, r);
                    return estr(b.s, CT_UNKNOWN, 0, 0, NULL);
                }
                /* runtime key: dispatch via the shape's set helper (dynamic typing) */
                if (o.struct_name) {
                    ensure_dk_helpers(em, o.struct_name);
                    Buf ks; b_init(&ks); co_str(em, &ks, idx);
                    Buf v; b_init(&v); co_box(&v, r);
                    Buf b2; b_init(&b2);
                    b_putf(&b2, "%s_set(%s, %s, %s)", o.struct_name, o.code, ks.s, v.s);
                    free(ks.s); free(v.s);
                    return estr(b2.s, CT_MOCHI_VAL, 0, 0, NULL);
                }
                fprintf(stderr, "cmochi:%d:%d: warning: dynamic computed key on object unsupported (no static shape)\n", m->line, m->col);
                return estr("0", CT_UNKNOWN, 0, 0, NULL);
            }
            Buf v; b_init(&v); co_box(&v, r);
            if (cmc_is_val_code(o.code)) {
                Buf ks; b_init(&ks); co_str(em, &ks, idx);
                b_putf(&b, "mochi_val_set(%s, %s, %s)", o.code, ks.s, v.s);
                free(ks.s);
            } else {
                b_putf(&b, "mochi_array_set(%s, %s, %s)", o.code, idx.code, v.s);
            }
            free(v.s);
            return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
        }
        emit_member_assign(em, &b, o, m->prop->name, r);
        return estr(b.s, CT_UNKNOWN, 0, 0, NULL);
    }
    b_put(&b, r.code);
    return estr(b.s, r.type, r.escapes, r.ptr, NULL);
}

EStr emit_update(Emit *em, CmcNode *n) {
    EStr a = emit_expr(em, n->lhs);
    Buf b; b_init(&b);
    if (n->lhs->kind == N_IDENT) {
        const char *capu = capt_lvalue(em, n->lhs->name);
        if (capu) {
            char cb3[128];
            if (capt_is_ref(em, n->lhs->name))
                snprintf(cb3, sizeof cb3, "*((struct %s *)__env)->%s", capu, n->lhs->name);
            else
                snprintf(cb3, sizeof cb3, "((struct %s *)__env)->%s", capu, n->lhs->name);
            b_putf(&b, "(%s %s= 1)", cb3, n->op > 0 ? "+" : "-");
            return estr(b.s, CT_INT, 0, 0, NULL);
        }
        CmcSym *s = cmc_env_lookup(&em->env, n->lhs->name);
        const char *target = s ? s->cname : n->lhs->name;
        int prefix = (n->third != NULL);
        const char *op = n->op > 0 ? "+" : "-";
        if (prefix) {
            b_putf(&b, "(%s %s= 1)", target, op);
            return estr(b.s, s ? s->type : CT_INT, 0, 0, NULL);
        }
        const char *old = tmp_name(em, "old");
        Buf pre; b_init(&pre);
        b_putf(&pre, "%s %s = %s;", cmc_type_name(s ? s->type : CT_INT), old, target);
        b_putf(&pre, "%s %s= 1;", target, op);
        e_preline(em, pre.s);
        free(pre.s);
        return estr(old, s ? s->type : CT_INT, 0, 0, NULL);
    }
    b_put(&b, a.code);
    return estr(b.s, a.type, 0, 0, NULL);
}

EStr emit_cond(Emit *em, CmcNode *n) {
    EStr c = emit_expr(em, n->lhs);
    EStr a = emit_expr(em, n->rhs);
    EStr b2 = emit_expr(em, n->third);
    Buf cc, aa, bb; b_init(&cc); b_init(&aa); b_init(&bb);
    co_bool(em, &cc, c);
    if (a.type == CT_MOCHI_VAL || b2.type == CT_MOCHI_VAL ||
        cmc_is_val_code(a.code) || cmc_is_val_code(b2.code)) {
        Buf av, bv; b_init(&av); b_init(&bv);
        co_box(&av, a); co_box(&bv, b2);
        Buf r; b_init(&r);
        b_putf(&r, "(%s ? %s : %s)", cc.s, av.s, bv.s);
        free(av.s); free(bv.s); free(cc.s); free(aa.s); free(bb.s);
        return estr(r.s, CT_MOCHI_VAL, 0, 0, NULL);
    }
    CmcType t = (a.type == b2.type) ? a.type :
                (a.type == CT_DOUBLE || b2.type == CT_DOUBLE) ? CT_DOUBLE :
                (a.type == CT_STR || b2.type == CT_STR) ? CT_STR :
                (a.type == CT_INT64 || b2.type == CT_INT64) ? CT_INT64 : CT_INT;
    if (t == CT_STR) { co_str(em, &aa, a); co_str(em, &bb, b2); }
    else if (t == CT_BOOL) { co_bool(em, &aa, a); co_bool(em, &bb, b2); }
    else if (cmc_is_numeric(t)) { co_num(em, &aa, a); co_num(em, &bb, b2); }
    else { b_put(&aa, a.code); b_put(&bb, b2.code); }
    Buf b; b_init(&b);
    b_putf(&b, "(%s ? %s : %s)", cc.s, aa.s, bb.s);
    free(cc.s); free(aa.s); free(bb.s);
    return estr(b.s, t, 0, t == CT_STR ? 1 : 0, a.struct_name ? a.struct_name : b2.struct_name);
}

EStr emit_array(Emit *em, CmcNode *n) {
    int nspread = 0;
    for (int i = 0; i < n->nelems; i++) if (n->elems[i]->is_spread) nspread++;
    Buf b; b_init(&b);
    /* A spread element cannot live in the static C initialiser: it has to be
     * spliced at runtime, so `[...a, ...b, c]` builds the array dynamically. */
    if (nspread) b_put(&b, "mochi_array_lit_spread(");
    else b_put(&b, "mochi_array_lit(");
    if (n->nelems == 0) b_put(&b, "(mochi_val *)0, 0");
    else {
        b_put(&b, "(mochi_val[]){");
        for (int i = 0; i < n->nelems; i++) {
            if (i) b_put(&b, ", ");
            if (n->elems[i]->is_spread) {
                /* `...src`: tagged as a spread value, expanded by the helper */
                EStr e = emit_expr(em, n->elems[i]);
                Buf v; b_init(&v); co_box(&v, e);
                b_putf(&b, "mochi_spread_val(%s)", v.s);
                if (e.code != v.s) free(v.s);
                continue;
            }
            EStr e = emit_expr(em, n->elems[i]);
            Buf v; b_init(&v); co_box(&v, e);
            b_put(&b, v.s); free(v.s);
        }
        b_putf(&b, "}, %d", n->nelems);
    }
    b_put(&b, ")");
    return estr(b.s, CT_ARR, 1, 1, NULL);
}

/* lift an object-literal method (also getters/setters) to a static C function
 * that takes the receiver as `struct sn *this_`. Without this the body's `this`
 * resolved to mochi_this() — an unset runtime slot — so `this.v` read garbage.  */
static const char *emit_objmethod_lift(Emit *em, CmcNode *fn, const char *sn, CmcType *ret_out) {
    char fnbuf[64];
    snprintf(fnbuf, sizeof fnbuf, "__cmc_om_%d", em->fnid++);
    const char *fnname = cmc_arena_strndup(em->ctx->arena, fnbuf, strlen(fnbuf));
    int np = fn ? fn->nparams : 0;
    CmcType ret = class_ret_type(fn ? fn->body : NULL, sn);
        if (ret == CT_UNKNOWN) ret = fn_return_type(fn);
        if (ret == CT_UNKNOWN || ret == CT_VOID) ret = CT_INT;
    Buf sig; b_init(&sig);
    char retbuf[64]; const char *retty = cmc_type_name(ret);
    if (ret == CT_OBJ) { snprintf(retbuf, sizeof retbuf, "struct %s *", sn); retty = retbuf; }
    b_putf(&sig, "static %s %s(struct %s *this_", retty, fnname, sn);
    cmc_env_push(&em->env, em->ctx->arena);
    CmcSym *ts = cmc_env_decl(&em->env, "this", CT_OBJ, SYM_PARAM);
    ts->cname = "this_";
    ts->struct_name = sn;
    for (int i = 0; i < np; i++) {
        CmcNode *pn = fn->params[i];
        const char *nm = (pn && pn->kind == N_IDENT) ? pn->name :
                         ((pn && pn->kind == N_ASSIGN && pn->lhs && pn->lhs->kind == N_IDENT)
                           ? pn->lhs->name : "p");
        CmcType pt = class_param_type(fn ? fn->body : NULL, sn, nm);
        if (pt == CT_UNKNOWN || pt == CT_VOID) pt = CT_DOUBLE;
        b_putf(&sig, ", %s %s", cmc_type_name(pt), nm);
        cmc_env_decl(&em->env, nm, pt, SYM_PARAM);
    }
    b_put(&sig, ") {");
    Buf save = em->out;
    Buf body; b_init(&body);
    em->out = body;
    const char *save_this = em->this_name;
    em->this_name = "this_";
    em->indent++;
    e_line(em, sig.s);
    if (fn && fn->body) emit_stmt(em, fn->body);
    em->indent--;
    em->this_name = save_this;
    e_line(em, "}");
    cmc_env_pop(&em->env);
    body = em->out;            /* refreshed after a realloc */
    em->out = save;
    if (!em->fn_extra.s) b_init(&em->fn_extra);
    b_put(&em->fn_extra, body.s);
    b_put(&em->fn_extra, "\n");
    free(body.s);
    free(sig.s);
    if (ret_out) *ret_out = ret;
    return fnname;
}

EStr emit_object(Emit *em, CmcNode *n) {
    int np = n->nprops;
    /* emit all values first so spread sources reveal their struct_name */
    EStr *vals = (EStr *)malloc(sizeof(EStr) * (np ? np : 1));
    for (int i = 0; i < np; i++) vals[i] = (n->props[i].key == NULL && !n->props[i].spread)
        ? estr("0", CT_UNKNOWN, 0, 0, NULL)
        : (n->props[i].value && (n->props[i].value->kind == N_ARROW || n->props[i].value->kind == N_FUNC))
        ? estr("0", CT_UNKNOWN, 0, 0, NULL) /* method: lifted in the prop loop */
        : emit_expr(em, n->props[i].value);
    /* register the base shape (spread props skipped inside register_shape) */
    const char *sn = cmc_register_shape(em->ctx->arena, n);
    /* identifiers (e.g. typed function params) are unknown at shape-registration
     * time; widen fields now that their real types are available. */
    for (int i = 0; i < np; i++) {
        if (!n->props[i].key || n->props[i].spread) continue;
        CmcType vt = vals[i].type;
        if (vt != CT_UNKNOWN && vt != CT_VOID)
            cmc_shape_widen_field(sn, n->props[i].key, vt);
    }
    /* merge spread sources' fields into the shape, in prop order */
    for (int i = 0; i < np; i++) {
        CmcProp *pr = &n->props[i];
        if (!pr->spread) continue;
        const char *ss = vals[i].struct_name;
        if (!ss) {
            /* unknown source type: its fields cannot be enumerated statically.
               Warn loudly instead of silently dropping the spread. */
            fprintf(stderr, "cmochi:%d:%d: warning: object spread source has no static shape "
                            "(fields not copied); give the source a literal/object type\n",
                    n->line, n->col);
            continue;
        }
        for (int f = 0; f < 64; f++) {
            const char *fn = cmc_struct_field_name_n(ss, f);
            if (!fn) break;
            if (cmc_struct_field_type(sn, fn) == NULL)
                cmc_shape_add_field(sn, fn, cmc_struct_field_kind(ss, fn));
        }
    }
    /* reorder fields to JS insertion order (spread sources first, literal last) */
    {
        const char *order[64]; int on = 0;
        for (int i = 0; i < np && on < 64; i++) {
            CmcProp *pr = &n->props[i];
            if (pr->spread) {
                const char *ss = vals[i].struct_name;
                if (!ss) continue;   /* already warned in the merge loop */
                for (int f = 0; f < 64 && on < 64; f++) {
                    const char *fn = cmc_struct_field_name_n(ss, f);
                    if (!fn) break;
                    int dup = 0;
                    for (int d = 0; d < on; d++) if (strcmp(order[d], fn) == 0) { dup = 1; break; }
                    if (!dup) order[on++] = fn;
                }
            } else if (pr->key) {
                const char *k = cmc_field_ident(pr->key);
                int dup = 0;
                for (int d = 0; d < on; d++) if (strcmp(order[d], k) == 0) { dup = 1; break; }
                if (!dup) order[on++] = k;
            }
        }
        if (on) cmc_shape_reorder(sn, order, on);
    }
    const char *obj = tmp_name(em, "obj");
    Buf alloc; b_init(&alloc);
    b_putf(&alloc, "struct %s *%s = (struct %s *)CMC_ALLOC(sizeof(struct %s));", sn, obj, sn, sn);
    e_preline(em, alloc.s);
    free(alloc.s);
    if (cmc_dk_is(sn)) { Buf xinit; b_init(&xinit); b_putf(&xinit, "%s->extra = NULL;", obj);
                         e_preline(em, xinit.s); free(xinit.s); }
    /* flush pending pre-lines now: a lifted method fn must not capture them */
    flush_pre(em);
    /* copy spread source fields, then literal props (later wins) */
    for (int i = 0; i < np; i++) {
        CmcProp *pr = &n->props[i];
        if (pr->spread) {
            const char *ss = vals[i].struct_name;
            if (!ss) continue;   /* already warned in the merge loop */
            for (int f = 0; f < 64; f++) {
                const char *fn = cmc_struct_field_name_n(ss, f);
                if (!fn) break;
                const char *ft = cmc_struct_field_type(ss, fn);
                Buf asg; b_init(&asg);
                if (ft && strcmp(ft, "const char *") == 0)
                    b_putf(&asg, "%s->%s = %s->%s;", obj, fn, vals[i].code, fn);
                else
                    b_putf(&asg, "%s->%s = %s->%s;", obj, fn, vals[i].code, fn);
                e_preline(em, asg.s);
                free(asg.s);
                /* mirror into the object adapter too: the struct field alone is
                 * invisible to the boxed read path (mochi_val_json /
                 * mochi_val_get on a boxed struct), which is how `{...base}` sees
                 * the base's copied fields. */
                Buf ak; b_init(&ak); c_lit(&ak, fn);
                Buf av; b_init(&av);
                if (ft && strcmp(ft, "const char *") == 0)
                    b_putf(&av, "mochi_str(%s->%s)", vals[i].code, fn);
                else if (ft && strcmp(ft, "mochi_val") == 0)
                    b_putf(&av, "%s->%s", vals[i].code, fn);
                else
                    b_putf(&av, "mochi_num((double)(%s->%s))", vals[i].code, fn);
                Buf aset; b_init(&aset);
                b_putf(&aset, "mochi_obj_adapter_set(%s, %s, %s);", obj, ak.s, av.s);
                e_preline(em, aset.s);
                free(aset.s); free(av.s); free(ak.s);
            }
            continue;
        }
        if (pr->key == NULL) continue;
        if (pr->value && (pr->value->kind == N_ARROW || pr->value->kind == N_FUNC)) {
                    /* method or accessor: lift to a static fn with a `this_` receiver so
                     * `this` binds. Flush first: the lifted fn must not capture this
                     * literal's pending field assignments. */
                    flush_pre(em);
                    if (pr->is_getter || pr->is_setter) {
                        /* accessor: never a data field. Register it so member READ goes
                         * to the getter and member WRITE to the setter. */
                        CmcType aret = CT_INT;
                        const char *afn = emit_objmethod_lift(em, pr->value, sn, &aret);
                        if (em->m_n < 64) {
                            em->m_shape[em->m_n]  = sn;
                            em->m_field[em->m_n]  = pr->key;
                            em->m_fn[em->m_n]     = afn;
                            em->m_node[em->m_n]   = pr->value;
                            em->m_nparams[em->m_n] = pr->value->nparams;
                            em->m_ret[em->m_n]    = aret;
                            em->m_guarded[em->m_n] = 0;
                            em->m_is_getter[em->m_n] = pr->is_getter;
                            em->m_is_setter[em->m_n] = pr->is_setter;
                            em->m_n++;
                        }
                        continue;
                    }
                    /* shorthand method: lift through emit_arrow so the CLOSURE CAPTURE machinery
                                 * (fv_walk / the per-literal upvalue struct) still runs — that is what
                                 * lets a method read an enclosing local. The arrow lifter binds no
                                 * `this`, so a plain method body that uses `this` stays unsupported
                                 * (documented gap); accessors go through emit_objmethod_lift instead. */
                                const char *save_msn = em->method_sn;
                                em->method_sn = sn;
                                EStr fe = emit_expr(em, pr->value);
                                em->method_sn = save_msn;
                                /* emit_arrow returns a box expression `mochi_fn_box_n(__shim_FN,
                                 * NULL, "FN")` — extract FN so call sites invoke the C function
                                 * directly rather than calling the box value. */
                                const char *feC = fe.code;
                                {
                                    const char *sh = strstr(fe.code, "__shim_");
                                    if (sh) {
                                        sh += 7;
                                        const char *q = strchr(sh, ',');
                                        if (q) {
                                            size_t fl = (size_t)(q - sh);
                                            char *fnn = (char *)malloc(fl + 1);
                                            memcpy(fnn, sh, fl); fnn[fl] = 0;
                                            feC = fnn;
                                        }
                                    }
                                }
            if (em->m_n < 64) {
                em->m_shape[em->m_n] = sn;
                em->m_field[em->m_n] = pr->key;
                em->m_fn[em->m_n] = feC;
                em->m_node[em->m_n] = pr->value;
                em->m_guarded[em->m_n] = 1; /* arrow lifted w/ has_X guards */
                em->m_is_method[em->m_n] = pr->value->is_method || pr->value->kind == N_FUNC;
                                em->m_nparams[em->m_n] = pr->value->nparams;
                                CmcType mrt = fn_return_type(pr->value);
                                em->m_ret[em->m_n] = mrt == CT_VOID ? CT_INT : mrt;
                em->m_n++;
            }
            /* write the method through the shape's dynamic setter: the field
             * is a mochi_val (never a static C type) and the getter returns it
             * verbatim, so obj[name](args) resolves to the boxed function. */
            ensure_dk_helpers(em, sn);
            Buf ak; b_init(&ak); c_lit(&ak, pr->key);
            Buf aset; b_init(&aset);
            b_putf(&aset, "%s_set(%s, %s, %s);", sn, obj, ak.s, fe.code);
            e_preline(em, aset.s);
            free(aset.s); free(ak.s);
            /* mirror into the object adapter: mochi_val_get routes struct
             * objects through the adapter module, so the boxed method must
             * live there too or `obj[name](...)` finds nothing callable. */
            Buf aak; b_init(&aak); c_lit(&aak, pr->key);
            Buf aab; b_init(&aab); co_box(&aab, fe);
            Buf aaset; b_init(&aaset);
            b_putf(&aaset, "mochi_obj_adapter_set(%s, %s, %s);", obj, aak.s, aab.s);
            e_preline(em, aaset.s);
            free(aaset.s); free(aab.s); free(aak.s);
            continue; /* no direct field assignment; calls are inlined */
        }
        Buf v; b_init(&v);
        const char *ft = cmc_struct_field_type(sn, pr->key);
        if (!ft) ft = "double";
        if (strcmp(ft, "mochi_val") == 0) co_box(&v, vals[i]);
        else if (strcmp(ft, "const char *") == 0) co_str(em, &v, vals[i]);
        else if (strcmp(ft, "int") == 0) co_int(&v, vals[i]);
        else if (strcmp(ft, "int64_t") == 0) { if (vals[i].type == CT_INT64) b_put(&v, vals[i].code); else b_putf(&v, "(int64_t)(%s)", vals[i].code); }
        else if (strcmp(ft, "double") == 0) co_num(em, &v, vals[i]);
        else if (strcmp(ft, "mochi_array *") == 0) b_putf(&v, "(%s)", vals[i].code);
        else b_put(&v, vals[i].code);
        Buf asg; b_init(&asg);
        b_putf(&asg, "%s->%s = %s;", obj, cmc_field_ident(pr->key), v.s);
        e_preline(em, asg.s);
        free(asg.s); free(v.s);
        Buf ak; b_init(&ak); c_lit(&ak, pr->key);
        Buf ab; b_init(&ab); co_box(&ab, vals[i]);
        Buf aset; b_init(&aset);
        b_putf(&aset, "mochi_obj_adapter_set(%s, %s, %s);", obj, ak.s, ab.s);
        e_preline(em, aset.s);
        free(aset.s); free(ab.s); free(ak.s);
    }
    free(vals);
    /* The field assignments are pre-lines: flush them HERE so they stay at
     * the literal's site (a returned literal must not leak its assignments
     * into the caller). */
    flush_pre(em);
    return estr(obj, CT_OBJ, 1, 1, sn);
}

EStr emit_template(Emit *em, CmcNode *n) {
    Buf code; b_init(&code);
    Buf lit; b_init(&lit);
    c_lit(&lit, n->quasis[0]->str);
    b_put(&code, lit.s);
    free(lit.s);
    for (int i = 0; i < n->nexprs; i++) {
        EStr e = emit_expr(em, n->exprs[i]);
        Buf s; b_init(&s); co_str(em, &s, e);
        Buf cur; b_init(&cur);
        b_putf(&cur, "mochi_concat(%s, %s)", code.s, s.s);
        free(code.s); code = cur;
        free(s.s);
        if (i + 1 < n->nquasis) {
            Buf q; b_init(&q); c_lit(&q, n->quasis[i + 1]->str);
            Buf cur2; b_init(&cur2);
            b_putf(&cur2, "mochi_concat(%s, %s)", code.s, q.s);
            free(code.s); code = cur2;
            free(q.s);
        }
    }
    return estr(code.s, CT_STR, 1, 1, NULL);
}

EStr emit_arrow(Emit *em, CmcNode *n);

/* ---------- closure capture ----------
 * A nested arrow that references a name declared in an enclosing function
 * (a param or a local, NOT a global) must capture it. We use snapshot
 * semantics: the value is copied into a heap env struct when the function
 * value is created, and the arrow reads/writes its own copy through env.
 * (JS captures by reference; snapshot is a documented approximation that
 * matches `let`-style iteration capture.) */
typedef struct { const char *name; CmcType type; const char *sn; } CmcFreeVar;
static void fv_walk(CmcNode *nd, CmcFreeVar *out, int *cnt);
static int fv_is_param(CmcNode *n, const char *name);
static int fv_is_declared(CmcNode *body, const char *name);

/* the shared cell for a by-reference captured name (NULL if snapshot) */
const char *ref_cell_for(Emit *em, const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < em->ref_n; i++)
        if (em->ref_name[i] && !strcmp(em->ref_name[i], name)) return em->ref_cell[i];
    return NULL;
}

/* does any closure in this body capture `name` from the enclosing scope? */
int body_captures_name(Emit *em, CmcNode *body, const char *name) {
    if (!body || !name) return 0;
    CmcNode *stack[512]; int sp = 0; stack[sp++] = body;
    while (sp) {
        CmcNode *cur = stack[--sp];
        if (!cur) continue;
        if (cur->kind == N_ARROW || cur->kind == N_FUNC) {
            CmcFreeVar fv[64]; int nfv = 0;
            fv_walk(cur->body, fv, &nfv);
            for (int i = 0; i < nfv; i++) {
                if (!fv[i].name || strcmp(fv[i].name, name) != 0) continue;
                if (fv_is_param(cur, name)) continue;
                if (fv_is_declared(cur->body, name)) continue;
                CmcSym *cs = cmc_env_lookup(&em->env, name);
                if (cs && cs->kind != SYM_FUNC && cs->kind != SYM_GLOBAL) return 1;
            }
            continue; /* the arrow's own body is a separate scope */
        }
        if (cur->lhs) stack[sp++] = cur->lhs;
        if (cur->rhs) stack[sp++] = cur->rhs;
        if (cur->obj) stack[sp++] = cur->obj;
        if (cur->prop) stack[sp++] = cur->prop;
        if (cur->cons) stack[sp++] = cur->cons;
        if (cur->alt) stack[sp++] = cur->alt;
        if (cur->third && cur->kind != N_UPDATE) stack[sp++] = cur->third;
        if (cur->init) stack[sp++] = cur->init;
        if (cur->test) stack[sp++] = cur->test;
        if (cur->update) stack[sp++] = cur->update;
        if (cur->stmt) stack[sp++] = cur->stmt;
        if (cur->body) stack[sp++] = cur->body;
        if (cur->left) stack[sp++] = cur->left;
        for (int i = 0; i < cur->nargs; i++) stack[sp++] = cur->args[i];
        for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i];
        for (int i = 0; i < cur->nelems; i++) stack[sp++] = cur->elems[i];
        for (int i = 0; i < cur->nprops; i++) if (cur->props[i].value) stack[sp++] = cur->props[i].value;
        for (int i = 0; i < cur->nexprs; i++) stack[sp++] = cur->exprs[i];
    }
    return 0;
}

int arrow_captures(Emit *em, CmcNode *arrow) {
    if (!arrow || (arrow->kind != N_ARROW && arrow->kind != N_FUNC)) return 0;
    CmcFreeVar fv[64]; int nfv = 0;
    fv_walk(arrow->body, fv, &nfv);
    for (int i = 0; i < nfv; i++) {
        if (fv_is_param(arrow, fv[i].name)) continue;
        if (fv_is_declared(arrow->body, fv[i].name)) continue;
        CmcSym *cs = cmc_env_lookup(&em->env, fv[i].name);
        if (cs && cs->kind != SYM_FUNC && cs->kind != SYM_GLOBAL) return 1;
    }
    return 0;
}

/* is `name` read as a free variable by any arrow/function nested in `body`? */
static int local_captured_by_nested(CmcNode *body, const char *name) {
    if (!body || !name) return 0;
    CmcNode *stack[512]; int sp = 0; stack[sp++] = body;
    while (sp) {
        CmcNode *cur = stack[--sp];
        if (!cur) continue;
        if (cur->kind == N_ARROW || cur->kind == N_FUNC) {
            CmcFreeVar fv[64]; int nfv = 0;
            fv_walk(cur->body, fv, &nfv);
            for (int i = 0; i < nfv; i++) {
                if (!fv[i].name || strcmp(fv[i].name, name)) continue;
                if (fv_is_param(cur, name)) continue;
                if (fv_is_declared(cur->body, name)) continue;
                return 1;
            }
            continue; /* a nested function is a separate scope; do not descend */
        }
        if (cur->lhs) stack[sp++] = cur->lhs;
        if (cur->rhs) stack[sp++] = cur->rhs;
        if (cur->obj) stack[sp++] = cur->obj;
        if (cur->prop) stack[sp++] = cur->prop;
        if (cur->cons) stack[sp++] = cur->cons;
        if (cur->alt) stack[sp++] = cur->alt;
        if (cur->third && cur->kind != N_UPDATE) stack[sp++] = cur->third;
        if (cur->init) stack[sp++] = cur->init;
        if (cur->test) stack[sp++] = cur->test;
        if (cur->update) stack[sp++] = cur->update;
        if (cur->stmt) stack[sp++] = cur->stmt;
        if (cur->body) stack[sp++] = cur->body;
        if (cur->left) stack[sp++] = cur->left;
        for (int i = 0; i < cur->nargs; i++) stack[sp++] = cur->args[i];
        for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i];
        for (int i = 0; i < cur->nelems; i++) stack[sp++] = cur->elems[i];
        for (int i = 0; i < cur->nprops; i++) if (cur->props[i].value) stack[sp++] = cur->props[i].value;
        for (int i = 0; i < cur->nexprs; i++) stack[sp++] = cur->exprs[i];
    }
    return 0;
}

/* Register a shared heap cell for every mutable local (`let`/`var`) that a
 * nested closure captures. JS closures capture the *binding*, not the value,
 * so the cell must be shared by every closure and by the enclosing function.
 * Runs before the body is emitted so both the `let` declaration and the
 * closure env structs see the cell. */
static void capture_ref_prepass(Emit *em, CmcNode *fn) {
    if (!fn || !fn->body) return;
    CmcNode *stack[512]; int sp = 0; stack[sp++] = fn->body;
    while (sp) {
        CmcNode *cur = stack[--sp];
        if (!cur) continue;
        if (cur->kind == N_ARROW || cur->kind == N_FUNC) continue; /* separate scope */
        if (cur->kind == N_VAR) {
            for (int i = 0; i < cur->nstmts; i++) {
                CmcNode *d = cur->stmts[i];
                if (!d || d->kind != N_ASSIGN || !d->lhs || d->lhs->kind != N_IDENT) continue;
                if (d->op == TK_CONST) continue;  /* const never rebinds */
                const char *name = d->lhs->name;
                if (!name || ref_cell_for(em, name) || em->ref_n >= 8) continue;
                if (local_captured_by_nested(fn->body, name)) {
                    char cell[64]; snprintf(cell, sizeof cell, "__cmc_rc_%s", name);
                    em->ref_name[em->ref_n] = cmc_arena_strndup(em->ctx->arena, name, strlen(name));
                    em->ref_cell[em->ref_n] = cmc_arena_strndup(em->ctx->arena, cell, strlen(cell));
                    em->ref_n++;
                }
            }
            continue;
        }
        if (cur->lhs) stack[sp++] = cur->lhs;
        if (cur->rhs) stack[sp++] = cur->rhs;
        if (cur->obj) stack[sp++] = cur->obj;
        if (cur->prop) stack[sp++] = cur->prop;
        if (cur->cons) stack[sp++] = cur->cons;
        if (cur->alt) stack[sp++] = cur->alt;
        if (cur->third && cur->kind != N_UPDATE) stack[sp++] = cur->third;
        if (cur->init) stack[sp++] = cur->init;
        if (cur->test) stack[sp++] = cur->test;
        if (cur->update) stack[sp++] = cur->update;
        if (cur->stmt) stack[sp++] = cur->stmt;
        if (cur->body) stack[sp++] = cur->body;
        if (cur->left) stack[sp++] = cur->left;
        for (int i = 0; i < cur->nargs; i++) stack[sp++] = cur->args[i];
        for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i];
        for (int i = 0; i < cur->nelems; i++) stack[sp++] = cur->elems[i];
        for (int i = 0; i < cur->nprops; i++) if (cur->props[i].value) stack[sp++] = cur->props[i].value;
        for (int i = 0; i < cur->nexprs; i++) stack[sp++] = cur->exprs[i];
    }
}

static int fv_has(CmcFreeVar *out, int cnt, const char *name) {
    for (int i = 0; i < cnt; i++)
        if (out[i].name && !strcmp(out[i].name, name)) return 1;
    return 0;
}
static void fv_walk(CmcNode *nd, CmcFreeVar *out, int *cnt) {
    if (!nd || *cnt >= 64) return;
    switch (nd->kind) {
        case N_IDENT:
            if (nd->name && !fv_has(out, *cnt, nd->name)) {
                out[*cnt].name = nd->name; out[*cnt].type = CT_UNKNOWN;
                out[*cnt].sn = NULL; (*cnt)++;
            }
            return;
        case N_MEMBER: fv_walk(nd->obj, out, cnt); if (!nd->computed) { } else fv_walk(nd->prop, out, cnt); return;
        case N_CALL: fv_walk(nd->obj, out, cnt); for (int i = 0; i < nd->nargs; i++) fv_walk(nd->args[i], out, cnt); return;
        case N_BIN: case N_ASSIGN: case N_NULLISH:
            fv_walk(nd->lhs, out, cnt); fv_walk(nd->rhs, out, cnt); return;
        case N_UNARY: case N_UPDATE: case N_THROW: fv_walk(nd->lhs, out, cnt); return;
        case N_COND: fv_walk(nd->lhs, out, cnt); fv_walk(nd->cons, out, cnt); fv_walk(nd->alt, out, cnt); fv_walk(nd->third, out, cnt); return;
        case N_ARR: for (int i = 0; i < nd->nelems; i++) fv_walk(nd->elems[i], out, cnt); return;
        case N_OBJ: for (int i = 0; i < nd->nprops; i++) { if (nd->props[i].value) fv_walk(nd->props[i].value, out, cnt); } return;
        case N_TEMPLATE: for (int i = 0; i < nd->nexprs; i++) fv_walk(nd->exprs[i], out, cnt); return;
        case N_SEQ: for (int i = 0; i < nd->nstmts; i++) fv_walk(nd->stmts[i], out, cnt); return;
        case N_RETURN: fv_walk(nd->lhs, out, cnt); return;
        case N_IF: fv_walk(nd->test, out, cnt); fv_walk(nd->cons, out, cnt); fv_walk(nd->alt, out, cnt); return;
        case N_WHILE: fv_walk(nd->test, out, cnt); fv_walk(nd->stmt, out, cnt); return;
        case N_FOR: fv_walk(nd->init, out, cnt); fv_walk(nd->test, out, cnt); fv_walk(nd->update, out, cnt); fv_walk(nd->stmt, out, cnt); return;
        case N_FOROF: case N_FORIN: fv_walk(nd->left, out, cnt); fv_walk(nd->obj, out, cnt); fv_walk(nd->stmt, out, cnt); return;
        case N_BLOCK: for (int i = 0; i < nd->nstmts; i++) fv_walk(nd->stmts[i], out, cnt); return;
        case N_SWITCH:
            fv_walk(nd->test, out, cnt);
            for (int i = 0; i < nd->ncases; i++) {
                if (nd->case_tests && nd->case_tests[i]) fv_walk(nd->case_tests[i], out, cnt);
                fv_walk(nd->cases[i], out, cnt);
            }
            return;
        case N_VAR: for (int i = 0; i < nd->nstmts; i++) fv_walk(nd->stmts[i], out, cnt); return;
        case N_EXPRSTMT: fv_walk(nd->lhs, out, cnt); return;
        case N_ARROW: case N_FUNC:
            /* descend: a nested closure's free vars that resolve to THIS
             * function's scope must be captured transitively. */
            fv_walk(nd->body, out, cnt); return;
        case N_CLASS: return; /* methods have their own this/scope */
        default: return;
    }
}
static int fv_is_param(CmcNode *n, const char *name) {
    for (int i = 0; i < n->nparams; i++) {
        const char *pn = n->params[i]->name;
        if (pn && !strcmp(pn, name)) return 1;
    }
    return 0;
}
static int fv_decl_scan(CmcNode *nd, const char *name) {
    if (!nd) return 0;
    if (nd->kind == N_ARROW || nd->kind == N_FUNC || nd->kind == N_CLASS) return 0;
    if (nd->kind == N_VAR) {
        for (int j = 0; j < nd->nstmts; j++) {
            CmcNode *d = nd->stmts[j];
            const char *vn = d ? d->name : NULL;
            if (!vn && d && d->lhs) vn = d->lhs->name;
            if (vn && !strcmp(vn, name)) return 1;
        }
    }
    if (nd->kind == N_BLOCK || nd->kind == N_SEQ || nd->kind == N_VAR)
        for (int i = 0; i < nd->nstmts; i++) if (fv_decl_scan(nd->stmts[i], name)) return 1;
    if (nd->kind == N_SWITCH)
        for (int i = 0; i < nd->ncases; i++) if (fv_decl_scan(nd->cases[i], name)) return 1;
    if (fv_decl_scan(nd->lhs, name) || fv_decl_scan(nd->rhs, name) ||
        fv_decl_scan(nd->obj, name) || fv_decl_scan(nd->prop, name) ||
        fv_decl_scan(nd->cons, name) || fv_decl_scan(nd->alt, name) ||
        fv_decl_scan(nd->kind == N_UPDATE ? NULL : nd->third, name) || fv_decl_scan(nd->init, name) ||
        fv_decl_scan(nd->test, name) || fv_decl_scan(nd->update, name) ||
        fv_decl_scan(nd->stmt, name) || fv_decl_scan(nd->body, name) ||
        fv_decl_scan(nd->left, name)) return 1;
    for (int i = 0; i < nd->nargs; i++) if (fv_decl_scan(nd->args[i], name)) return 1;
    for (int i = 0; i < nd->nelems; i++) if (fv_decl_scan(nd->elems[i], name)) return 1;
    for (int i = 0; i < nd->nprops; i++) if (fv_decl_scan(nd->props[i].value, name)) return 1;
    for (int i = 0; i < nd->nexprs; i++) if (fv_decl_scan(nd->exprs[i], name)) return 1;
    return 0;
}
static int fv_is_declared(CmcNode *body, const char *name) {
    return fv_decl_scan(body, name);
}
/* Does this function's OWN body read `arguments`? A nested closure gets its
 * own arguments object, so the walk stops at its boundary. */
static int fn_uses_arguments(CmcNode *n) {
    if (!n) return 0;
    CmcNode *body = (n->kind == N_ARROW || n->kind == N_FUNC) ? n->body : n;
    CmcNode *stack[512]; int sp = 0;
    if (body) stack[sp++] = body;
    while (sp) {
        CmcNode *nd = stack[--sp];
        if (!nd) continue;
        if (nd->kind == N_ARROW || nd->kind == N_FUNC) continue;  /* own arguments */
        if (nd->kind == N_IDENT && nd->name && !strcmp(nd->name, "arguments")) return 1;
        if (nd->lhs) stack[sp++] = nd->lhs;
        if (nd->rhs) stack[sp++] = nd->rhs;
        if (nd->obj) stack[sp++] = nd->obj;
        if (nd->prop) stack[sp++] = nd->prop;
        if (nd->cons) stack[sp++] = nd->cons;
        if (nd->alt) stack[sp++] = nd->alt;
        if (nd->init) stack[sp++] = nd->init;
        if (nd->test) stack[sp++] = nd->test;
        if (nd->update) stack[sp++] = nd->update;
        if (nd->stmt) stack[sp++] = nd->stmt;
        if (nd->body) stack[sp++] = nd->body;
        if (nd->left) stack[sp++] = nd->left;
        if (nd->kind != N_UPDATE && cmc_child(nd->third)) stack[sp++] = cmc_child(nd->third);
        for (int i = 0; i < nd->nargs; i++) stack[sp++] = nd->args[i];
        for (int i = 0; i < nd->nstmts; i++) stack[sp++] = nd->stmts[i];
        for (int i = 0; i < nd->nelems; i++) stack[sp++] = nd->elems[i];
        for (int i = 0; i < nd->nprops; i++) if (nd->props[i].value) stack[sp++] = nd->props[i].value;
        for (int i = 0; i < nd->nexprs; i++) stack[sp++] = nd->exprs[i];
    }
    return 0;
}
EStr emit_stored_fn_call(Emit *em, CmcNode *n, EStr o);
EStr emit_call(Emit *em, CmcNode *n);

/* a captured name read/written as an lvalue inside the arrow body */
static int capt_is_ref(Emit *em, const char *name) {
    if (!em->cur_up || em->cur_ncapt <= 0 || !name) return 0;
    for (int i = 0; i < em->cur_ncapt; i++)
        if (em->cur_capt[i] && !strcmp(em->cur_capt[i], name)) return em->cur_capt_ref[i];
    return 0;
}
static const char *capt_lvalue(Emit *em, const char *name) {
    if (!em->cur_up || em->cur_ncapt <= 0 || !name) return NULL;
    for (int i = 0; i < em->cur_ncapt; i++)
        if (em->cur_capt[i] && !strcmp(em->cur_capt[i], name)) return em->cur_up;
    return NULL;
}

EStr emit_arrow(Emit *em, CmcNode *n) {
    /* a shorthand method { m(){} }: bind `this` to the receiver via a typed cast
     * on the runtime slot, so `this.v` becomes a static struct field access. */
    const char *msn = em->method_sn;
    em->method_sn = NULL;
    /* the enclosing function's capture set: a name it captured must be read
     * through ITS env at this boxing site (nested closures). */
    const char *enc_up = em->cur_up;
    CmcNode *savefn = em->cur_fn;
    int save_top = em->top_level;
    em->top_level = 0;
    const char *enc_capt[64];
    CmcType enc_capt_type[64];
    int enc_capt_ref[64];
    for (int i = 0; i < em->cur_ncapt && i < 64; i++) {
        enc_capt[i] = em->cur_capt[i];
        enc_capt_type[i] = em->cur_capt_type[i];
        enc_capt_ref[i] = em->cur_capt_ref[i];
    }
    int enc_ncap = em->cur_ncapt;
    char fnbuf[64];
    snprintf(fnbuf, sizeof fnbuf, "__cmc_fn_%d", em->fnid++);
    const char *fnname = cmc_arena_strndup(em->ctx->arena, fnbuf, strlen(fnbuf));
    CmcSym oldself; memset(&oldself, 0, sizeof oldself);
    int had_self = 0;
    if (n->fname && n->fname[0]) {
        CmcSym *os = cmc_env_lookup(&em->env, n->fname);
        if (os) { oldself = *os; had_self = 1; }
        CmcSym *self = cmc_env_decl(&em->env, n->fname, fn_return_type(n), SYM_FUNC);
        self->cname = fnname;
        self->func_node = n;
    }
    int np = n->nparams ? n->nparams : 0;
    CmcType *pt = (CmcType *)malloc(sizeof(CmcType) * (np ? np : 1));
    int *prest = (int *)malloc(sizeof(int) * (np ? np : 1));
    /* resolve each param's name + whether it has a default */
    const char **pname = (const char **)malloc(sizeof(char *) * (np ? np : 1));
    CmcNode **pdef = (CmcNode **)malloc(sizeof(CmcNode *) * (np ? np : 1));
    for (int i = 0; i < np; i++) {
        prest[i] = n->params[i]->is_rest ? 1 : 0;
        if (n->params[i]->kind == N_IDENT) {
            pname[i] = n->params[i]->name; pdef[i] = NULL;
            pt[i] = infer_param_type_lite(em, n, pname[i]);
        } else if (n->params[i]->kind == N_ASSIGN && n->params[i]->lhs->kind == N_IDENT) {
            pname[i] = n->params[i]->lhs->name; pdef[i] = n->params[i]->rhs;
            pt[i] = cmc_type_of(em->ctx, &em->env, pdef[i]);
            if (pt[i] == CT_UNKNOWN || pt[i] == CT_VOID) pt[i] = CT_DOUBLE;
        } else {
            /* destructuring params on ARROWS are handled by the dedicated
             * function emitter only: this path cannot bind pattern leaves. */
            if (param_is_pattern(n->params[i]) && !em->dry)
                            fprintf(stderr, "cmochi:%d:%d: warning: arrow destructuring parameter "
                                            "is not supported (leaves bound to undefined)\n",
                                    n->params[i]->line, n->params[i]->col);
            pname[i] = "p"; pdef[i] = NULL; pt[i] = CT_DOUBLE;
        }
    }
    /* block-bodied arrows: infer the return type from their return statements
     * (fn_return_type knows that returning a function means CT_MOCHI_VAL) */
    /* an arrow that RETURNS a function (currying: `a => b => a+b`) has no static
     * return type - a numeric inference would truncate the returned boxed
     * function to a double and the outer call would lose the callee. */
    CmcType ret = n->is_expr_body && (n->body->kind == N_ARROW || n->body->kind == N_FUNC)
        ? CT_MOCHI_VAL
        : (n->is_expr_body ? cmc_type_of(em->ctx, &em->env, n->body) : fn_return_type(n));
    if (ret == CT_UNKNOWN || ret == CT_VOID) ret = CT_INT;

    /* closure capture: names used in the body that come from an enclosing
     * function scope (params/locals), not declared here, not global. */
    CmcFreeVar fv[64]; int nfv = 0;
    fv_walk(n->body, fv, &nfv);
    /* resolve each candidate's type from the CURRENT (enclosing) env */
    {
        CmcFreeVar cap[64]; int ncap = 0;
        for (int i = 0; i < nfv; i++) {
            if (fv_is_param(n, fv[i].name)) continue;
            if (fv_is_declared(n->body, fv[i].name)) continue;
            int dup = 0;
            for (int j = 0; j < ncap; j++) if (!strcmp(cap[j].name, fv[i].name)) { dup = 1; break; }
            if (dup) continue;
            CmcSym *cs = cmc_env_lookup(&em->env, fv[i].name);
            if (!cs || cs->kind == SYM_FUNC || cs->kind == SYM_GLOBAL) continue;
            cap[ncap].name = fv[i].name; cap[ncap].type = cs->type; cap[ncap].sn = cs->struct_name;
            ncap++;
        }
        nfv = ncap;
        for (int i = 0; i < ncap; i++) fv[i] = cap[i];
    }
    const char *upstruct = NULL;
    int capref[64];
    if (nfv > 0) {
        for (int i = 0; i < nfv; i++) capref[i] = 0;
        upstruct = (char *)0;
        Buf us; b_init(&us);
        b_putf(&us, "struct __up_%s {\n", fnname);
        for (int i = 0; i < nfv; i++) {
            CmcSym *cs = cmc_env_lookup(&em->env, fv[i].name);
            CmcType t = cs ? cs->type : CT_DOUBLE;
            const char *tn = cmc_type_name(t);
            if (t == CT_STR) tn = "const char *";
            if (t == CT_OBJ) { const char *sh = cs ? cs->struct_name : NULL;
                if (sh) { Buf tnb; b_init(&tnb); b_putf(&tnb, "struct %s *", sh); tn = cmc_arena_strndup(em->ctx->arena, tnb.s, tnb.len); free(tnb.s); } }
            /* by-reference capture: the field holds the shared cell pointer */
            if (ref_cell_for(em, fv[i].name)) {
                Buf pb; b_init(&pb);
                b_putf(&pb, "%s *", tn);
                tn = cmc_arena_strndup(em->ctx->arena, pb.s, pb.len);
                free(pb.s);
                capref[i] = 1;
            }
            b_putf(&us, "    %s %s;\n", tn, fv[i].name);
        }
        b_put(&us, "};\n");
        b_put(&em->fn_extra, us.s);
        free(us.s);
        upstruct = cmc_arena_strndup(em->ctx->arena, (char[]){0}, 0);
        /* store the struct name as a string */
        char un[64]; snprintf(un, sizeof un, "__up_%s", fnname);
        upstruct = cmc_arena_strndup(em->ctx->arena, un, strlen(un));
    }

    vol_pass(em, n->body);
    Buf save = em->out;
    Buf savepre = em->pre;
    Buf bodypre; b_init(&bodypre);
    Buf body; b_init(&body);
    em->out = body;
    em->pre = bodypre;
    cmc_env_push(&em->env, em->ctx->arena);
        capture_ref_prepass(em, n);   /* register shared cells for closure-captured let/var */
        const char *m_this_name = NULL;
        if (msn) {
            /* method receiver: `this` is the runtime slot cast to the receiver's
             * struct, so `this.v` reads/writes the struct field directly (a
             * dynamic mochi_val_set on a struct is a no-op and would silently
             * drop `this.v = x`). */
            Buf tb; b_init(&tb);
            b_putf(&tb, "((struct %s *)mochi_this().p)", msn);
            m_this_name = cmc_arena_strndup(em->ctx->arena, tb.s, tb.len);
            free(tb.s);
            CmcSym *ts = cmc_env_decl(&em->env, "this", CT_OBJ, SYM_PARAM);
            ts->cname = (const char *)m_this_name;
            ts->struct_name = msn;
        }
        const char *save_this2 = em->this_name;
        if (m_this_name) em->this_name = m_this_name;
        /* signature: bool has_X, <type> X for EVERY param (nullish guard). */
    Buf sig; b_init(&sig);
    b_putf(&sig, "static %s %s(", cmc_type_name(ret), fnname);
    for (int i = 0; i < np; i++) {
        char hasbuf[64];
        snprintf(hasbuf, sizeof hasbuf, "has_%s", pname[i]);
        const char *hasname = cmc_arena_strndup(em->ctx->arena, hasbuf, strlen(hasbuf));
        if (i) b_put(&sig, ", ");
        if (prest[i]) {
            /* rest param: a real mochi_array* — args[]/args.length resolve like an array */
            b_putf(&sig, "mochi_array *%s", pname[i]);
            cmc_env_decl(&em->env, pname[i], CT_ARR, SYM_PARAM);
            continue;
        }
        b_putf(&sig, "int %s, %s %s", hasname, cmc_type_name(pt[i]), pname[i]);
        CmcSym *ps = cmc_env_decl(&em->env, pname[i], pt[i], SYM_PARAM);
        ps->has_name = hasname;
        ps->func_node = n;
        CmcSym *hs = cmc_env_decl(&em->env, hasname, CT_BOOL, SYM_PARAM);
        hs->has_name = hasname;
    }
    for (int i = 0; i < nfv; i++) {
        CmcSym *cs = cmc_env_decl(&em->env, fv[i].name, fv[i].type, SYM_LOCAL);
        cs->cname = fv[i].name;
        cs->struct_name = fv[i].sn;
    }
    if (nfv > 0) { if (np > 0) b_put(&sig, ", "); b_put(&sig, "void *__env"); }
    int uses_args = fn_uses_arguments(n);
    if (uses_args) { if (np > 0 || nfv > 0) b_put(&sig, ", "); b_put(&sig, "int __cmc_argc, mochi_val *__cmc_argv"); }
    b_put(&sig, ") {");
    b_putn(&em->fn_fwd, sig.s, sig.len > 0 ? sig.len - 1 : 0); b_put(&em->fn_fwd, ";\n");
    /* set the current function's capture set for emit_ident to rewrite */
    em->cur_up = upstruct; em->cur_ncapt = nfv; em->cur_fn = n;
    for (int i = 0; i < nfv; i++) { em->cur_capt[i] = fv[i].name; em->cur_capt_type[i] = fv[i].type; }
    if (upstruct) for (int i = 0; i < nfv; i++) em->cur_capt_ref[i] = capref[i];
    e_line(em, sig.s);
    free(sig.s);
    em->indent++;
    if (uses_args) {
        /* the `arguments` object: a live array of this call's positional args */
        e_linef(em, "mochi_val __cmc_arguments = mochi_argv_box(__cmc_argc, __cmc_argv);");
        CmcSym *asym = cmc_env_decl(&em->env, "arguments", CT_MOCHI_VAL, SYM_LOCAL);
        asym->cname = "__cmc_arguments";
    }
    /* default-value resets: if (!has_X) X = default; */
    for (int i = 0; i < np; i++) {
        if (!pdef[i] || prest[i]) continue;
        Buf dv; b_init(&dv);
        EStr de = emit_expr(em, pdef[i]);
        if (pt[i] == CT_STR) co_str(em, &dv, de);
        else if (cmc_is_numeric(pt[i])) co_num(em, &dv, de);
        else b_put(&dv, de.code);
        e_linef(em, "if (!has_%s) %s = %s;", pname[i], pname[i], dv.s);
        free(dv.s);
    }
    if (n->is_expr_body) {
            EStr e = emit_expr(em, n->body);
            if (e.type == CT_VOID) {
                /* concise body is a void-returning call (e.g. `x => arr.push(x)`):
                 * `return <void>` is a C error, so run it for effect + return the
                 * JS-shaped default (usually the arrow's result is unused). */
                flush_pre(em);
                e_linef(em, "%s;", e.code);
                e_linef(em, "return %s;", ret == CT_STR ? "NULL"
                                        : (ret == CT_MOCHI_VAL) ? "mochi_null()" : "0");
            } else {
            Buf r; b_init(&r);
            if (ret == CT_STR) co_str(em, &r, e);
            else if (ret == CT_MOCHI_VAL && e.type != CT_ARR && e.type != CT_OBJ) co_box(&r, e);
            else if (cmc_is_numeric(ret)) co_num(em, &r, e);
            else b_put(&r, e.code);
            flush_pre(em);
            e_linef(em, "return %s;", r.s);
            free(r.s);
            }
        } else {
        emit_stmt(em, n->body);
    }
    em->this_name = save_this2;
    em->indent--;
    e_line(em, "}");
    em->top_level = save_top;
    cmc_env_pop(&em->env);
    if (n->fname && n->fname[0]) {
        CmcSym *rs = had_self
            ? cmc_env_decl(&em->env, n->fname, oldself.type, oldself.kind)
            : cmc_env_decl(&em->env, n->fname, CT_MOCHI_VAL, SYM_LOCAL);
        if (had_self) *rs = oldself;
        else { rs->cname = n->fname; rs->func_node = NULL; }
    }
    em->cur_up = enc_up; em->cur_ncapt = enc_ncap; em->cur_fn = savefn;
    for (int i = 0; i < enc_ncap && i < 64; i++) {
        em->cur_capt[i] = enc_capt[i];
        em->cur_capt_type[i] = enc_capt_type[i];
        em->cur_capt_ref[i] = enc_capt_ref[i];
    }
    /* re-read em->out: a realloc during emission left body.s stale */
    flush_pre(em);
    body = em->out;
    bodypre = em->pre;
    em->out = save;
    em->pre = savepre;
    free(bodypre.s);
    if (!em->fn_extra.s) b_init(&em->fn_extra);
    b_put(&em->fn_extra, body.s);
    b_put(&em->fn_extra, "\n");
    free(body.s);
    /* first-class shim for this arrow (nullish-guarded signature) */
    {
        Buf sh; b_init(&sh);
        b_putf(&sh, "static %s %s(", cmc_type_name(ret), fnname);
        for (int i = 0; i < np; i++) {
            if (i) b_put(&sh, ", ");
            if (prest[i]) b_putf(&sh, "mochi_array *%s", pname[i]);
            else b_putf(&sh, "int has_%s, %s %s", pname[i], cmc_type_name(pt[i]), pname[i]);
        }
        if (nfv > 0) { if (np > 0) b_put(&sh, ", "); b_put(&sh, "void *__env"); }
        b_put(&sh, ");\n");
        b_putf(&sh, "static mochi_val __shim_%s(int argc, mochi_val *argv, void *env) {\n", fnname);
        b_put(&sh, "    (void)argc; (void)env;\n");
        b_put(&sh, "    ");
        b_putf(&sh, "%s __r = %s(", cmc_type_name(ret), fnname);
        for (int i = 0; i < np; i++) {
            if (i) b_put(&sh, ", ");
            if (prest[i]) {
                b_putf(&sh, "(mochi_array_from_argv(argv, %d, argc))", i);
            } else if (pt[i] == CT_STR) {
                b_putf(&sh, "(argc > %d ? 1 : 0), (argc > %d ? mochi_str_or_empty(argv[%d]) : \"undefined\")", i, i, i);
            } else if (pt[i] == CT_ARR) {
                b_putf(&sh, "(argc > %d ? 1 : 0), (argc > %d ? mochi_arr_or_empty(argv[%d]) : NULL)", i, i, i);
            } else if (pt[i] == CT_OBJ) {
                b_putf(&sh, "(argc > %d ? 1 : 0), (argc > %d && argv[%d].p ? (struct %s *)argv[%d].p : NULL)",
                       i, i, i, pname[i] ? pname[i] : "CmcStruct_1", i);
            } else if (pt[i] == CT_MOCHI_VAL) {
                b_putf(&sh, "(argc > %d ? 1 : 0), (argc > %d ? argv[%d] : mochi_undef())", i, i, i);
            } else if (pt[i] == CT_BOOL) {
                b_putf(&sh, "(argc > %d ? 1 : 0), (argc > %d ? mochi_val_bool(argv[%d]) : 0)", i, i, i);
            } else {
                b_putf(&sh, "(argc > %d ? 1 : 0), (argc > %d ? mochi_val_num(argv[%d]) : 0)", i, i, i);
            }
        }
        if (nfv > 0) { if (np > 0) b_put(&sh, ", "); b_put(&sh, "env"); }
        if (uses_args) { if (np > 0 || nfv > 0) b_put(&sh, ", "); b_put(&sh, "argc, argv"); }
        b_put(&sh, ");\n");
        b_put(&sh, "    ");
        if (ret == CT_STR) b_put(&sh, "return mochi_str(__r);\n");
        else if (ret == CT_BOOL) b_put(&sh, "return mochi_bool(__r);\n");
        else if (ret == CT_ARR) b_put(&sh, "return mochi_arr_box(__r);\n");
        else if (ret == CT_OBJ) b_put(&sh, "return mochi_obj_box(__r);\n");
        else if (ret == CT_MOCHI_VAL) b_put(&sh, "return __r;\n");
        else b_put(&sh, "return mochi_num((double)__r);\n");
        b_put(&sh, "}\n");
        b_put(&em->fn_extra, sh.s);
        free(sh.s);
    }
    free(pt); free(pname); free(pdef);
    char boxbuf[96];
    if (nfv > 0) {
        /* allocate the env struct and snapshot the captured locals now */
        const char *up = tmp_name(em, "up");
        Buf mk; b_init(&mk);
        b_putf(&mk, "struct %s *%s = (struct %s *)CMC_ALLOC(sizeof(struct %s));", upstruct, up, upstruct, upstruct);
        /* emitted straight into the enclosing body: em->out is already restored */
        e_line(em, mk.s); free(mk.s);
        for (int i = 0; i < nfv; i++) {
            Buf st; b_init(&st);
            /* the captured name is in scope at the boxing site (enclosing fn) —
             * unless THIS arrow captured it too, in which case read it from
             * our own env (nested closure). */
            const char *src = fv[i].name;
            char nb2[128];
            for (int j = 0; j < enc_ncap; j++) {
                if (enc_capt[j] && !strcmp(enc_capt[j], fv[i].name) && enc_up) {
                    snprintf(nb2, sizeof nb2, "((struct %s *)__env)->%s", enc_up, fv[i].name);
                    src = cmc_arena_strndup(em->ctx->arena, nb2, strlen(nb2));
                    break;
                }
            }
            if (capref[i]) {
                const char *rc = ref_cell_for(em, fv[i].name);
                Buf pp; b_init(&pp);
                b_putf(&pp, "%s->%s = %s;", up, fv[i].name, rc);
                e_line(em, pp.s); free(pp.s);
                continue;
            }
            b_putf(&st, "%s->%s = %s;", up, fv[i].name, src);
            e_line(em, st.s); free(st.s);
        }
        snprintf(boxbuf, sizeof boxbuf, "mochi_fn_box_n(__shim_%s, %s, \"%s\")", fnname, up, fnname);
    } else {
        snprintf(boxbuf, sizeof boxbuf, "mochi_fn_box_n(__shim_%s, NULL, \"%s\")", fnname, fnname);
    }
    const char *box = cmc_arena_strndup(em->ctx->arena, boxbuf, strlen(boxbuf));
    return estr(box, CT_MOCHI_VAL, 0, 0, NULL);
}

/* nullish-ness guard for a call argument: writes a C int expression that is
 * 1 when the argument is definitely non-nullish, 0 when null/undefined. */

void arg_has(Emit *em, CmcNode *arg, Buf *out)
{
    if (!arg) { b_put(out, "0"); return; }
    switch (arg->kind) {
        case N_NULL: case N_UNDEF: b_put(out, "0"); return;
        case N_IDENT: {
            CmcSym *s = cmc_env_lookup(&em->env, arg->name);
            b_put(out, (s && s->has_name && s->kind == SYM_PARAM && s->func_node == em->cur_fn)
                       ? s->has_name : "1");
            return;
        }
        case N_MEMBER:
            if (arg->optional && arg->obj) {
                EStr o = emit_expr(em, arg->obj);
                b_putf(out, "(%s != NULL)", o.code);
                return;
            }
            b_put(out, "1"); return;
        default: b_put(out, "1"); return;
    }
}

/* Higher-order array methods (map/filter/reduce/forEach) with an inline arrow.
   The callback is not a C function pointer — the arrow body is INLINED into a
   C loop, so no closure/indirect-call machinery is needed. Only simple arrows
   with a single numeric (or two for reduce) ident parameter are supported;
   anything else degrades to a no-op `0` so the generated C still compiles. */

static int arr_elem_member_use(CmcNode *nd, const char *p1, const char *p2) {
    if (!nd) return 0;
    if (nd->kind == N_MEMBER && nd->obj && nd->obj->kind == N_IDENT && nd->obj->name &&
        ((p1 && !strcmp(nd->obj->name, p1)) || (p2 && !strcmp(nd->obj->name, p2))))
        return 1;
    if (arr_elem_member_use(nd->lhs, p1, p2) || arr_elem_member_use(nd->rhs, p1, p2) ||
        arr_elem_member_use(nd->obj, p1, p2) || arr_elem_member_use(nd->prop, p1, p2) ||
        arr_elem_member_use(nd->cons, p1, p2) || arr_elem_member_use(nd->alt, p1, p2) ||
        arr_elem_member_use(nd->kind == N_UPDATE ? NULL : nd->third, p1, p2) || arr_elem_member_use(nd->init, p1, p2) ||
        arr_elem_member_use(nd->test, p1, p2) || arr_elem_member_use(nd->update, p1, p2) ||
        arr_elem_member_use(nd->stmt, p1, p2) || arr_elem_member_use(nd->body, p1, p2) ||
        arr_elem_member_use(nd->left, p1, p2)) return 1;
    for (int i = 0; i < nd->nargs; i++) if (arr_elem_member_use(nd->args[i], p1, p2)) return 1;
    for (int i = 0; i < nd->nstmts; i++) if (arr_elem_member_use(nd->stmts[i], p1, p2)) return 1;
    for (int i = 0; i < nd->nelems; i++) if (arr_elem_member_use(nd->elems[i], p1, p2)) return 1;
    for (int i = 0; i < nd->nprops; i++) if (arr_elem_member_use(nd->props[i].value, p1, p2)) return 1;
    for (int i = 0; i < nd->nexprs; i++) if (arr_elem_member_use(nd->exprs[i], p1, p2)) return 1;
    for (int i = 0; i < nd->ncases; i++) {
        if (arr_elem_member_use(nd->case_tests ? nd->case_tests[i] : NULL, p1, p2)) return 1;
        if (arr_elem_member_use(nd->cases[i], p1, p2)) return 1;
    }
    return 0;
}

EStr emit_arr_higher(Emit *em, CmcNode *n, const char *prop, EStr o) {
    if (n->nargs < 1 || n->args[0]->kind != N_ARROW) return estr("0", CT_INT, 0, 0, NULL);
    CmcNode *fn = n->args[0];
    int np = fn->nparams ? fn->nparams : 0;
    if (np < 1 || fn->params[0]->kind != N_IDENT) return estr("0", CT_INT, 0, 0, NULL);
    const char *pname = fn->params[0]->name;
    const char *pname2 = (np > 1 && fn->params[1]->kind == N_IDENT) ? fn->params[1]->name : NULL;
    /* for reduce the params are (acc, elem, index) — bind the third param as
     * the loop index, otherwise references to it fall back to
     * cmochi_undefined("i") and the arithmetic turns into mochi_dyn_* ops */
    const char *pname3 = (np > 2 && fn->params[2]->kind == N_IDENT) ? fn->params[2]->name : NULL;
    if (strcmp(prop, "reduce") == 0 && !pname2) return estr("0", CT_INT, 0, 0, NULL);

    /* the callback's first element comes from the receiver array, not from a
     * numeric default: string/object arrays must keep their element type. */
    CmcType et = CT_DOUBLE;
    CmcNode *arrn = (n->obj && n->obj->kind == N_MEMBER) ? n->obj->obj : NULL;
    if (arrn && arrn->kind == N_ARR && arrn->nelems > 0)
        et = cmc_type_of(em->ctx, &em->env, arrn->elems[0]);
        else if (arrn && arrn->kind == N_IDENT) {
        const char *capn = capt_lvalue(em, arrn->name);
        if (capn && arrn->name) {
            for (int ci = 0; ci < em->cur_ncapt; ci++)
                if (em->cur_capt[ci] && !strcmp(em->cur_capt[ci], arrn->name))
                    et = em->cur_capt_type[ci];
        }
        CmcSym *as = cmc_env_lookup(&em->env, arrn->name);
        if (getenv("CMC_DEBUG_ARR")) {
            fprintf(stderr, "arrh: objkind=%d arrn=%p name=%s capn=%s capt_n=%d et_before=%d as=%p as_elem=%d as_type=%d o_code=%s\n",
                    n->obj ? n->obj->kind : -1, (void*)arrn, arrn->name ? arrn->name : "?", capn ? capn : "?", em->cur_ncapt, et, (void*)as, as ? as->elem_type : -1, as ? as->type : -1, o.code ? o.code : "?");
        }

        if (as && as->elem_type != CT_UNKNOWN) et = as->elem_type;
        else if (as && as->type == CT_MOCHI_VAL) et = CT_MOCHI_VAL;
    }
    if (cmc_is_val_code(o.code) || et == CT_OBJ ||
            arr_elem_member_use(n->args[0]->body, pname, pname2)) et = CT_MOCHI_VAL;
        /* String.split().filter(...) / .map(...): the receiver is a temporary whose
         * element type (always string) leaves no symbol to look up, and the numeric
         * default would coerce every element to 0. The receiver may be the .split()
         * CALL itself (N_CALL) or a member wrapping it. */
        if (et == CT_DOUBLE && n->obj) {
            /* `"a,b".split(",").filter(...)`: n->obj = the .filter member, whose
             * receiver is the .split() CALL, whose callee is the .split member. */
            CmcNode *memb = n->obj;
            if (memb && memb->kind == N_MEMBER) memb = memb->obj;
            if (memb && memb->kind == N_CALL) memb = memb->obj;
            if (memb && memb->kind == N_MEMBER && !memb->computed &&
                memb->prop && memb->prop->kind == N_IDENT && !strcmp(memb->prop->name, "split"))
                et = CT_STR;
        }
    if (et == CT_UNKNOWN || et == CT_VOID || et == CT_NULL || et == CT_UNDEF) et = CT_DOUBLE;
    Buf elem_init; b_init(&elem_init);
    b_put(&elem_init, "%s    ");
    if (et == CT_STR)
        b_put(&elem_init, "const char *%s = mochi_str_or_empty((%s)->items[%s]);\n");
    else if (et == CT_MOCHI_VAL)
        b_put(&elem_init, "mochi_val %s = (%s)->items[%s];\n");
    else if (et == CT_INT)
        /* the C type MUST match the symbol type: the printer picks %d/%lld/%g
         * from the symbol type, and printf with a mismatched vararg type is
         * undefined behaviour (a double read as int prints garbage/0). */
        b_put(&elem_init, "int %s = (int)mochi_val_num((%s)->items[%s]);\n");
    else if (et == CT_INT64)
        b_put(&elem_init, "int64_t %s = (int64_t)mochi_val_num((%s)->items[%s]);\n");
    else if (et == CT_BOOL)
        b_put(&elem_init, "int %s = mochi_val_bool((%s)->items[%s]);\n");
    else
        b_put(&elem_init, "double %s = mochi_val_num((%s)->items[%s]);\n");

    char li[32]; snprintf(li, sizeof li, "__i%d", em->tmp); em->tmp++;
    char ind[64]; int ni = em->indent < 0 ? 0 : em->indent; if (ni > 63) ni = 63; for (int i = 0; i < ni; i++) ind[i] = ' '; ind[ni] = 0;
    Buf idxdecl; b_init(&idxdecl);
    if (pname2 && strcmp(prop, "reduce") != 0)
        b_putf(&idxdecl, "%sint %s = (int)%s;\n", ind, pname2, li);
    /* for reduce, the index param is params[2] (pname3) */
    if (pname3 && strcmp(prop, "reduce") == 0)
        b_putf(&idxdecl, "%sint %s = (int)%s;\n", ind, pname3, li);
    Buf out_loop; b_init(&out_loop);
    const char *result_name = NULL;
    int result_is_bool = 0;
    int result_is_mochi = 0;

    CmcType at = CT_DOUBLE;
        Buf initv; b_init(&initv); b_put(&initv, "0");
        int reduce_no_init = (strcmp(prop, "reduce") == 0 && n->nargs == 1);
        if (strcmp(prop, "reduce") == 0 && n->nargs > 1) {
            at = cmc_type_of(em->ctx, &em->env, n->args[1]);
            if (at == CT_UNKNOWN || at == CT_VOID || at == CT_NULL || at == CT_UNDEF) at = CT_MOCHI_VAL;
            EStr ie = emit_expr(em, n->args[1]);
            Buf nb; b_init(&nb);
            if (at == CT_ARR) b_putf(&nb, "mochi_arr_box((%s))", ie.code);
            else if (at == CT_STR) b_putf(&nb, "mochi_str(%s)", ie.code);
            else if (at == CT_OBJ) b_putf(&nb, "mochi_obj_box((%s))", ie.code);
            else b_put(&nb, ie.code);
            free(initv.s); initv = nb;
        } else if (reduce_no_init) {
            /* JS reduce without a seed uses element[0] AS the accumulator and
             * iterates from index 1 — the accumulator type is the ELEMENT type,
             * so a mixed array keeps tagged values (`a + b` can then concat
             * 1 + "two" = "1two" instead of silently summing only the numbers). */
            at = et;
            Buf nb; b_init(&nb);
            if (at == CT_STR || at == CT_MOCHI_VAL) {
                at = CT_MOCHI_VAL;
                b_putf(&nb, "(%s)->items[0]", o.code);
            } else {
                at = CT_DOUBLE;
                b_putf(&nb, "mochi_val_num((%s)->items[0])", o.code);
            }
            free(initv.s); initv = nb;
        }
    int acc_is_val = (at == CT_ARR || at == CT_OBJ || at == CT_STR || at == CT_MOCHI_VAL);

    cmc_env_push(&em->env, em->ctx->arena);
    cmc_env_decl(&em->env, pname, strcmp(prop, "reduce") == 0 ? (acc_is_val ? CT_MOCHI_VAL : at) : et, SYM_LOCAL);
    if (pname2) cmc_env_decl(&em->env, pname2,
                             (strcmp(prop, "reduce") == 0) ? et : CT_INT, SYM_LOCAL);
    if (pname3) cmc_env_decl(&em->env, pname3, CT_INT, SYM_LOCAL);

    CmcNode *body_node = fn->body;
    if (body_node && body_node->kind == N_BLOCK && body_node->nstmts == 1)
        body_node = body_node->stmts[0];
    if (body_node && body_node->kind == N_EXPRSTMT && body_node->lhs) body_node = body_node->lhs;
    if (body_node && body_node->kind == N_RETURN && body_node->lhs) body_node = body_node->lhs;

    if (strcmp(prop, "forEach") == 0) {
        b_putf(&out_loop, "%sfor (size_t %s = 0; %s < (%s)->len; %s++) {\n", ind, li, li, o.code, li);
        b_putf(&out_loop, elem_init.s, ind, pname, o.code, li);
        b_put(&out_loop, idxdecl.s);
        Buf bodys; b_init(&bodys);
        if (body_node) {
            Buf saved = em->out; Buf savedpre = em->pre;
            Buf scopepre; b_init(&scopepre);
            em->out = bodys; em->pre = scopepre;
            EStr be = emit_expr(em, body_node);
            flush_pre(em);
            bodys = em->out;
            scopepre = em->pre;
            em->out = saved; em->pre = savedpre;
            free(scopepre.s);
            if (be.type != CT_VOID && be.type != CT_UNDEF) b_putf(&bodys, "%s    (void)(%s);\n", ind, be.code);
        }
        b_put(&out_loop, bodys.s);
        b_putf(&out_loop, "%s}\n", ind);
        free(bodys.s);
    } else if (strcmp(prop, "some") == 0 || strcmp(prop, "every") == 0 || strcmp(prop, "find") == 0 || strcmp(prop, "findIndex") == 0) {
            char res[32]; snprintf(res, sizeof res, "__r%d", em->tmp); em->tmp++;
                /* find returns an ELEMENT (or undefined), not a bool: bind the
                 * accumulator to the element type. A mixed array yields a mochi_val
                 * (undefined sentinel), a string array a const char* (NULL). */
                if (strcmp(prop, "find") == 0 && (et == CT_MOCHI_VAL || et == CT_STR)) {
                    if (et == CT_STR)
                        b_putf(&out_loop, "%sconst char *%s = NULL;\n", ind, res);
                    else
                        b_putf(&out_loop, "%smochi_val %s = mochi_undef();\n", ind, res);
                } else {
                                    const char *res_init =
                                        (strcmp(prop, "every") == 0) ? "1" :
                                        (strcmp(prop, "findIndex") == 0) ? "-1" : "0";  /* not-found sentinels */
                                    b_putf(&out_loop, "%sdouble %s = %s;\n", ind, res, res_init);
                                }
        b_putf(&out_loop, "%sfor (size_t %s = 0; %s < (%s)->len; %s++) {\n", ind, li, li, o.code, li);
        b_putf(&out_loop, elem_init.s, ind, pname, o.code, li);
        b_put(&out_loop, idxdecl.s);
        Buf bodyc; b_init(&bodyc);
        const char *bodyexpr = "0";
        if (body_node) {
            Buf saved = em->out; Buf savedpre = em->pre;
            Buf scopepre; b_init(&scopepre);
            em->out = bodyc; em->pre = scopepre;
            EStr be = emit_expr(em, body_node);
            flush_pre(em);
            bodyc = em->out;
            scopepre = em->pre;
            em->out = saved; em->pre = savedpre;
            free(scopepre.s);
            bodyexpr = be.code ? be.code : "0";
            Buf pred; b_init(&pred);
            EStr pe; pe.code = (char *)bodyexpr; pe.type = be.type; pe.escapes = 0; pe.ptr = 0; pe.struct_name = NULL;
            co_bool(em, &pred, pe);
            const char *pex = pred.s;
            if (strcmp(prop, "some") == 0)
                b_putf(&bodyc, "%s    if (%s) { %s = 1; break; }\n", ind, pex, res);
            else if (strcmp(prop, "every") == 0)
                b_putf(&bodyc, "%s    if (!(%s)) { %s = 0; break; }\n", ind, pex, res);
            else if (strcmp(prop, "find") == 0)
                            b_putf(&bodyc, "%s    if (%s) { %s = %s; break; }\n", ind, pex, res, pname);
                        else  /* findIndex returns the position, not the element */
                            b_putf(&bodyc, "%s    if (%s) { %s = (double)%s; break; }\n", ind, pex, res, li);
            free(pred.s);
        }
        b_put(&out_loop, bodyc.s);
        b_putf(&out_loop, "%s}\n", ind);
        free(bodyc.s);
        result_name = cmc_arena_strndup(em->ctx->arena, res, strlen(res));
                if (strcmp(prop, "some") == 0 || strcmp(prop, "every") == 0) result_is_bool = 1;
                else if (strcmp(prop, "find") == 0 && (et == CT_MOCHI_VAL || et == CT_STR))
                    result_is_mochi = 1;   /* the found element is a tagged value */
    } else {
        char outv[32]; snprintf(outv, sizeof outv, "__out%d", em->tmp);
                char acc[32];  snprintf(acc,  sizeof acc,  "__acc%d", em->tmp);
                if (strcmp(prop, "map") == 0 || strcmp(prop, "filter") == 0 ||
                    strcmp(prop, "flatMap") == 0) {
            b_putf(&out_loop, "%smochi_array *%s = mochi_array_new();\n", ind, outv);
            b_putf(&out_loop, "%sfor (size_t %s = 0; %s < (%s)->len; %s++) {\n", ind, li, li, o.code, li);
            b_putf(&out_loop, elem_init.s, ind, pname, o.code, li);
        b_put(&out_loop, idxdecl.s);
        } else {
            if (acc_is_val)
                b_putf(&out_loop, "%smochi_val %s = %s;\n", ind, acc, initv.s);
            else
                b_putf(&out_loop, "%s%s %s = %s;\n", ind, cmc_type_name(at), acc, initv.s);
            /* a no-seed reduce seeded from element[0] must iterate from index 1 */
            const char *loop_start = reduce_no_init ? "1" : "0";
                        b_putf(&out_loop, "%sfor (size_t %s = %s; %s < (%s)->len; %s++) {\n",
                               ind, li, loop_start, li, o.code, li);
                        if (acc_is_val)
                            b_putf(&out_loop, "%s    mochi_val %s = %s;\n", ind, pname, acc);
                        else
                            b_putf(&out_loop, "%s    %s %s = %s;\n", ind, cmc_type_name(at), pname, acc);
            b_putf(&out_loop, elem_init.s, ind, pname2, o.code, li);
        b_put(&out_loop, idxdecl.s);
        }
        Buf bodyc; b_init(&bodyc);
        CmcType btype = CT_UNKNOWN;
        const char *bodyexpr = "0";
        const char *bstruct = NULL;
        if (body_node) {
            Buf saved = em->out; Buf savedpre = em->pre;
            Buf scopepre; b_init(&scopepre);
            em->out = bodyc; em->pre = scopepre;
            EStr be = emit_expr(em, body_node);
            flush_pre(em);
            bodyc = em->out;
            scopepre = em->pre;
            em->out = saved; em->pre = savedpre;
            free(scopepre.s);
            bodyexpr = be.code ? be.code : "0";
            btype = be.type;
            bstruct = be.struct_name;
        }
        if (strcmp(prop, "map") == 0) {
            if (btype == CT_STR)
                b_putf(&bodyc, "%s    mochi_array_push(%s, mochi_str((%s)));\n", ind, outv, bodyexpr);
            else if (btype == CT_OBJ && bstruct)
                b_putf(&bodyc, "%s    mochi_array_push(%s, mochi_obj_box((%s)));\n", ind, outv, bodyexpr);
            else if (btype == CT_ARR)
                b_putf(&bodyc, "%s    mochi_array_push(%s, mochi_arr_box((%s)));\n", ind, outv, bodyexpr);
            else if (btype == CT_MOCHI_VAL || cmc_is_val_code(bodyexpr))
                b_putf(&bodyc, "%s    mochi_array_push(%s, %s);\n", ind, outv, bodyexpr);
            else
                b_putf(&bodyc, "%s    mochi_array_push(%s, mochi_num((double)(%s)));\n", ind, outv, bodyexpr);
        } else if (strcmp(prop, "flatMap") == 0) {
            /* JS flatMap: each callback result that is an array is spliced in
             * one level (not wrapped as a single element like `map`). */
            if (btype == CT_ARR) {
                char fb[32]; snprintf(fb, sizeof fb, "__fm%d", em->tmp); em->tmp++;
                b_putf(&bodyc, "%s    mochi_array *%s = (%s);\n", ind, fb, bodyexpr);
                b_putf(&bodyc, "%s    for (size_t __fk = 0; __fk < %s->len; __fk++) mochi_array_push(%s, %s->items[__fk]);\n",
                        ind, fb, outv, fb);
            } else if (btype == CT_STR)
                b_putf(&bodyc, "%s    mochi_array_push(%s, mochi_str((%s)));\n", ind, outv, bodyexpr);
            else if (btype == CT_MOCHI_VAL || cmc_is_val_code(bodyexpr))
                b_putf(&bodyc, "%s    mochi_array_push(%s, %s);\n", ind, outv, bodyexpr);
            else
                b_putf(&bodyc, "%s    mochi_array_push(%s, mochi_num((double)(%s)));\n", ind, outv, bodyexpr);
        } else if (strcmp(prop, "filter") == 0) {
                    Buf pred; b_init(&pred);
                    EStr pe; pe.code = (char *)bodyexpr; pe.type = btype; pe.escapes = 0; pe.ptr = 0; pe.struct_name = bstruct;
                    co_bool(em, &pred, pe);
                    b_putf(&bodyc, "%s    if (%s) mochi_array_push(%s, (%s)->items[%s]);\n", ind, pred.s, outv, o.code, li);
                    free(pred.s);
        } else {
            b_putf(&bodyc, "%s    %s = (%s);\n", ind, acc, bodyexpr);
        }
        b_put(&out_loop, bodyc.s);
        b_putf(&out_loop, "%s}\n", ind);
        free(bodyc.s);
        if (strcmp(prop, "map") == 0 || strcmp(prop, "filter") == 0 ||
            strcmp(prop, "flatMap") == 0)
            result_name = cmc_arena_strndup(em->ctx->arena, outv, strlen(outv));
        else {
            result_name = cmc_arena_strndup(em->ctx->arena, acc, strlen(acc));
            result_is_mochi = acc_is_val;
        }
    }
    free(elem_init.s);
    free(initv.s);
    free(idxdecl.s);
    cmc_env_pop(&em->env);
    /* the loop is a statement: push to pre-lines so it precedes the current stmt */
    b_put(&em->pre, out_loop.s);
    free(out_loop.s);
    if (result_name) {
        if (strcmp(prop, "map") == 0 || strcmp(prop, "filter") == 0 ||
            strcmp(prop, "flatMap") == 0)
            return estr(result_name, CT_ARR, 0, 1, NULL);
        if (result_is_bool) return estr(result_name, CT_BOOL, 0, 0, NULL);
        if (result_is_mochi) return estr(result_name, CT_MOCHI_VAL, 0, 0, NULL);
        return estr(result_name, CT_DOUBLE, 0, 0, NULL);
    }
    return estr("0", CT_INT, 0, 0, NULL);
}

/* pack args[ri..] into a fresh mochi_array (emitted as pre-lines); returns the name */

const char *build_rest_array(Emit *em, EStr *args, int ri, int nargs) {
    const char *name = tmp_name(em, "rest");
    Buf l; b_init(&l);
    b_putf(&l, "mochi_array *%s = mochi_array_new();", name);
    e_preline(em, l.s);
    free(l.s);
    for (int i = ri; i < nargs; i++) {
            Buf vb; b_init(&vb);
            co_box(&vb, args[i]);        /* a rest param may hold ANY value:
                 mochi_val / array / object / bool, not just number or string */
            Buf pl; b_init(&pl);
            b_putf(&pl, "mochi_array_push(%s, %s);", name, vb.s);
            e_preline(em, pl.s);
            free(pl.s);
            free(vb.s);
        }
        return name;
    }

/* ---- call spread: dynamic-arity argument materialization ----
 * A call with a `...expr` arg has a runtime-dependent arity, which cannot be
 * expressed as a fixed C argument list. We materialize the entire argument
 * sequence into a fresh mochi_array* (spread args expanded element-by-element),
 * then read each callee parameter position out of it with a bounds guard.
 * This is the dynamic-typing path: static calls (no spread) keep the fast
 * fixed-arity lowering above. */
int has_call_spread(CmcNode *n) {
    for (int i = 0; i < n->nargs; i++)
        if (n->args[i] && n->args[i]->is_spread) return 1;
    return 0;
}
const char *build_call_arg_array(Emit *em, CmcNode *n, EStr *args) {
    const char *name = tmp_name(em, "cargs");
    Buf l; b_init(&l);
    b_putf(&l, "mochi_array *%s = mochi_array_new();", name);
    e_preline(em, l.s);
    free(l.s);
    for (int i = 0; i < n->nargs; i++) {
        Buf pl; b_init(&pl);
        if (n->args[i]->is_spread)
                    /* expand the runtime array's elements (mochi_val boxed) */
                    b_putf(&pl, "for (int __s%d = 0; __s%d < (%s)->len; __s%d++) mochi_array_push(%s, (%s)->items[__s%d]);",
                           i, i, args[i].code, i, name, args[i].code, i);
                else {
                    /* a spread argument list may carry ANY value (mochi_val from an
                     * array read / dk-shape key, object, array, bool) — box it, never
                     * mochi_num() a non-number (a compile error) */
                    Buf vb; b_init(&vb);
                    co_box(&vb, args[i]);
                    b_putf(&pl, "mochi_array_push(%s, %s);", name, vb.s);
                    free(vb.s);
                }
                e_preline(em, pl.s);
        free(pl.s);
    }
    return name;
}
/* bounds-guarded read of parameter position `pos` from the materialized args */
void emit_cargs_arg(Buf *b, const char *cargs, int pos, CmcType pt) {
    if (pt == CT_STR)
        b_putf(b, "((%s)->len > %d ? mochi_val_str(mochi_array_get(%s, %d)) : (const char *)0)",
               cargs, pos, cargs, pos);
    else if (pt == CT_BOOL)
        b_putf(b, "((%s)->len > %d ? mochi_val_bool(mochi_array_get(%s, %d)) : 0)",
               cargs, pos, cargs, pos);
    else if (pt == CT_MOCHI_VAL)
        /* the element itself, no coercion; a missing one is `undefined` */
        b_putf(b, "((%s)->len > %d ? mochi_array_get(%s, %d) : mochi_undef())",
               cargs, pos, cargs, pos);
    else if (pt == CT_ARR || pt == CT_OBJ)
        b_putf(b, "((%s)->len > %d ? mochi_array_get(%s, %d).p : NULL)",
               cargs, pos, cargs, pos);
    else
        b_putf(b, "((%s)->len > %d ? mochi_val_num(mochi_array_get(%s, %d)) : NAN)",
               cargs, pos, cargs, pos);
}
void emit_cargs_has(Buf *b, const char *cargs, int pos) {
    b_putf(b, "((%s)->len > %d)", cargs, pos);
}

/* ---------------------- classes ---------------------- */

/* env-free literal type inference for class fields / returns */
/* collect field names used in a string context (`"..." + this.f` etc.).
   These fields must be const char * even if their init RHS is a bare param. */

/* Object.assign(tgt, src): a per-shape-pair helper copies src's fields into
 * tgt (shared fields directly, extra fields via the overflow map), so the
 * assignment follows JS semantics for both static and dynamic keys. */
static void emit_assign_helper(Emit *em, const char *ss, const char *ts) {
    char pair[192]; snprintf(pair, sizeof pair, "%s|%s", ss, ts);
    for (int i = 0; i < em->asg_n; i++)
        if (strcmp(em->asg_pairs[i], pair) == 0) return;
    if (em->asg_n < 64) em->asg_pairs[em->asg_n++] = cmc_arena_strndup(em->ctx->arena, pair, strlen(pair));
    int tgt_dk = cmc_dk_is(ts);
    if (tgt_dk) ensure_dk_helpers(em, ts);
    Buf g; b_init(&g);
    b_putf(&g, "static void %s_into_%s(struct %s *t, const struct %s *s) {\n", ss, ts, ts, ss);
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(ss, f);
        if (!fn) break;
        const char *tft = cmc_struct_field_type(ts, fn);
        CmcType sk = cmc_struct_field_kind(ss, fn);
        Buf rhs; b_init(&rhs); b_putf(&rhs, "s->%s", fn);
        if (tft) {
            CmcType tk = cmc_struct_field_kind(ts, fn);
            if (tk == CT_MOCHI_VAL) { char *bx = dk_box(sk, rhs.s); b_putf(&g, "    t->%s = %s;\n", fn, bx); free(bx); }
            else if (sk == CT_MOCHI_VAL) { b_putf(&g, "    t->%s = %s;\n", fn, dk_unbox(tk)); }
            else if (tk == CT_STR && sk == CT_STR) b_putf(&g, "    t->%s = s->%s;\n", fn, fn);
            else if (cmc_is_numeric(tk) && cmc_is_numeric(sk)) b_putf(&g, "    t->%s = (%s)s->%s;\n", fn, cmc_type_name(tk), fn);
            else if (tk == CT_BOOL) b_putf(&g, "    t->%s = s->%s ? 1 : 0;\n", fn, fn);
            else b_putf(&g, "    t->%s = s->%s;\n", fn, fn);
        } else if (tgt_dk) {
            char *bx = dk_box(sk, rhs.s);
            b_putf(&g, "    %s_set(t, \"%s\", %s);\n", ts, fn, bx);
            free(bx);
        }
        free(rhs.s);
    }
    if (cmc_dk_is(ss) && tgt_dk)
        b_putf(&g, "    if (s->extra) for (MochiMapEntry *e = s->extra->head; e; e = e->next)\n        %s_set(t, e->key, e->val);\n", ts);
    b_put(&g, "}\n\n");
    b_put(&em->fn_extra, g.s);
    free(g.s);
}

/* call a boxed function value: build a mochi_val argv[] pre-line and
 * dispatch through mochi_call (runtime tag t=5). */
void emit_mochi_call(Emit *em, Buf *b, const char *fnv, CmcNode *n, EStr *args) {
    (void)em;
    b_putf(b, "mochi_call(%s, %d, ", fnv, n->nargs);
    if (n->nargs == 0) b_put(b, "(mochi_val *)0");
    else {
        b_put(b, "(mochi_val[]){");
        for (int i = 0; i < n->nargs; i++) {
            if (i) b_put(b, ", ");
            Buf v; b_init(&v); co_box(&v, args[i]);
            b_put(b, v.s); free(v.s);
        }
        b_put(b, "}");
    }
    b_put(b, ")");
}

/* call through a stored function value (arr[i](...), obj.fn(...) where the
 * value is a boxed function): dispatch via mochi_call. */
EStr emit_stored_fn_call(Emit *em, CmcNode *n, EStr o) {
    EStr *args = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
    for (int i = 0; i < n->nargs; i++) args[i] = emit_expr(em, n->args[i]);
    Buf b; b_init(&b);
    emit_mochi_call(em, &b, o.code, n, args);
    free(args);
    return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
}

EStr emit_call(Emit *em, CmcNode *n) {
    CmcNode *callee = n->obj;
    if (callee && callee->kind == N_IDENT && callee->name && !strcmp(callee->name, "promote") && n->nargs >= 2) {
        Buf b; b_init(&b);
        b_put(&b, "mochi_cmc_promote(");
        for (int i = 0; i < 2; i++) {
            if (i) b_put(&b, ", ");
            EStr a = emit_expr(em, n->args[i]);
            Buf v; b_init(&v); co_box(&v, a);
            b_put(&b, v.s); free(v.s);
        }
        b_put(&b, ")");
        return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
    }
    if (callee && callee->kind == N_IDENT && callee->name && !strcmp(callee->name, "eval")) {
        Buf b; b_init(&b);
        b_put(&b, "mochi_eval_src(");
        if (n->nargs > 0) {
            EStr a = emit_expr(em, n->args[0]);
            co_str(em, &b, a);
        } else b_put(&b, "\"\"");
        b_put(&b, ")");
        return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
    }
    /* Generic tagged template: `tag\`a${x}b\`` is a call whose first argument is
         * a TemplateStringsArray (cooked chunks indexed 0..n-1, a `raw` array of the
         * undecoded chunks, and `length`), followed by the substitution values.
         * Without this the template was flattened into one string argument and
         * `strings.raw[i]` in the tag function was undefined.
         * Same shape as mochi_str_raw's lowering, but the receiver is callable:
         * a member callee binds `this` (mochi_invoke), anything else goes through
         * mochi_call on the emitted callee value. */
        if (n->is_tagged && n->nargs == 1 && n->args[0] && n->args[0]->kind == N_TEMPLATE) {
            CmcNode *tpl = n->args[0];
            EStr tagv; Buf tagb; b_init(&tagb);
            const char *recv = NULL; /* receiver code when the tag is a method */
            if (callee && callee->kind == N_MEMBER) {
                EStr r = emit_expr(em, callee->obj);
                Buf rb; b_init(&rb); co_box(&rb, r);
                recv = rb.s ? strdup(rb.s) : strdup("mochi_undef()");
                free(rb.s);
                EStr mv = emit_member(em, callee);
                Buf mb; b_init(&mb); co_box(&mb, mv);
                b_put(&tagb, mb.s); free(mb.s);
            } else {
                tagv = emit_expr(em, callee);
                Buf cb; b_init(&cb); co_box(&cb, tagv);
                b_put(&tagb, cb.s); free(cb.s);
            }
            /* argv: strings array, then the substitutions */
            int argc = 1 + tpl->nexprs;
            Buf argsb; b_init(&argsb);
            b_put(&argsb, "(mochi_val[]){ mochi_template_strings(");
            b_putf(&argsb, "%d, (const char *[]){", tpl->nquasis);
            for (int i = 0; i < tpl->nquasis; i++) {
                if (i) b_put(&argsb, ", ");
                c_lit(&argsb, tpl->quasis[i] ? tpl->quasis[i]->str : "");
            }
            b_putf(&argsb, "}, %d, (const char *[]){", tpl->nraw_quasis);
            for (int i = 0; i < tpl->nraw_quasis; i++) {
                if (i) b_put(&argsb, ", ");
                c_lit(&argsb, tpl->raw_quasis[i] ? tpl->raw_quasis[i]->str : "");
            }
            b_put(&argsb, "})");
            for (int i = 0; i < tpl->nexprs; i++) {
                EStr e = emit_expr(em, tpl->exprs[i]);
                Buf v; b_init(&v); co_box(&v, e);
                b_putf(&argsb, ", %s", v.s); free(v.s);
            }
            b_put(&argsb, "}");
            {
                            /* tagb holds the boxed callee (fn value or method value):
                             * mochi_invoke wants (fn, this, argc, argv); mochi_call wants
                             * (fn, argc, argv) with the fn bound later via .call/apply. */
                            Buf outb; b_init(&outb);
                            if (recv) {
                                b_putf(&outb, "mochi_invoke(%s, %s, %d, %s)", tagb.s, recv, argc, argsb.s);
                                free((void *)recv);
                            } else {
                                b_putf(&outb, "mochi_call(%s, %d, %s)", tagb.s, argc, argsb.s);
                            }
                            free(tagb.s);
                            free(argsb.s);
                            return estr(outb.s, CT_MOCHI_VAL, 0, 0, NULL);
                        }
        }
        /* String.raw`a\nb${x}c` - tagged template. The cooked template (escapes
         * decoded) is wrong for String.raw: the chunk text must stay exactly as
         * written, so the raw chunks the parser kept are used instead. */
        if (n->is_tagged && n->nargs == 1 && n->args[0] && n->args[0]->kind == N_TEMPLATE &&
            callee && callee->kind == N_MEMBER && callee->obj && callee->obj->kind == N_IDENT &&
            strcmp(callee->obj->name, "String") == 0 &&
            callee->prop && callee->prop->kind == N_IDENT && strcmp(callee->prop->name, "raw") == 0) {
        CmcNode *tpl = n->args[0];
        Buf b; b_init(&b);
        b_putf(&b, "mochi_str_raw(%d, (const char *[]){", tpl->nraw_quasis);
        for (int i = 0; i < tpl->nraw_quasis; i++) {
            if (i) b_put(&b, ", ");
            c_lit(&b, tpl->raw_quasis[i]->str);
        }
        b_putf(&b, "}, %d, (mochi_val[]){", tpl->nexprs);
        for (int i = 0; i < tpl->nexprs; i++) {
            if (i) b_put(&b, ", ");
            EStr e = emit_expr(em, tpl->exprs[i]);
            Buf v; b_init(&v); co_box(&v, e);
            b_put(&b, v.s); free(v.s);
        }
        b_put(&b, "})");
        return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
    }
    if (n->is_new) return emit_new(em, n); /* `new Ctor(...)` */
    /* `super(args)` in a derived constructor: the callee is the bare identifier
     * `super`, not a member, so it never reached the super/n->prop lookup below
     * and used to lower to `mochi_call(cmochi_undefined("super"), ...)` - a
     * no-op that left every base field zeroed. Emit the base constructor as a
     * direct call on this_, with each argument coerced to the base ctor's
     * recorded parameter type. */
    if (callee && callee->kind == N_IDENT && callee->name && !strcmp(callee->name, "super")) {
        const char *base_cls = NULL;
        if (em->cur_class && em->cur_class->obj && em->cur_class->obj->kind == N_IDENT)
            base_cls = em->cur_class->obj->name;
        if (!base_cls) {
            CmcSym *ths0 = cmc_env_lookup(&em->env, "this");
            for (int ci = 0; ci < em->cl_n && ths0 && ths0->struct_name; ci++)
                if (em->cl_struct[ci] && strcmp(em->cl_struct[ci], ths0->struct_name) == 0) {
                    base_cls = em->cl_base[ci]; break;
                }
        }
        int done = 0;
        for (int bi = 0; bi < em->cl_n && base_cls && !done; bi++) {
            if (!em->cl_name[bi] || strcmp(em->cl_name[bi], base_cls) != 0) continue;
            if (em->cl_ctor[bi] && em->cl_ctor[bi][0] && em->cl_struct[bi]) {
                CmcSym *ths = cmc_env_lookup(&em->env, "this");
                const char *thisc = (ths && ths->cname) ? ths->cname : "this_";
                Buf b; b_init(&b);
                b_putf(&b, "%s((struct %s *)%s", em->cl_ctor[bi], em->cl_struct[bi], thisc);
                for (int i = 0; i < n->nargs; i++) {
                    b_put(&b, ", ");
                    EStr ae = emit_expr(em, n->args[i]);
                    CmcType pt = (i < 8) ? em->cl_ctor_pt[bi][i] : CT_DOUBLE;
                    if (pt == CT_STR) co_str(em, &b, ae);
                    else if (pt == CT_MOCHI_VAL) { Buf v; b_init(&v); co_box(&v, ae); b_put(&b, v.s); free(v.s); }
                    else co_num(em, &b, ae);
                }
                b_put(&b, ")");
                done = 1;
                return estr(b.s, CT_VOID, 0, 0, NULL);
            }
        }
    }
    if (callee->kind == N_IDENT && callee->name && !strcmp(callee->name, "__asm__")) {
        Buf b; b_init(&b);
        b_put(&b, "__asm__ volatile(");
        if (n->nargs > 0 && n->args[0]->kind == N_STR) c_lit(&b, n->args[0]->str);
        else b_put(&b, "\"\"");
        b_put(&b, ")");
        return estr(b.s, CT_UNDEF, 0, 0, NULL);
    }
    if (callee->kind == N_CALL && callee->obj && callee->obj->kind == N_IDENT &&
        callee->obj->name && strcmp(callee->obj->name, "ffi") == 0 &&
        callee->nargs >= 3 && callee->args[0]->kind == N_STR &&
        callee->args[1]->kind == N_STR && callee->args[2]->kind == N_STR) {
        const char *file = callee->args[0]->str;
        const char *sym = callee->args[1]->str;
        const char *sig = callee->args[2]->str;
        CmcType rt, at[16]; int na = 0;
        cmc_ffi_parse_sig(sig, &rt, at, 16, &na);
        const char *fn = tmp_name(em, "nat");
        cmc_ffi_emit_decl(em, fn, sig);
        Buf st; b_init(&st);
        cmc_ffi_emit_bind_stmts(em, &st, fn, file, sym);
        e_preline(em, st.s); free(st.s);
        EStr *args = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
        for (int i = 0; i < n->nargs; i++) args[i] = emit_expr(em, n->args[i]);
        Buf b; b_init(&b);
        b_putf(&b, "%s(", fn);
        cmc_ffi_emit_args(em, &b, sig, args, n->nargs);
        b_put(&b, ")");
        free(args);
        return estr(b.s, rt, 0, rt == CT_STR ? 1 : 0, NULL);
    }
    /* the callee is itself a call returning a boxed function: (f())() */
        if (callee->kind == N_CALL) {
            EStr fnv = emit_call(em, callee);
            return emit_stored_fn_call(em, n, fnv);
        }
        /* a function/arrow expression called inline: (function(){...})(args).
         * Lower the callee to a boxed first-class function and call that box;
         * the generic tail fallback used to emit `mochi_fn_box_n(...)(...)`
         * which is not C. */
        if (callee && (callee->kind == N_ARROW || callee->kind == N_FUNC)) {
            EStr fnv = emit_expr(em, callee);
            return emit_stored_fn_call(em, n, fnv);
        }
    if (callee->kind == N_IDENT) {
        const char *nm = callee->name;
        /* CommonJS require() and dynamic import() resolve to a module object. */
        if (!strcmp(nm, "require") || !strcmp(nm, "import")) {
            Buf lit; b_init(&lit);
            if (n->nargs > 0) {
                const char *k = kfold(em, n->args[0]);
                if (k) {
                    const char *resolved = cmc_canon_module(em->ctx, k);
                    c_lit(&lit, resolved);
                } else {
                    EStr s = emit_expr(em, n->args[0]);
                    co_str(em, &lit, s);
                }
            } else b_put(&lit, "\"\"");
            Buf b; b_init(&b);
            em->need_modules = 1;
            b_putf(&b, "cmochi_require(%s)", lit.s);
            free(lit.s);
            return estr(b.s, CT_OBJ, 0, 0, "CmcModule");
        }
        if (strcmp(nm, "console") == 0) {
            emit_console(em, n->args, n->nargs, 1);
            return estr("0", CT_UNDEF, 0, 0, NULL);
        }
        EStr *args = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
        for (int i = 0; i < n->nargs; i++) args[i] = emit_expr(em, n->args[i]);
        Buf b; b_init(&b);
        CmcType t = CT_UNKNOWN;
        const char *rsh = NULL;   /* shape of the returned object literal */
        if (strcmp(nm, "parseInt") == 0) {
            Buf s; b_init(&s); co_str(em, &s, args[0]);
            b_putf(&b, "(int)atoi(%s)", s.s); free(s.s); t = CT_INT;
        } else if (strcmp(nm, "parseFloat") == 0) {
            Buf s; b_init(&s); co_str(em, &s, args[0]);
            b_putf(&b, "atof(%s)", s.s); free(s.s); t = CT_DOUBLE;
        } else if (strcmp(nm, "Number") == 0) { co_num(em, &b, args[0]); t = CT_DOUBLE; }
        else if (strcmp(nm, "String") == 0) { co_str(em, &b, args[0]); t = CT_STR; }
        else if (strcmp(nm, "Boolean") == 0) { co_bool(em, &b, args[0]); t = CT_BOOL; }
        else if (strcmp(nm, "Symbol") == 0) {
            if (n->nargs >= 1) {
                Buf s2; b_init(&s2);
                co_str(em, &s2, args[0]);
                b_putf(&b, "mochi_symbol_new(%s)", s2.s); free(s2.s);
            } else b_putf(&b, "mochi_symbol_new(\"\")");
            t = CT_MOCHI_VAL;
        }
        else if (strcmp(nm, "isNaN") == 0) { Buf c; b_init(&c); co_num(em, &c, args[0]); b_putf(&b, "isnan((double)(%s))", c.s); free(c.s); t = CT_BOOL; }
        else if (strcmp(nm, "callOnce") == 0 && n->nargs >= 3 &&
                 n->args[0]->kind == N_STR && n->args[1]->kind == N_STR &&
                 n->args[2]->kind == N_STR) {
            const char *file = n->args[0]->str;
            const char *sym = n->args[1]->str;
            const char *sig = n->args[2]->str;
            CmcType rt, at[16]; int na = 0;
            cmc_ffi_parse_sig(sig, &rt, at, 16, &na);
            const char *fn = tmp_name(em, "nat");
            cmc_ffi_emit_decl(em, fn, sig);
            Buf st; b_init(&st);
            cmc_ffi_emit_bind_stmts(em, &st, fn, file, sym);
            e_preline(em, st.s); free(st.s);
            b_putf(&b, "%s(", fn);
            cmc_ffi_emit_args(em, &b, sig, args + 3, n->nargs - 3);
            b_put(&b, ")");
            t = rt;
        }
        else if (strcmp(nm, "ffi") == 0 && n->nargs >= 3 &&
                 n->args[0]->kind == N_STR && n->args[1]->kind == N_STR &&
                 n->args[2]->kind == N_STR) {
            const char *fn = tmp_name(em, "nat");
            cmc_ffi_emit_decl(em, fn, n->args[2]->str);
            Buf st; b_init(&st);
            cmc_ffi_emit_bind_stmts(em, &st, fn, n->args[0]->str, n->args[1]->str);
            e_preline(em, st.s); free(st.s);
            b_putf(&b, "%s", fn);
            t = CT_STR;
        }
        else if (strcmp(nm, "ffiGet") == 0 && n->nargs >= 3 &&
                 n->args[0]->kind == N_STR && n->args[1]->kind == N_STR &&
                 n->args[2]->kind == N_STR) {
            CmcType vt = CT_INT;
            cmc_ffi_parse_type(n->args[2]->str, &vt);
            const char *vp = tmp_name(em, "natvar");
            cmc_ffi_emit_var_decl(em, vp, vt);
            Buf st; b_init(&st);
            cmc_ffi_emit_var_bind_stmts(em, &st, vp, n->args[0]->str,
                                        n->args[1]->str, vt);
            e_preline(em, st.s); free(st.s);
            b_putf(&b, "(*%s)", vp);
            t = vt;
        }
        else if (strcmp(nm, "ffiSet") == 0 && n->nargs >= 4 &&
                 n->args[0]->kind == N_STR && n->args[1]->kind == N_STR &&
                 n->args[2]->kind == N_STR) {
            CmcType vt = CT_INT;
            cmc_ffi_parse_type(n->args[2]->str, &vt);
            const char *vp = tmp_name(em, "natvar");
            cmc_ffi_emit_var_decl(em, vp, vt);
            Buf st; b_init(&st);
            cmc_ffi_emit_var_bind_stmts(em, &st, vp, n->args[0]->str,
                                        n->args[1]->str, vt);
            e_preline(em, st.s); free(st.s);
            Buf val; b_init(&val);
            cmc_ffi_emit_value(em, &val, vt, args[3]);
            Buf as; b_init(&as);
            b_putf(&as, "*%s = %s;", vp, val.s);
            e_preline(em, as.s);
            free(as.s); free(val.s);
            b_putf(&b, "(*%s)", vp);
            t = vt;
        }

        else {
            CmcSym *s = cmc_env_lookup(&em->env, nm);
            if (s && s->native_sig) {
                CmcType rt, at[16]; int na = 0;
                cmc_ffi_parse_sig(s->native_sig, &rt, at, 16, &na);
                b_putf(&b, "%s(", s->cname);
                cmc_ffi_emit_args(em, &b, s->native_sig, args, n->nargs);
                b_put(&b, ")");
                t = rt;
            } else if (s && s->kind == SYM_FUNC) {
                CmcNode *fn = s->func_node;
                if (fn_uses_arguments(fn)) {
                    /* an `arguments`-using function: route the call through its
                     * shim, the one place that holds the real argc/argv. The
                     * direct positional call could not supply them. */
                    CmcType rt = s->type;
                    Buf sc; b_init(&sc);
                    if (n->nargs > 0) {
                        b_putf(&sc, "__shim_%s(%d, (mochi_val[]){", s->cname, n->nargs);
                        for (int i = 0; i < n->nargs; i++) {
                            if (i) b_put(&sc, ", ");
                            Buf v; b_init(&v); co_box(&v, args[i]); b_put(&sc, v.s); free(v.s);
                        }
                        b_put(&sc, "}, NULL)");
                    } else {
                        b_putf(&sc, "__shim_%s(0, (mochi_val *)0, NULL)", s->cname);
                    }
                    if (rt == CT_STR) b_putf(&b, "mochi_val_str(%s)", sc.s);
                    else if (rt == CT_BOOL) b_putf(&b, "mochi_val_bool(%s)", sc.s);
                    else if (cmc_is_numeric(rt)) b_putf(&b, "mochi_val_num(%s)", sc.s);
                    else b_putf(&b, "%s", sc.s);
                    free(sc.s);
                    t = (rt == CT_STR || rt == CT_BOOL || cmc_is_numeric(rt)) ? rt : CT_MOCHI_VAL;
                    free(args);
                    return estr(b.s, t, 0, 0, NULL);
                }
                b_putf(&b, "%s(", s->cname);
                /* dynamic-arity call: materialize all args into a mochi_array */
                int spread = has_call_spread(n);
                const char *cargs = spread ? build_call_arg_array(em, n, args) : NULL;
                if (fn && fn->kind == N_ARROW && fn->nparams > 0) {
                    /* nullish-guarded arrow: pass has_X, value for each param */
                    int np = fn->nparams;
                    for (int i = 0; i < np; i++) {
                        if (i) b_put(&b, ", ");
                        if (fn->params[i]->is_rest) {
                            if (spread)
                                b_putf(&b, "mochi_array_slice(%s, %d, (%s)->len)", cargs, i, cargs);
                            else
                                b_putf(&b, "%s", build_rest_array(em, args, i, n->nargs));
                            continue;
                        }
                        CmcType pt = CT_DOUBLE;
                        CmcNode *pn = fn->params[i];
                        if (pn && pn->kind == N_IDENT) {
                            CmcType inferred = infer_param_type_lite(em, fn, pn->name);
                            pt = inferred;
                            CmcType ct = cmc_param_type(fn->fname, pn->name);
                            if (ct != CT_UNKNOWN && inferred != CT_MOCHI_VAL) pt = ct;
                        }
                        else if (pn && pn->kind == N_ASSIGN && pn->lhs) pt = cmc_type_of(em->ctx, &em->env, pn->rhs);
                        if ((pt == CT_INT || pt == CT_DOUBLE) && fn && pn && pn->kind == N_IDENT && expr_param_nullish(fn->body, pn->name)) pt = CT_MOCHI_VAL;
                        if (spread) {
                            emit_cargs_has(&b, cargs, i);
                            b_put(&b, ", ");
                            emit_cargs_arg(&b, cargs, i, pt);
                        } else if (i < n->nargs) {
                            Buf h; b_init(&h);
                            arg_has(em, n->args[i], &h);
                            b_putf(&b, "%s, ", h.s);
                            free(h.s);
                            if (pt == CT_MOCHI_VAL) {
                                if (args[i].type == CT_MOCHI_VAL) b_put(&b, args[i].code);
                                else { Buf bx; b_init(&bx); co_box(&bx, args[i]); b_put(&b, bx.s); free(bx.s); }
                            }
                            else if (args[i].type == CT_STR) co_str(em, &b, args[i]);
                            else co_num(em, &b, args[i]);
                        } else {
                            /* omitted arg: not present -> has=0, value undefined */
                            if (pt == CT_STR) b_put(&b, "0, NULL");
                            else if (pt == CT_MOCHI_VAL) b_put(&b, "0, mochi_undef()");
                            else if (pt == CT_ARR || pt == CT_OBJ) b_put(&b, "0, NULL");
                            else b_put(&b, "0, 0");
                        }
                    }
                } else {
                    int np = fn && fn->nparams > 0 ? fn->nparams : n->nargs;
                    for (int i = 0; i < np; i++) {
                        /* the parameter type decides how a MISSING argument is passed:
                         * JS gives `undefined`, which is NaN in arithmetic. */
                        CmcType pt2 = CT_DOUBLE;
                        if (fn && i < fn->nparams && fn->params[i] && fn->params[i]->kind == N_IDENT) {
                            pt2 = infer_param_type_lite(em, fn, fn->params[i]->name);
                            CmcType ct2 = cmc_param_type(fn->fname, fn->params[i]->name);
                            /* the definition (emit_function) reads the same registry,
                             * so the call must agree with it exactly */
                            if (ct2 != CT_UNKNOWN) pt2 = ct2;
                        }
                        if (i) b_put(&b, ", ");
                        if (fn && i < fn->nparams && fn->params[i]->is_rest) {
                            if (spread)
                                b_putf(&b, "mochi_array_slice(%s, %d, (%s)->len)", cargs, i, cargs);
                            else
                                b_putf(&b, "%s", build_rest_array(em, args, i, n->nargs));
                        } else if (spread) {
                            /* arity is runtime: read position i, bounds-guarded */
                            emit_cargs_arg(&b, cargs, i, pt2);
                        } else if (i < n->nargs) {
                            const char *psh2 = param_shape_at(fn, i);
                            if (pt2 == CT_MOCHI_VAL) {
                                if (args[i].type == CT_MOCHI_VAL) b_put(&b, args[i].code);
                                else { Buf bx; b_init(&bx); co_box(&bx, args[i]); b_put(&b, bx.s); free(bx.s); }
                            }
                            else if (psh2 || pt2 == CT_ARR) b_putf(&b, "%s", args[i].code);
                            else if (pt2 == CT_STR) co_str(em, &b, args[i]);
                            else if (pt2 == CT_BOOL) co_bool(em, &b, args[i]);
                            else co_num(em, &b, args[i]);
                        } else if (pt2 == CT_MOCHI_VAL) b_put(&b, "mochi_undef()");
                        else if (pt2 == CT_DOUBLE) b_put(&b, "NAN");
                        else b_put(&b, "0");
                    }
                }
                /* record call-site types so later passes type params from use */
                if (fn) for (int i = 0; i < n->nargs && i < fn->nparams; i++) {
                    if (n->args[i]->is_spread) continue; /* `f(...xs)` passes elements, not xs */
                    if (!fn->params[i]) continue;
                    /* a destructuring param has no JS name: it is recorded
                     * under the synthetic ABI slot name __pp<i> */
                    CmcNode *pp = fn->params[i];
                    if (pp->kind == N_ASSIGN) pp = pp->lhs;
                    const char *pname = NULL;
                    char synth[16];
                    if (pp->kind == N_IDENT) pname = pp->name;
                    else if (pp->kind == N_DESTRUCT_OBJ || pp->kind == N_DESTRUCT_ARR) {
                                            snprintf(synth, sizeof synth, "__pp%d", i);
                                            /* must outlive this stack frame: the registry keeps the pointer */
                                            pname = cmc_arena_strndup(em->ctx->arena, synth, strlen(synth));
                                        }
                    if (!pname) continue;
                    if (args[i].type == CT_OBJ && args[i].struct_name)
                        cmc_record_param_shape(fn->fname, pname, args[i].struct_name);
                    else
                        cmc_record_param_type(fn->fname, pname, args[i].type);
                }
                if (fn && fn->kind == N_ARROW && arrow_captures(em, fn)) {
                    if (b.len && b.s[b.len - 1] != '(') b_put(&b, ", ");
                    if (em->cur_up) b_put(&b, "__env");
                    else b_put(&b, "NULL");
                }
                b_put(&b, ")");
                t = fn ? (fn->is_generator ? CT_MOCHI_VAL : fn_return_type(fn)) : s->type;
                if (t == CT_VOID) t = CT_INT;
                rsh = fn_return_shape(em, fn);
            } else {
                /* a variable/param holding a boxed function value */
                if (s && s->type == CT_MOCHI_VAL) {
                    EStr ce = emit_ident(em, callee);
                    Buf cv; b_init(&cv); b_putf(&cv, "(%s)", ce.code);
                    emit_mochi_call(em, &b, cv.s, n, args);
                    free(cv.s);
                    free(args);
                    return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
                }
                if (!s) {
                    Buf cv; b_init(&cv);
                    b_putf(&cv, "cmochi_undefined(\"%s\")", nm);
                    emit_mochi_call(em, &b, cv.s, n, args);
                    free(cv.s);
                    free(args);
                    return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
                }
                {
                    EStr ce = emit_ident(em, callee);
                    b_putf(&b, "(%s)(", ce.code);
                    for (int i = 0; i < n->nargs; i++) { if (i) b_put(&b, ", "); co_num(em, &b, args[i]); }
                    b_put(&b, ")");
                }
                t = CT_UNKNOWN;
            }
        }
        free(args);
        return estr(b.s, t, 0, t == CT_STR ? 1 : 0, rsh);
    }
    if (callee->kind == N_MEMBER) {
            CmcNode *m = callee;
            const char *prop = (m->prop && m->prop->name) ? m->prop->name : "";
            /* Optional call `o.f?.()`: the callee may be absent at runtime, so the
             * static shape fast-path below must NOT be used - it assumes the method
             * exists and lowers to a direct call. Lower to a boxed dynamic invoke
             * guarded on nullishness. The property read is duplicated (rather than
             * stashed in a temp) because this must stay a single expression; the
             * read is side-effect free, so evaluating it twice is harmless. */
            if (n->optional) {
                        /* The callee must be read through the emitter's own member lowering,
                         * not the generic `mochi_val_get`: a boxed shape struct is t=5 and
                         * `extra` is the LAST field of the generated struct, so the runtime
                         * cannot find a property generically (its is_obj path does not
                         * exist yet). The shape getter `Shape_get(o,"f")` does. */
                        Buf sb; b_init(&sb); co_box(&sb, emit_expr(em, m->obj));   /* receiver */
                        Buf cb; b_init(&cb); co_box(&cb, emit_expr(em, callee));   /* callee */
                        Buf av; b_init(&av);
                        b_putf(&av, "(mochi_val[%d]){", n->nargs);
                        for (int i = 0; i < n->nargs; i++) {
                            if (i) b_put(&av, ", ");
                            Buf ab; b_init(&ab); co_box(&ab, emit_expr(em, n->args[i]));
                            b_put(&av, ab.s); free(ab.s);
                        }
                        b_put(&av, "}");
                        Buf b; b_init(&b);
                        b_putf(&b, "(mochi_val_is_nullish(%s) ? mochi_undef()"
                                   " : mochi_invoke(%s, %s, %d, %s))",
                               cb.s, cb.s, sb.s, n->nargs, av.s);
                        free(sb.s); free(cb.s); free(av.s);
                        return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
                    }
        if (m->obj && m->obj->kind == N_IDENT && m->obj->name &&
                strcmp(m->obj->name, "Date") == 0 && strcmp(prop, "now") == 0 &&
                n->nargs == 0) {
            return estr("mochi_now_ms()", CT_DOUBLE, 0, 0, NULL);
        }
        if (m->obj && m->obj->kind == N_IDENT && m->obj->name &&
                strcmp(m->obj->name, "Promise") == 0 && strcmp(prop, "resolve") == 0 &&
                n->nargs == 1) {
            return emit_expr(em, n->args[0]);
        }
        if (strcmp(prop, "then") == 0 && n->nargs >= 1) {
            EStr recv = emit_expr(em, m->obj);
            EStr cb = emit_expr(em, n->args[0]);
            Buf argv; b_init(&argv);
            co_box(&argv, recv);
            Buf b; b_init(&b);
            b_putf(&b, "mochi_call(%s, 1, (mochi_val[]){%s})", cb.code, argv.s);
            free(argv.s);
            return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
        }
        if (!m->computed && m->obj && m->obj->kind == N_IDENT && m->obj->name) {
            const char *clsm = m->obj->name;
            for (int depth = 0; depth < 8 && clsm; depth++) {
                int found = 0;
                for (int si = 0; si < em->s_n; si++) {
                    if (strcmp(em->s_cls[si], clsm) != 0 || strcmp(em->s_field[si], prop) != 0) continue;
                    Buf sb; b_init(&sb);
                    b_putf(&sb, "%s(", em->s_fn[si]);
                    for (int i = 0; i < em->s_nparams[si]; i++) {
                        if (i) b_put(&sb, ", ");
                        if (i < n->nargs) {
                            EStr ae = emit_expr(em, n->args[i]);
                            if (ae.type == CT_STR) co_str(em, &sb, ae);
                            else co_num(em, &sb, ae);
                        } else b_put(&sb, "0");
                    }
                    b_put(&sb, ")");
                    return estr(sb.s, em->s_ret[si], 0, 0, NULL);
                }
                const char *nextcls = NULL;
                for (int ci = 0; ci < em->cl_n; ci++)
                    if (em->cl_name[ci] && strcmp(em->cl_name[ci], clsm) == 0) { nextcls = em->cl_base[ci]; break; }
                clsm = found ? NULL : nextcls;
            }
        }
        if (!m->computed && m->obj && m->obj->kind == N_IDENT && m->obj->name &&
            !strcmp(m->obj->name, "super")) {
            const char *cur_shape = NULL;
            CmcSym *ths = cmc_env_lookup(&em->env, "this");
            if (ths) cur_shape = ths->struct_name;
            const char *base_cls = NULL;
            if (em->cur_class && em->cur_class->obj && em->cur_class->obj->kind == N_IDENT)
                base_cls = em->cur_class->obj->name;
            if (!base_cls)
                for (int ci = 0; ci < em->cl_n && cur_shape; ci++)
                    if (em->cl_struct[ci] && strcmp(em->cl_struct[ci], cur_shape) == 0) {
                        base_cls = em->cl_base[ci]; break;
                    }
            const char *base_shape = NULL;
            for (int ci = 0; ci < em->cl_n && base_cls; ci++)
                if (em->cl_name[ci] && strcmp(em->cl_name[ci], base_cls) == 0) {
                    base_shape = em->cl_struct[ci]; break;
                }
            if (base_shape) {
                for (int mi = 0; mi < em->m_n; mi++) {
                    if (!em->m_shape[mi] || strcmp(em->m_shape[mi], base_shape) != 0 ||
                        strcmp(em->m_field[mi], prop) != 0) continue;
                    Buf sb; b_init(&sb);
                    const char *thisc = (ths && ths->cname) ? ths->cname : "this_";
                    b_putf(&sb, "%s((struct %s *)%s", em->m_fn[mi], base_shape, thisc);
                    for (int i = 0; i < em->m_nparams[mi]; i++) {
                        b_put(&sb, ", ");
                        if (i < n->nargs) {
                            EStr ae = emit_expr(em, n->args[i]);
                            if (ae.type == CT_STR) co_str(em, &sb, ae);
                            else co_num(em, &sb, ae);
                        } else b_put(&sb, "0");
                    }
                    b_put(&sb, ")");
                    return estr(sb.s, em->m_ret[mi], 0, 0,
                                em->m_ret[mi] == CT_OBJ ? em->m_shape[mi] : NULL);
                }
            }
        }
        EStr o = emit_expr(em, m->obj);
                if (m->obj->kind == N_IDENT && strcmp(m->obj->name, "console") == 0) {
                    int stderr_ = strcmp(prop, "error") == 0 || strcmp(prop, "warn") == 0;
                    emit_console(em, n->args, n->nargs, stderr_);
                    return estr("0", CT_UNDEF, 0, 0, NULL);
                }
                if (m->obj->kind == N_IDENT && strcmp(m->obj->name, "Array") == 0) {
                    if (strcmp(prop, "isArray") == 0) {
                        EStr a = emit_expr(em, n->args[0]);
                        Buf b; b_init(&b);
                        if (a.type == CT_ARR) b_put(&b, "1");
                        else if (a.type == CT_MOCHI_VAL) b_putf(&b, "((%s).t == 4)", a.code);
                        else b_put(&b, "0");
                        return estr(b.s, CT_BOOL, 0, 0, NULL);
                    }
                    if (strcmp(prop, "from") == 0) {
                        /* JS: Array.from(arrayLike[, mapFn]). Fast paths:
                         *   - static object shape with a `length` field: a counted
                         *     loop (element = undefined — index fields are not
                         *     addressable at runtime), mapFn applied when given.
                         *   - anything boxed / CT_ARR / CT_STR: runtime helper
                         *     mochi_from_arraylike (handles arrays, strings,
                         *     no-fn vs mapFn).
                         * Anything else: warn (once, not on the dry passes) and
                         * emit an empty array so downstream code still links. */
                        EStr a = emit_expr(em, n->args[0]);
                        EStr fa = (n->nargs >= 2)
                            ? emit_expr(em, n->args[1])
                            : estr("mochi_undef()", CT_MOCHI_VAL, 0, 0, NULL);
                        if (a.type == CT_OBJ && a.struct_name &&
                            cmc_struct_field_kind(a.struct_name, "length") != CT_UNKNOWN) {
                            const char *rv = tmp_name(em, "__fromr");
                            const char *fv = tmp_name(em, "__fromfn");
                            const char *iv = tmp_name(em, "__fromi");
                            const char *nv = tmp_name(em, "__fromn");
                            char buf[640];
                            Buf lb; b_init(&lb); member_base(em, &lb, a);
                            b_put(&lb, cmc_field_ident("length"));
                            snprintf(buf, sizeof buf, "mochi_array *%s = mochi_array_new();", rv);
                            e_preline(em, buf);
                            snprintf(buf, sizeof buf, "mochi_val %s = mochi_undef();", fv);
                            e_preline(em, buf);
                            if (n->nargs >= 2) {
                                snprintf(buf, sizeof buf, "%s = %s;", fv, fa.code);
                                e_preline(em, buf);
                            }
                            snprintf(buf, sizeof buf, "int %s = (int)(%s);", nv, lb.s);
                            e_preline(em, buf); free(lb.s);
                            snprintf(buf, sizeof buf, "for (int %s = 0; %s < %s; %s++) {", iv, iv, nv, iv);
                            e_preline(em, buf);
                            e_preline(em, "  mochi_val el = mochi_undef();");
                            snprintf(buf, sizeof buf,
                                     "  if ((%s).t != 6) el = mochi_invoke(%s, mochi_undef(), 2, (mochi_val[]){ el, mochi_num((double)%s) });",
                                     fv, fv, iv);
                            e_preline(em, buf);
                            snprintf(buf, sizeof buf, "  mochi_array_push(%s, el);", rv);
                            e_preline(em, buf);
                            e_preline(em, "}");
                            return estr(rv, CT_ARR, 0, 1, NULL);
                        }
                        if (a.type == CT_ARR || a.type == CT_MOCHI_VAL || a.type == CT_STR) {
                            Buf b; b_init(&b);
                            if (a.type == CT_ARR) b_putf(&b, "mochi_arr_box(%s)", a.code);
                            else if (a.type == CT_STR) b_putf(&b, "mochi_str(%s)", a.code);
                            else b_put(&b, a.code);
                            Buf fa2; b_init(&fa2);
                            b_put(&fa2, b.s); free(b.s);
                            b_init(&b);
                            b_putf(&b, "mochi_from_arraylike(%s, %s)", fa2.s, fa.code);
                            free(fa2.s);
                            return estr(b.s, CT_ARR, 0, 1, NULL);
                        }
                        if (!em->dry)
                            fprintf(stderr, "cmochi: warning: Array.from over this value is unsupported\n");
                        return estr("mochi_array_new()", CT_ARR, 0, 1, NULL);
                    }
                }
                /* process.stdout.write(x): print without trailing newline */
                                if (m->obj->kind == N_MEMBER && m->obj->obj &&
                                    m->obj->obj->kind == N_IDENT && strcmp(m->obj->obj->name, "process") == 0 &&
                                    m->obj->prop && m->obj->prop->kind == N_IDENT && strcmp(m->obj->prop->name, "stdout") == 0 &&
                                    strcmp(prop, "write") == 0) {
                                    EStr *args = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
                                    for (int i = 0; i < n->nargs; i++) args[i] = emit_expr(em, n->args[i]);
                                    Buf b; b_init(&b);
                                    b_put(&b, "printf(\"%s\"");
                                    for (int i = 0; i < n->nargs; i++) {
                                        if (args[i].type == CT_STR) { b_put(&b, ", "); b_put(&b, args[i].code); }
                                        else if (args[i].type == CT_DOUBLE || args[i].type == CT_INT) { b_put(&b, ", \"%g\""); b_put(&b, ", "); b_put(&b, args[i].code); }
                                        else b_putf(&b, ", mochi_val_str_js(%s)", args[i].code);
                                    }
                                    b_put(&b, ")");
                                    return estr(b.s, CT_INT, 0, 0, NULL);
                                }
                                /* Object.keys(obj) / Object.values(obj) / Object.entries(obj) /
                                 * Object.assign: the shape's runtime helpers, not a dyn call. */
                                if (m->obj && m->obj->kind == N_IDENT && m->obj->name &&
                                    strcmp(m->obj->name, "Object") == 0 && n->nargs >= 1) {
                                    if (strcmp(prop, "assign") == 0 && n->nargs >= 2) {
                                        EStr tgt = emit_expr(em, n->args[0]);
                                        /* two shaped objects: the static per-shape helper copies
                                         * src's fields straight into tgt's struct (mutates and
                                         * returns tgt), which is what JS Object.assign does. */
                                        if (n->nargs == 2) {
                                            EStr src = emit_expr(em, n->args[1]);
                                            if (tgt.type == CT_OBJ && src.type == CT_OBJ && tgt.struct_name && src.struct_name) {
                                                emit_assign_helper(em, src.struct_name, tgt.struct_name);
                                                Buf ab; b_init(&ab);
                                                b_putf(&ab, "%s_into_%s(%s, %s)", src.struct_name, tgt.struct_name, tgt.code, src.code);
                                                return estr(ab.s, CT_ARR, 0, 1, NULL);
                                            }
                                        }
                                        /* fallback (3+ sources, or a non-shaped target): build a
                                         * fresh dynamic object and copy each statically-shaped
                                         * source's fields in order (later sources win); boxed
                                         * sources are skipped (their shape is unknown here). */
                                        if (tgt.type == CT_OBJ && tgt.struct_name) {
                                            const char *cn = tmp_name(em, "__asg");
                                            Buf ab; b_init(&ab);
                                            b_putf(&ab, "mochi_val %s = cmochi_undefined(\"assign\");", cn);
                                            e_preline(em, ab.s); free(ab.s);
                                            for (int ai = 1; ai < n->nargs; ai++) {
                                                EStr src = emit_expr(em, n->args[ai]);
                                                if (src.type != CT_OBJ || !src.struct_name) continue;
                                                for (int f = 0; f < 64; f++) {
                                                    const char *fn = cmc_struct_field_name_n(src.struct_name, f);
                                                    if (!fn) break;
                                                    Buf fx; b_init(&fx);
                                                    b_putf(&fx, "%s->%s", src.code, cmc_field_ident(fn));
                                                    char *bx = dk_box(cmc_struct_field_kind(src.struct_name, fn), fx.s);
                                                    Buf set; b_init(&set);
                                                    b_putf(&set, "mochi_val_set(%s, \"%s\", %s);", cn, fn, bx);
                                                    e_preline(em, set.s);
                                                    free(set.s); free(bx); free(fx.s);
                                                }
                                            }
                                            return estr(cn, CT_MOCHI_VAL, 0, 0, NULL);
                                        }
                                        fprintf(stderr, "cmochi: warning: Object.assign target is not a shaped object\n");
                                        return estr("0", CT_UNKNOWN, 0, 0, NULL);
                                    }
                                    if (strcmp(prop, "keys") == 0 || strcmp(prop, "values") == 0 ||
                                        strcmp(prop, "entries") == 0) {
                                        EStr a = emit_expr(em, n->args[0]);
                                        if (a.struct_name) {
                                            ensure_keys_helpers(em, a.struct_name);
                                            Buf kb; b_init(&kb);
                                            b_putf(&kb, "%s_%s(%s)", a.struct_name, prop, a.code);
                                            return estr(kb.s, CT_ARR, 0, 1, NULL);
                                        }
                                        if (a.type == CT_ARR) {
                                            Buf kb; b_init(&kb);
                                            b_putf(&kb, "mochi_array_entries(%s)", a.code);
                                            return estr(kb.s, CT_ARR, 0, 1, NULL);
                                        }
                                    }
                                }
                                /* Object.defineProperty(o, key, desc) — data or
                                 * accessor descriptor on a statically-shaped
                                 * object. Data descriptors write into the
                                 * overflow map via the shape's _set helper;
                                 * accessor descriptors stash the getter/setter
                                 * under "#get:key"/"#set:key" so the _get/_set
                                 * helpers can invoke them with `this` bound. */
                                if (m->obj && m->obj->kind == N_IDENT && m->obj->name &&
                                    !strcmp(m->obj->name, "Object") && !strcmp(prop, "defineProperty") &&
                                    n->nargs == 3) {
                                    const char *key = kfold(em, n->args[1]);
                                    CmcNode *desc = n->args[2];
                                    if (key && desc && desc->kind == N_OBJ) {
                                        EStr tgt = emit_expr(em, n->args[0]);
                                        if (tgt.type == CT_OBJ && tgt.struct_name) {
                                            CmcNode *datav = NULL, *getv = NULL, *setv = NULL;
                                            for (int pi = 0; pi < desc->nprops; pi++) {
                                                if (!desc->props[pi].key || desc->props[pi].spread) continue;
                                                if (!strcmp(desc->props[pi].key, "value")) datav = desc->props[pi].value;
                                                else if (!strcmp(desc->props[pi].key, "get")) getv = desc->props[pi].value;
                                                else if (!strcmp(desc->props[pi].key, "set")) setv = desc->props[pi].value;
                                            }
                                            ensure_dk_helpers(em, tgt.struct_name);
                                            if (datav) {
                                                EStr v = emit_expr(em, datav);
                                                Buf b; b_init(&b);
                                                char *bv = dk_box(v.type, v.code);
                                                b_putf(&b, "(%s_set(%s, \"%s\", %s), mochi_obj_box(%s))",
                                                       tgt.struct_name, tgt.code, key, bv, tgt.code);
                                                free(bv);
                                                return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
                                            }
                                            if (getv || setv) {
                                                Buf b; b_init(&b);
                                                b_put(&b, "(");
                                                if (getv) {
                                                    EStr g = emit_expr(em, getv);
                                                    char *gb = dk_box(g.type, g.code);
                                                    b_putf(&b, "%s_set(%s, \"#get:%s\", %s), ",
                                                           tgt.struct_name, tgt.code, key, gb);
                                                    free(gb);
                                                }
                                                if (setv) {
                                                    EStr s2 = emit_expr(em, setv);
                                                    char *sb = dk_box(s2.type, s2.code);
                                                    b_putf(&b, "%s_set(%s, \"#set:%s\", %s), ",
                                                           tgt.struct_name, tgt.code, key, sb);
                                                    free(sb);
                                                }
                                                b_putf(&b, "mochi_obj_box(%s))", tgt.code);
                                                return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
                                            }
                                        }
                                    }
                                }
                                if (m->obj && m->obj->kind == N_IDENT && m->obj->name &&
                                    !strcmp(m->obj->name, "JSON") && !strcmp(prop, "parse") && n->nargs == 1) {
            Buf s; b_init(&s);
            EStr a = emit_expr(em, n->args[0]);
            co_str(em, &s, a);
            Buf j; b_init(&j);
            b_putf(&j, "mochi_obj_box(mochi_json_parse(%s))", s.s);
            free(s.s);
            return estr(j.s, CT_MOCHI_VAL, 0, 0, NULL);
        }
        if (m->obj && m->obj->kind == N_IDENT && m->obj->name &&
            !strcmp(m->obj->name, "JSON") && !strcmp(prop, "stringify") && n->nargs == 1) {
            EStr a = emit_expr(em, n->args[0]);
            Buf j; b_init(&j);
            if (a.type == CT_OBJ && a.struct_name) b_putf(&j, "%s_json(%s)", a.struct_name, a.code);
            else {
                Buf av; b_init(&av);
                co_box(&av, a);
                b_putf(&j, "mochi_val_json(%s)", av.s);
                free(av.s);
            }
            return estr(j.s, CT_STR, 1, 1, NULL);
        }
        if (!strcmp(prop, "json") && n->nargs == 1) {
            EStr a = emit_expr(em, n->args[0]);
            if (a.type == CT_OBJ && a.struct_name) {
                Buf jb; b_init(&jb);
                b_putf(&jb, "%s_json(%s)", a.struct_name, a.code);
                return estr(jb.s, CT_STR, 1, 1, NULL);
            }
        }
        /* a computed member call (arr[i](...)) is a call through the element
         * value, not a method call — handled as a stored-function call below */
        if (m->computed || !m->prop || !m->prop->name) {
            EStr elem = emit_member(em, m);
            return emit_stored_fn_call(em, n, elem);
        }
        /* Number.* statics: the emitter has no Number module, so the receiver used
         * to lower to `cmochi_undefined("Number")` and the call returned
         * undefined. Lower the known statics directly. */
        if (m->obj->kind == N_IDENT && strcmp(m->obj->name, "Number") == 0) {
            EStr a0; Buf nb; b_init(&nb);
            if (n->nargs > 0) { a0 = emit_expr(em, n->args[0]); co_num(em, &nb, a0); }
            else { a0 = estr("0", CT_DOUBLE, 0, 0, NULL); b_put(&nb, "0"); }
            Buf b; b_init(&b);
            if (strcmp(prop, "isInteger") == 0) {
                /* NOTE: the double cast is mandatory - this MinGW gcc traps
                 * (SIGILL) on isnan() with an int-typed argument. */
                b_putf(&b, "(!isnan((double)(%s)) && ((double)(%s)) == floor((double)(%s)))",
                       nb.s, nb.s, nb.s);
                free(nb.s);
                return estr(b.s, CT_BOOL, 0, 0, NULL);
            }
            if (strcmp(prop, "isFinite") == 0) {
                b_putf(&b, "(!isnan((double)(%s)) && isfinite((double)(%s)))", nb.s, nb.s);
                free(nb.s);
                return estr(b.s, CT_BOOL, 0, 0, NULL);
            }
            if (strcmp(prop, "isNaN") == 0) {
                b_putf(&b, "isnan((double)(%s))", nb.s);
                free(nb.s);
                return estr(b.s, CT_BOOL, 0, 0, NULL);
            }
            free(nb.s);
        }
        if (m->obj->kind == N_IDENT && strcmp(m->obj->name, "Math") == 0) {
            EStr *args = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
            for (int i = 0; i < n->nargs; i++) args[i] = emit_expr(em, n->args[i]);
            Buf b; b_init(&b);
            CmcType t = CT_DOUBLE;
            if (strcmp(prop, "abs") == 0) {
                Buf a0; b_init(&a0); co_num(em, &a0, args[0]);
                b_putf(&b, "fabs(%s)", a0.s); free(a0.s);
            }
            else if (strcmp(prop, "floor") == 0) { Buf a0; b_init(&a0); co_num(em, &a0, args[0]); b_putf(&b, "floor(%s)", a0.s); free(a0.s); }
            else if (strcmp(prop, "ceil") == 0) { Buf a0; b_init(&a0); co_num(em, &a0, args[0]); b_putf(&b, "ceil(%s)", a0.s); free(a0.s); }
            else if (strcmp(prop, "round") == 0) { Buf a0; b_init(&a0); co_num(em, &a0, args[0]); b_putf(&b, "round(%s)", a0.s); free(a0.s); }
            else if (strcmp(prop, "sqrt") == 0) { Buf a0; b_init(&a0); co_num(em, &a0, args[0]); b_putf(&b, "sqrt(%s)", a0.s); free(a0.s); }
            else if (strcmp(prop, "hypot") == 0 && n->nargs == 2) {
                Buf a0, a1; b_init(&a0); b_init(&a1);
                co_num(em, &a0, args[0]); co_num(em, &a1, args[1]);
                b_putf(&b, "sqrt((%s) * (%s) + (%s) * (%s))", a0.s, a0.s, a1.s, a1.s);
                free(a0.s); free(a1.s);
            }
            else if (strcmp(prop, "pow") == 0) { Buf a0, a1; b_init(&a0); b_init(&a1); co_num(em, &a0, args[0]); co_num(em, &a1, args[1]); b_putf(&b, "pow(%s, %s)", a0.s, a1.s); free(a0.s); free(a1.s); }
            else if ((strcmp(prop, "min") == 0 || strcmp(prop, "max") == 0) && n->nargs > 0) {
                const char *fn = strcmp(prop, "max") == 0 ? "fmax" : "fmin";
                Buf cur; b_init(&cur); b_put(&cur, args[0].code);
                for (int i = 1; i < n->nargs; i++) {
                    Buf next; b_init(&next);
                    b_putf(&next, "%s(%s, %s)", fn, cur.s, args[i].code);
                    free(cur.s); cur = next;
                }
                b_put(&b, cur.s);
                free(cur.s);
            }
            else if (strcmp(prop, "random") == 0) b_put(&b, "mochi_rand01()");
            else if (strcmp(prop, "sign") == 0) { t = CT_INT; b_putf(&b, "(((%s) > 0) - ((%s) < 0))", args[0].code, args[0].code); }
            else if (strcmp(prop, "trunc") == 0) b_putf(&b, "trunc(%s)", args[0].code);
            else b_putf(&b, "0");
            free(args);
            return estr(b.s, t, 0, 0, NULL);
        }
        if (o.struct_name && !strcmp(o.struct_name, "RegExp") && strcmp(prop, "test") == 0 && n->nargs >= 1) {
            EStr a = emit_expr(em, n->args[0]);
            Buf ab, tb; b_init(&ab); b_init(&tb); co_str(em, &ab, a);
            b_putf(&tb, "mochi_regex_test(%s, %s)", o.code, ab.s);
            free(ab.s);
            return estr(tb.s, CT_BOOL, 0, 0, NULL);
        }
        if (o.type == CT_STR && n->nargs >= 1 && strcmp(prop, "match") == 0) {
            EStr pat = emit_expr(em, n->args[0]);
            Buf pats, rb; b_init(&pats); b_init(&rb);
            if (pat.struct_name && !strcmp(pat.struct_name, "RegExp"))
                b_putf(&pats, "mochi_regex_pattern(%s)", pat.code);
            else
                co_str(em, &pats, pat);
            b_putf(&rb, "mochi_regex_match(%s, %s)", o.code, pats.s);
                        free(pats.s);
                        return estr(rb.s, CT_ARR, 0, 0, NULL);
                    }
                    /* numeric receiver + Number.prototype.toFixed: a double has no struct
                     * fields, so the member path cannot emit `x->toFixed`. Lower straight
                     * to the C helper (no boxing, no dynamic dispatch). */
                    if ((o.type == CT_DOUBLE || o.type == CT_INT || o.type == CT_INT64)
                                && strcmp(prop, "toFixed") == 0) {
                        Buf nb; b_init(&nb); co_num(em, &nb, o);
                        Buf dg; b_init(&dg);
                        if (n->nargs > 0) {
                            EStr a = emit_expr(em, n->args[0]);
                            Buf ab; b_init(&ab); co_num(em, &ab, a);
                            b_put(&dg, ab.s); free(ab.s);
                        } else b_put(&dg, "0");
                        Buf b; b_init(&b);
                                                b_putf(&b, "mochi_num_fixed(%s, (int)(%s))", nb.s, dg.s);
                                                free(nb.s); free(dg.s);
                                                return estr(b.s, CT_STR, 0, 1, NULL);
                                            }
                                            /* numeric receiver + Number.prototype.toString(radix) */
                                            if ((o.type == CT_DOUBLE || o.type == CT_INT || o.type == CT_INT64)
                                                        && strcmp(prop, "toString") == 0) {
                                                Buf nb; b_init(&nb); co_num(em, &nb, o);
                                                Buf rd; b_init(&rd);
                                                if (n->nargs > 0) {
                                                    EStr a = emit_expr(em, n->args[0]);
                                                    Buf ab; b_init(&ab); co_num(em, &ab, a);
                                                    b_put(&rd, ab.s); free(ab.s);
                                                } else b_put(&rd, "10");
                                                Buf b; b_init(&b);
                                                b_putf(&b, "mochi_num_tostring_radix(%s, (int)(%s))", nb.s, rd.s);
                                                free(nb.s); free(rd.s);
                                                return estr(b.s, CT_STR, 0, 1, NULL);
                                            }
        if (o.type == CT_STR && n->nargs >= 2 && strcmp(prop, "replace") == 0) {
                    EStr pat = emit_expr(em, n->args[0]);
                    EStr rep = emit_expr(em, n->args[1]);
                    Buf pats, reps, rb; b_init(&pats); b_init(&reps); b_init(&rb);
                    if (pat.struct_name && !strcmp(pat.struct_name, "RegExp")) {
                        /* RegExp.replace: first regex match, $1..$9 group expansion */
                        b_putf(&pats, "mochi_regex_pattern(%s)", pat.code);
                        co_str(em, &reps, rep);
                        b_putf(&rb, "mochi_regex_replace(%s, %s, %s)", o.code, pats.s, reps.s);
                    } else {
                        /* string pattern: JS replace only swaps the FIRST occurrence */
                        co_str(em, &pats, pat);
                        co_str(em, &reps, rep);
                        b_putf(&rb, "mochi_replace_first(%s, %s, %s)", o.code, pats.s, reps.s);
                    }
                    free(pats.s); free(reps.s);
                    return estr(rb.s, CT_STR, 0, 0, NULL);
                }
        if (o.type == CT_OBJ && o.struct_name && !strcmp(o.struct_name, "CmcModule")) {
            Buf key, argv, self; b_init(&key); b_init(&argv); b_init(&self);
            b_putf(&self, "mochi_obj_box(%s)", o.code);
            c_lit(&key, prop);
            if (n->nargs == 0) b_put(&argv, "(mochi_val *)0");
            else {
                b_put(&argv, "(mochi_val[]){");
                for (int i = 0; i < n->nargs; i++) {
                    EStr a = emit_expr(em, n->args[i]);
                    if (i) b_put(&argv, ", ");
                    co_box(&argv, a);
                }
                b_put(&argv, "}");
            }
            Buf b; b_init(&b);
            b_putf(&b, "mochi_dyn_call(%s, %s, %d, %s)", self.s, key.s, n->nargs, argv.s);
            free(key.s); free(argv.s); free(self.s);
            return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
        }
        if (o.struct_name && !strcmp(o.struct_name, "CmcModule")) {
            Buf key, argv; b_init(&key); b_init(&argv);
            c_lit(&key, prop);
            if (n->nargs == 0) b_put(&argv, "(mochi_val *)0");
            else {
                b_put(&argv, "(mochi_val[]){");
                for (int i = 0; i < n->nargs; i++) {
                    EStr a = emit_expr(em, n->args[i]);
                    if (i) b_put(&argv, ", ");
                    co_box(&argv, a);
                }
                b_put(&argv, "}");
            }
            Buf b; b_init(&b);
            b_putf(&b, "mochi_module_call(%s, %s, %d, %s)", o.code, key.s, n->nargs, argv.s);
            free(key.s); free(argv.s);
            return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
        }
        /* inline higher-order array methods BEFORE the callback arrow is
         * emitted as a standalone boxed function with default int params. */
        if (o.type == CT_ARR && n->nargs >= 1 && n->args[0]->kind == N_ARROW &&
            (strcmp(prop, "map") == 0 || strcmp(prop, "filter") == 0 ||
             strcmp(prop, "reduce") == 0 || strcmp(prop, "forEach") == 0 ||
             strcmp(prop, "some") == 0 || strcmp(prop, "every") == 0 ||
                          strcmp(prop, "find") == 0 || strcmp(prop, "findIndex") == 0 || strcmp(prop, "flatMap") == 0)) {
                         return emit_arr_higher(em, n, prop, o);
                    }
                    /* object shorthand method call: inline the lifted static fn */
                    if (o.struct_name) {
                        for (int mi = 0; mi < em->m_n; mi++) {
                if (em->m_shape[mi] && shape_is_same_or_base(em, o.struct_name, em->m_shape[mi]) && strcmp(em->m_field[mi], prop) == 0) {
                    Buf mb; b_init(&mb);
                    if (!em->m_guarded[mi]) {
                        /* class method: `this` (the object) is the first argument */
                        if (strcmp(em->m_shape[mi], o.struct_name) != 0)
                            b_putf(&mb, "%s((struct %s *)%s", em->m_fn[mi], em->m_shape[mi], o.code);
                        else
                            b_putf(&mb, "%s(%s", em->m_fn[mi], o.code);
                        int mspread = has_call_spread(n);
                        const char *mcargs = NULL;
                        if (mspread) {
                            EStr *margs = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
                            for (int i = 0; i < n->nargs; i++) margs[i] = emit_expr(em, n->args[i]);
                            mcargs = build_call_arg_array(em, n, margs);
                            free(margs);
                        }
                        int np_ = em->m_nparams[mi];
                        for (int i = 0; i < np_; i++) {
                            b_put(&mb, ", ");
                            if (mspread) {
                                CmcType pt = CT_DOUBLE;
                                CmcNode *mn = em->m_node[mi];
                                if (mn && i < mn->nparams && mn->params[i])
                                    pt = infer_param_type_lite(em, mn, mn->params[i]->name);
                                emit_cargs_arg(&mb, mcargs, i, pt);
                            } else if (i < n->nargs) {
                                EStr ae = emit_expr(em, n->args[i]);
                                if (ae.type == CT_STR) co_str(em, &mb, ae);
                                else co_num(em, &mb, ae);
                            } else b_put(&mb, "0");
                        }
                        b_put(&mb, ")");
                        EStr r = estr(mb.s, em->m_ret[mi], 0, 0,
                                      em->m_ret[mi] == CT_OBJ ? em->m_shape[mi] : NULL);
                        return r;
                    }
                    b_putf(&mb, "%s(", em->m_fn[mi]);
                    CmcNode *mfn = em->m_node[mi];
                    int np_ = mfn && mfn->nparams ? mfn->nparams : 0;
                    for (int i = 0; i < np_; i++) {
                        if (i) b_put(&mb, ", ");
                        CmcType pt = CT_DOUBLE;
                        if (mfn && i < mfn->nparams && mfn->params[i] && mfn->params[i]->kind == N_IDENT) {
                            const char *pn = mfn->params[i]->name;
                            pt = infer_param_type_lite(em, mfn, pn);
                            if (pt == CT_INT && (em->m_ret[mi] == CT_MOCHI_VAL || expr_param_nullish(mfn->body, pn))) pt = CT_MOCHI_VAL;
                        }
                        if (i < n->nargs) {
                            EStr ae = emit_expr(em, n->args[i]);
                            b_put(&mb, "1, "); /* arg present -> has_X=1 */
                            if (pt == CT_MOCHI_VAL) {
                                if (ae.type == CT_MOCHI_VAL) b_put(&mb, ae.code);
                                else { Buf bx; b_init(&bx); co_box(&bx, ae); b_put(&mb, bx.s); free(bx.s); }
                            }
                            else if (ae.type == CT_STR) co_str(em, &mb, ae);
                            else co_num(em, &mb, ae);
                        } else {
                            b_put(&mb, "0, ");
                            if (pt == CT_MOCHI_VAL) b_put(&mb, "mochi_undef()");
                            else b_put(&mb, "0");
                        }
                    }
                    b_put(&mb, ")");
                    if (em->m_is_method[mi]) {
                        /* shorthand `m(){}`: bind `this` = receiver for the call. The
                         * direct `__shim_fn(...)` path bypasses mochi_val_call_method,
                         * so without this push/pop `mochi_this()` inside the body reads
                         * an unset slot and `this.v` is undefined. Only push for real
                         * methods (dynamic this); a true arrow keeps lexical this. */
                        CmcType mrt = em->m_ret[mi] == CT_VOID ? CT_INT : em->m_ret[mi];
                        const char *ct = cmc_type_name(mrt);
                        Buf wb; b_init(&wb);
                        b_putf(&wb, "({ mochi_push_this(mochi_obj_box(%s)); %s __cmc_m = %s; mochi_pop_this(); __cmc_m; })",
                               o.code ? o.code : "0", ct, mb.s);
                        free(mb.s);
                        EStr r = estr(wb.s, mrt, 0, 0,
                                      em->m_ret[mi] == CT_OBJ ? em->m_shape[mi] : NULL);
                        return r;
                    }
                    EStr r = estr(mb.s, em->m_ret[mi] == CT_VOID ? CT_INT : em->m_ret[mi], 0, 0,
                                  em->m_ret[mi] == CT_OBJ ? em->m_shape[mi] : NULL);
                    return r;
                }
            }
        }
        if (o.type == CT_MOCHI_VAL) {
                    /* A dynamic value (array element, map value) can be a string or an
             * array at runtime — pick the family by method name. */
            static const char *arr_methods[] = {"push","pop","shift","unshift","splice",
                "sort","fill","flat","reverse","map","filter","reduce","forEach",
                "some","every","find","findIndex","join","toString",NULL};
            static const char *str_methods[] = {"trim","toUpperCase","toLowerCase",
                "charAt","charCodeAt","substring","substr","replace","replaceAll",
                "split","padStart","padEnd","repeat","startsWith","endsWith",NULL};
            static const char *ambig[] = {"slice","indexOf","lastIndexOf","includes",
                "concat","at",NULL};
            const char *o_code = o.code;
            int is_arr = 0, is_str = 0, is_amb = 0;
            for (int i = 0; arr_methods[i]; i++) if (!strcmp(prop, arr_methods[i])) is_arr = 1;
            for (int i = 0; str_methods[i]; i++) if (!strcmp(prop, str_methods[i])) is_str = 1;
            for (int i = 0; ambig[i]; i++) if (!strcmp(prop, ambig[i])) is_amb = 1;
            if (!is_arr && !is_str && !is_amb) {
                Buf key, argv; b_init(&key); b_init(&argv);
                c_lit(&key, prop);
                if (n->nargs == 0) b_put(&argv, "(mochi_val *)0");
                else {
                    b_put(&argv, "(mochi_val[]){");
                    for (int i = 0; i < n->nargs; i++) {
                        EStr a = emit_expr(em, n->args[i]);
                        if (i) b_put(&argv, ", ");
                        co_box(&argv, a);
                    }
                    b_put(&argv, "}");
                }
                Buf b; b_init(&b);
                b_putf(&b, "mochi_val_call_method(%s, %s, %d, %s)", o_code, key.s, n->nargs, argv.s);
                free(key.s); free(argv.s);
                return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
            }
            if (is_arr || (is_amb && 0)) {
                if (o.type == CT_MOCHI_VAL) {
                    char *ub = (char *)malloc(strlen(o_code) + 32);
                    sprintf(ub, "mochi_arr_or_empty(%s)", o_code);
                    o.code = ub;
                }
                o.type = CT_ARR;
            } else if (is_str) {
                char *ub = (char *)malloc(strlen(o_code) + 32);
                sprintf(ub, "mochi_str_or_empty(%s)", o_code);
                o.code = ub; o.type = CT_STR;
            } else if (is_amb && o.type == CT_MOCHI_VAL) {
                /* runtime dispatch: the receiver decides string vs array */
                Buf b; b_init(&b);
                EStr *a = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
                for (int i = 0; i < n->nargs; i++) a[i] = emit_expr(em, n->args[i]);
                if (!strcmp(prop, "slice")) {
                    Buf s0, e0; b_init(&s0); b_init(&e0);
                    co_num(em, &s0, n->nargs > 0 ? a[0] : estr("0", CT_INT, 0, 0, NULL));
                    b_putf(&e0, "mochi_val_length(%s)", o_code);
                    b_putf(&b, "mochi_dyn_slice(%s, %s, %s)", o_code, s0.s, e0.s);
                    free(s0.s); free(e0.s);
                } else if (!strcmp(prop, "indexOf")) {
                    Buf s0; b_init(&s0); co_str(em, &s0, a[0]);
                    b_putf(&b, "mochi_dyn_index_of(%s, %s)", o_code, s0.s); free(s0.s);
                    free(a);
                    return estr(b.s, CT_INT, 0, 0, NULL);
                } else if (!strcmp(prop, "lastIndexOf")) {
                    Buf s0; b_init(&s0); co_str(em, &s0, a[0]);
                    b_putf(&b, "mochi_dyn_last_index_of(%s, %s)", o_code, s0.s); free(s0.s);
                    free(a);
                    return estr(b.s, CT_INT, 0, 0, NULL);
                } else if (!strcmp(prop, "includes")) {
                    Buf s0; b_init(&s0); co_str(em, &s0, a[0]);
                    b_putf(&b, "mochi_dyn_includes(%s, %s)", o_code, s0.s); free(s0.s);
                    free(a);
                    return estr(b.s, CT_BOOL, 0, 0, NULL);
                } else if (!strcmp(prop, "at")) {
                    Buf i0; b_init(&i0); co_num(em, &i0, a[0]);
                    b_putf(&b, "mochi_dyn_at(%s, %s)", o_code, i0.s); free(i0.s);
                } else if (!strcmp(prop, "concat")) {
                    Buf oth; b_init(&oth); co_box(&oth, a[0]);
                    b_putf(&b, "mochi_dyn_concat(%s, %s)", o_code, oth.s); free(oth.s);
                }
                free(a);
                return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
            }
        }
        if (o.type == CT_ARR) {
            EStr *args = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
            for (int i = 0; i < n->nargs; i++) args[i] = emit_expr(em, n->args[i]);
            Buf b; b_init(&b);
            CmcType t = CT_INT;
            if (strcmp(prop, "push") == 0) {
                if (n->nargs > 0 && callee->obj && callee->obj->kind == N_IDENT) {
                    CmcSym *as = cmc_env_lookup(&em->env, callee->obj->name);
                    if (as && as->type == CT_ARR && as->elem_type == CT_UNKNOWN)
                        as->elem_type = args[0].type;
                }
                if (n->nargs == 0) b_putf(&b, "mochi_array_push(%s, mochi_undef())", o.code);
                else for (int i = 0; i < n->nargs; i++) {
                    if (i) b_put(&b, ", ");
                    Buf v; b_init(&v); co_box(&v, args[i]);
                    b_putf(&b, "mochi_array_push(%s, %s)", o.code, v.s);
                    free(v.s);
                }
            } else if (strcmp(prop, "pop") == 0) {
                b_putf(&b, "mochi_array_pop(%s)", o.code);
                t = CT_MOCHI_VAL;
            } else if (strcmp(prop, "join") == 0) {
                Buf s; b_init(&s);
                if (n->nargs) co_str(em, &s, args[0]);
                else b_put(&s, "\",\"");
                b_putf(&b, "mochi_array_join(%s, %s)", o.code, s.s);
                free(s.s);
                t = CT_STR;
            } else if (strcmp(prop, "length") == 0) {
                b_putf(&b, "(int)(%s%slen)", o.code, o.ptr ? "->" : ".");
            } else if (strcmp(prop, "indexOf") == 0) {
                            /* JS indexOf compares with === per element: a number keeps the
                             * fast path, anything non-numeric must be compared as a tagged
                             * value, never coerced (atof("two") would search for 0). */
                            if (n->nargs > 0 && cmc_is_numeric(args[0].type)) {
                                Buf v; b_init(&v); co_num(em, &v, args[0]);
                                b_putf(&b, "mochi_array_index_of(%s, %s)", o.code, v.s);
                                free(v.s);
                            } else {
                                Buf v; b_init(&v); co_box(&v, args[0]);
                                b_putf(&b, "mochi_array_index_of_val(%s, %s)", o.code, v.s);
                                free(v.s);
                            }
                        } else if (strcmp(prop, "includes") == 0) {
                            if (n->nargs > 0 && cmc_is_numeric(args[0].type)) {
                                Buf v; b_init(&v); co_num(em, &v, args[0]);
                                b_putf(&b, "mochi_array_includes(%s, %s)", o.code, v.s);
                                free(v.s);
                            } else {
                                Buf v; b_init(&v); co_box(&v, args[0]);
                                b_putf(&b, "mochi_array_includes_val(%s, %s)", o.code, v.s);
                                free(v.s);
                            }
                            t = CT_BOOL;
            } else if (strcmp(prop, "slice") == 0) {
                Buf stv; b_init(&stv);
                if (n->nargs > 0) co_int(&stv, args[0]); else b_put(&stv, "0");
                Buf endv; b_init(&endv);
                if (n->nargs > 1) b_putf(&endv, "%s", args[1].code);
                else b_putf(&endv, "(%s)->len", o.code);
                b_putf(&b, "mochi_array_slice(%s, %s, %s)", o.code, stv.s, endv.s);
                free(stv.s); free(endv.s);
                t = CT_ARR;
            } else if (strcmp(prop, "splice") == 0) {
                Buf stv; b_init(&stv);
                if (n->nargs > 0) co_int(&stv, args[0]); else b_put(&stv, "0");
                Buf delv; b_init(&delv);
                if (n->nargs > 1) co_int(&delv, args[1]);
                else b_putf(&delv, "(%s)->len - (%s)", o.code, stv.s);
                if (n->nargs > 2) {
                    const char *ins = tmp_name(em, "ins");
                    Buf mk; b_init(&mk);
                    b_putf(&mk, "mochi_array *%s = mochi_array_new();", ins);
                    e_preline(em, mk.s); free(mk.s);
                    for (int i = 2; i < n->nargs; i++) {
                        Buf v; b_init(&v); co_box(&v, args[i]);
                        Buf push; b_init(&push);
                        b_putf(&push, "mochi_array_push(%s, %s);", ins, v.s);
                        e_preline(em, push.s); free(push.s); free(v.s);
                    }
                    b_putf(&b, "mochi_array_splice(%s, %s, %s, %s)", o.code, stv.s, delv.s, ins);
                } else {
                    b_putf(&b, "mochi_array_splice(%s, %s, %s, NULL)", o.code, stv.s, delv.s);
                }
                free(stv.s); free(delv.s);
                t = CT_ARR;
            } else if (strcmp(prop, "shift") == 0) {
                b_putf(&b, "mochi_array_shift(%s)", o.code);
                t = CT_MOCHI_VAL;
            } else if (strcmp(prop, "unshift") == 0 && n->nargs == 1) {
                Buf v; b_init(&v); co_box(&v, args[0]);
                b_putf(&b, "mochi_array_unshift(%s, %s)", o.code, v.s);
                free(v.s);
                t = CT_ARR;
            } else if (strcmp(prop, "concat") == 0) {
                b_putf(&b, "mochi_array_concat(%s, %s)", o.code, args[0].code);
                t = CT_ARR;
            } else if (strcmp(prop, "sort") == 0) {
                b_putf(&b, "mochi_array_sort(%s)", o.code);
                t = CT_ARR;
            } else if (strcmp(prop, "fill") == 0) {
                Buf v; b_init(&v); co_box(&v, args[0]);
                Buf st; b_init(&st);
                if (n->nargs > 1) { co_int(&st, args[1]); } else b_put(&st, "0");
                Buf en; b_init(&en);
                if (n->nargs > 2) { co_int(&en, args[2]); } else b_putf(&en, "(%s)->len", o.code);
                b_putf(&b, "mochi_array_fill(%s, %s, %s, %s)", o.code, v.s, st.s, en.s);
                free(v.s); free(st.s); free(en.s);
                t = CT_ARR;
            } else if (strcmp(prop, "at") == 0) {
                Buf i; b_init(&i); co_int(&i, args[0]);
                b_putf(&b, "mochi_array_at(%s, %s)", o.code, i.s);
                free(i.s);
                t = CT_MOCHI_VAL;
            } else if (strcmp(prop, "flat") == 0) {
                /* JS Array.prototype.flat(depth): default 1, Infinity = flatten
                 * completely. The runtime takes an explicit depth. */
                int deep = 0;
                                if (n->nargs > 0 && n->args[0]) {
                                    CmcNode *d = n->args[0];
                                    if (d->kind == N_IDENT && strcmp(d->name, "Infinity") == 0) deep = 1;
                                    else if (d->kind == N_MEMBER && d->obj && d->obj->kind == N_IDENT &&
                                             d->prop && d->prop->kind == N_IDENT &&
                                             strcmp(d->obj->name, "Number") == 0 &&
                                             (strcmp(d->prop->name, "POSITIVE_INFINITY") == 0 ||
                                              strcmp(d->prop->name, "Infinity") == 0)) deep = 1;
                                }
                                if (deep) b_putf(&b, "mochi_array_flat_depth(%s, 1000)", o.code);
                                else if (n->nargs > 0 && n->args[0]) {
                                    EStr d = emit_expr(em, n->args[0]);
                                    b_putf(&b, "mochi_array_flat_depth(%s, (int)(%s))", o.code, d.code);
                                    free(d.code);
                                } else b_putf(&b, "mochi_array_flat(%s)", o.code);
                t = CT_ARR;
            } else if (strcmp(prop, "lastIndexOf") == 0) {
                Buf v; b_init(&v); co_num(em, &v, args[0]);
                b_putf(&b, "mochi_array_last_index_of(%s, %s)", o.code, v.s);
                free(v.s);
                t = CT_INT;
            } else if (strcmp(prop, "reverse") == 0) {
                b_putf(&b, "mochi_array_reverse(%s)", o.code);
                t = CT_ARR;
            } else if (strcmp(prop, "map") == 0 || strcmp(prop, "filter") == 0 ||
                                   strcmp(prop, "reduce") == 0 || strcmp(prop, "forEach") == 0 ||
                                   strcmp(prop, "some") == 0 || strcmp(prop, "every") == 0 ||
                                   strcmp(prop, "find") == 0 || strcmp(prop, "flatMap") == 0) {
                            EStr r = emit_arr_higher(em, n, prop, o);
                free(args);
                return r;
            } else b_putf(&b, "0");
            free(args);
            return estr(b.s, t, 0, t == CT_STR ? 1 : 0, NULL);
        }
        if (o.type == CT_MOCHI_VAL) {
            /* a string boxed in a dynamic value (array element, map value) */
            char *ub = (char *)malloc(strlen(o.code) + 32);
            sprintf(ub, "mochi_str_or_empty(%s)", o.code);
            o.code = ub; o.type = CT_STR;
        }
        if (o.type == CT_STR) {
            EStr *args = (EStr *)malloc(sizeof(EStr) * (n->nargs ? n->nargs : 1));
            for (int i = 0; i < n->nargs; i++) args[i] = emit_expr(em, n->args[i]);
            Buf b; b_init(&b);
            CmcType t = CT_STR;
            if (strcmp(prop, "toUpperCase") == 0) b_putf(&b, "mochi_toupper(%s)", o.code);
            else if (strcmp(prop, "toLowerCase") == 0) b_putf(&b, "mochi_tolower(%s)", o.code);
            else if (strcmp(prop, "charAt") == 0) b_putf(&b, "mochi_char_at(%s, %s)", o.code, args[0].code);
            else if (strcmp(prop, "substring") == 0) {
                Buf sub; b_init(&sub);
                if (n->nargs > 1) b_put(&sub, args[1].code);
                else b_putf(&sub, "(int)strlen(%s)", o.code);
                b_putf(&b, "mochi_substring(%s, %s, %s)", o.code, args[0].code, sub.s);
                free(sub.s);
            }
            else if (strcmp(prop, "substr") == 0)
                b_putf(&b, "mochi_substr(%s, %s, %s)", o.code, args[0].code, n->nargs > 1 ? args[1].code : "-1");
            else if (strcmp(prop, "replaceAll") == 0)
                b_putf(&b, "mochi_replace_all(%s, %s, %s)", o.code, args[0].code, args[1].code);
            else if (strcmp(prop, "lastIndexOf") == 0) {
                b_putf(&b, "mochi_str_last_index_of(%s, %s)", o.code, args[0].code);
                t = CT_INT;
            } else if (strcmp(prop, "charCodeAt") == 0) {
                b_putf(&b, "mochi_char_code_at(%s, %s)", o.code, args[0].code);
                                t = CT_DOUBLE;   /* JS: a Number (NaN out of range), not an int */
            } else if (strcmp(prop, "at") == 0) {
                b_putf(&b, "mochi_str_at(%s, %s)", o.code, args[0].code);
            } else if (strcmp(prop, "concat") == 0) {
                /* variadic: fold left with concat2 */
                Buf acc; b_init(&acc); b_put(&acc, o.code);
                for (int i = 0; i < n->nargs; i++) {
                    Buf av; b_init(&av); co_str(em, &av, args[i]);
                    Buf nx; b_init(&nx);
                    b_putf(&nx, "mochi_str_concat2(%s, %s)", acc.s, av.s);
                    free(acc.s); acc = nx; free(av.s);
                }
                b_putf(&b, "%s", acc.s); free(acc.s);
            }
            else if (strcmp(prop, "indexOf") == 0) {
                b_putf(&b, "mochi_index_of(%s, %s, %s)", o.code, args[0].code, n->nargs > 1 ? args[1].code : "0");
                t = CT_INT;
            }
            else if (strcmp(prop, "trim") == 0) b_putf(&b, "mochi_trim(%s)", o.code);
            else if (strcmp(prop, "includes") == 0) { em->need_string = 1; b_putf(&b, "mochi_includes(%s, %s)", o.code, args[0].code); t = CT_BOOL; }
            else if (strcmp(prop, "startsWith") == 0) { b_putf(&b, "mochi_starts_with(%s, %s)", o.code, args[0].code); t = CT_BOOL; }
            else if (strcmp(prop, "endsWith") == 0) { b_putf(&b, "mochi_ends_with(%s, %s)", o.code, args[0].code); t = CT_BOOL; }
            else if (strcmp(prop, "slice") == 0) b_putf(&b, "mochi_slice(%s, %s, %s)", o.code, args[0].code, n->nargs > 1 ? args[1].code : "1000000");
            else if (strcmp(prop, "repeat") == 0) b_putf(&b, "mochi_repeat(%s, %s)", o.code, args[0].code);
            else if (strcmp(prop, "replace") == 0) b_putf(&b, "mochi_replace(%s, %s, %s)", o.code, args[0].code, args[1].code);
            else if (strcmp(prop, "split") == 0) {
                if (args[0].struct_name && !strcmp(args[0].struct_name, "RegExp")) {
                    /* regex split: every match is a separator */
                    b_putf(&b, "mochi_regex_split(%s, %s)", args[0].code, o.code);
                    t = CT_ARR;
                } else if (n->nargs > 1) {
                    Buf lim; b_init(&lim); co_num(em, &lim, args[1]);
                    b_putf(&b, "mochi_split_limit(%s, %s, (int)%s)", o.code, args[0].code, lim.s);
                    free(lim.s);
                } else b_putf(&b, "mochi_split(%s, %s)", o.code, args[0].code);
                t = CT_ARR;
            }
            else if (strcmp(prop, "padStart") == 0) {
            Buf ln, fl; b_init(&ln); b_init(&fl);
            co_num(em, &ln, args[0]);
            co_str(em, &fl, n->nargs > 1 ? args[1] : estr("0", CT_STR, 0, 1, NULL));
            b_putf(&b, "mochi_pad_start(%s, (int)%s, %s)", o.code, ln.s, fl.s);
            free(ln.s); free(fl.s);
            } else if (strcmp(prop, "padEnd") == 0) {
            Buf ln, fl; b_init(&ln); b_init(&fl);
            co_num(em, &ln, args[0]);
            co_str(em, &fl, n->nargs > 1 ? args[1] : estr("0", CT_STR, 0, 1, NULL));
            b_putf(&b, "mochi_pad_end(%s, (int)%s, %s)", o.code, ln.s, fl.s);
            free(ln.s); free(fl.s);
            } else b_putf(&b, "%s", o.code);
            free(args);
            return estr(b.s, t, 0, (t == CT_STR || t == CT_ARR) ? 1 : 0, NULL);
        }
        if (o.type == CT_OBJ && o.struct_name) {
            Buf b; b_init(&b);
            member_base(em, &b, o);
            b_put(&b, prop);
            b_put(&b, "(");
            for (int i = 0; i < n->nargs; i++) {
                EStr a = emit_expr(em, n->args[i]);
                if (i) b_put(&b, ", ");
                co_num(em, &b, a);
            }
            b_put(&b, ")");
            return estr(b.s, CT_UNKNOWN, 0, 0, NULL);
        }
        Buf b; b_init(&b);
        member_base(em, &b, o);
        b_putf(&b, "%s(", prop);
        for (int i = 0; i < n->nargs; i++) {
            EStr a = emit_expr(em, n->args[i]);
            if (i) b_put(&b, ", ");
            co_num(em, &b, a);
        }
        b_put(&b, ")");
        return estr(b.s, CT_UNKNOWN, 0, 0, NULL);
    }
    EStr c = emit_expr(em, callee);
    Buf b; b_init(&b);
    b_putf(&b, "%s(", c.code);
    for (int i = 0; i < n->nargs; i++) {
        EStr a = emit_expr(em, n->args[i]);
        if (i) b_put(&b, ", ");
        co_num(em, &b, a);
    }
    b_put(&b, ")");
    return estr(b.s, CT_UNKNOWN, 0, 0, NULL);
}

EStr emit_expr(Emit *em, CmcNode *n) {
    if (!n) return estr("0", CT_NULL, 0, 0, NULL);
    switch (n->kind) {
        case N_NUM: case N_BIGINT: case N_STR: case N_BOOL:
        case N_NULL: case N_UNDEF: return emit_literal(em, n);
        case N_IDENT: return emit_ident(em, n);
        case N_YIELD: {
            EStr v = n->lhs ? emit_expr(em, n->lhs) : estr("mochi_undef()", CT_MOCHI_VAL, 0, 0, NULL);
            Buf b; b_init(&b);
            if (em->gen_values) {
                Buf bx; b_init(&bx); co_box(&bx, v);
                b_putf(&b, "mochi_array_push(%s, %s);", em->gen_values, bx.s);
                free(bx.s);
            } else b_put(&b, ";");
            e_preline(em, b.s);
            free(b.s);
            return estr("mochi_undef()", CT_MOCHI_VAL, 0, 0, NULL);
        }
        case N_MEMBER: return emit_member(em, n);
        case N_BIN: return emit_bin(em, n);
        case N_UNARY: return emit_unary(em, n);
        case N_ASSIGN: return emit_assign(em, n);
        case N_UPDATE: return emit_update(em, n);
        case N_COND: return emit_cond(em, n);
        case N_ARR: return emit_array(em, n);
        case N_OBJ: return emit_object(em, n);
        case N_TEMPLATE: return emit_template(em, n);
        case N_CALL: return emit_call(em, n);
        case N_ARROW: return emit_arrow(em, n);
        case N_SEQ: return n->nstmts ? emit_expr(em, n->stmts[n->nstmts - 1]) : estr("0", CT_UNDEF, 0, 0, NULL);
        case N_THIS: {
        /* inside a lifted class method: the enclosing struct pointer */
        CmcSym *s = cmc_env_lookup(&em->env, "this");
        if (em->this_name && s) return estr(em->this_name, CT_OBJ, 0, 1, s->struct_name);
        if (em->this_name) return estr(em->this_name, CT_OBJ, 0, 1, NULL);
        return estr("mochi_this()", CT_MOCHI_VAL, 0, 0, NULL);
    }
        default: return estr("0", CT_UNKNOWN, 0, 0, NULL);
    }
}

/* ---------------------- deferred-type pre-pass ----------------------
   `var x;` (declarator with no init) gets its C type from the FIRST
   assignment `x = <expr>` in the program. JS hoists `var` to function
   scope, so we record across the whole main body, then resolve from the
   first assignment we meet (string -> const char*, number -> double). */

/* env-free: is this expression a string (literal, template, or concat)? */
static int is_str_expr(CmcNode *a) {
    if (!a) return 0;
    if (a->kind == N_STR || a->kind == N_TEMPLATE) return 1;
    if (a->kind == N_BIN && a->op == TK_PLUS)
        return is_str_expr(a->lhs) || is_str_expr(a->rhs);
    return 0;
}
/* The shape of the object literal a function returns. Lets object spread and
 * polymorphic dispatch know the source's real fields instead of guessing
 * (a call used to lose the shape, so `{...mk()}` could not copy anything). */
const char *fn_return_shape(Emit *em, CmcNode *fn) {
    if (!fn || !fn->body) return NULL;
    CmcNode *stack[512]; int sp = 0;
    stack[sp++] = fn->body;
    while (sp) {
        CmcNode *cur = stack[--sp];
        if (!cur) continue;
        if (cur->kind == N_RETURN && cur->lhs && cur->lhs->kind == N_OBJ)
            return cmc_register_shape(em->ctx->arena, cur->lhs);
        if (cur->kind == N_BLOCK) for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i];
        else if (cur->kind == N_IF) { stack[sp++] = cur->test; stack[sp++] = cur->cons; stack[sp++] = cur->alt; }
        else if (cur->kind == N_WHILE || cur->kind == N_DOWHILE || cur->kind == N_FOROF) { stack[sp++] = cur->test; stack[sp++] = cur->stmt; }
        else if (cur->kind == N_FOR) { stack[sp++] = cur->init; stack[sp++] = cur->test; stack[sp++] = cur->update; stack[sp++] = cur->stmt; }
        else if (cur->kind == N_VAR) for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i];
        else if (cur->kind == N_EXPRSTMT) stack[sp++] = cur->lhs;
        else if (cur->kind == N_TRY) { stack[sp++] = cur->stmt; stack[sp++] = cur->alt; }
        else if (cur->kind == N_THROW) stack[sp++] = cur->lhs;
        else if (cur->kind == N_FUNC || cur->kind == N_CLASS) { /* nested scope */ }
        else if (cur->lhs) stack[sp++] = cur->lhs;
    }
    return NULL;
}
static int expr_has_nullish(CmcNode *n) {
    CmcNode *stack[512]; int sp = 0;
    if (n) stack[sp++] = n;
    while (sp) {
        CmcNode *cur = stack[--sp];
        if (!cur) continue;
        if (cur->kind == N_BIN && cur->op == TK_NULLISH) return 1;
        if (cur->lhs) stack[sp++] = cur->lhs;
        if (cur->rhs) stack[sp++] = cur->rhs;
        if (cur->third && cur->kind != N_UPDATE) stack[sp++] = cur->third;
        if (cur->obj) stack[sp++] = cur->obj;
        for (int i = 0; i < cur->nargs && sp < 512; i++) stack[sp++] = cur->args[i];
        for (int i = 0; i < cur->nstmts && sp < 512; i++) stack[sp++] = cur->stmts[i];
        for (int i = 0; i < cur->nelems && sp < 512; i++) stack[sp++] = cur->elems[i];
        for (int i = 0; i < cur->nexprs && sp < 512; i++) stack[sp++] = cur->exprs[i];
    }
    return 0;
}
static int expr_param_nullish(CmcNode *n, const char *name) {
    if (!name) return 0;
    CmcNode *stack[512]; int sp = 0;
    if (n) stack[sp++] = n;
    while (sp) {
        CmcNode *cur = stack[--sp];
        if (!cur) continue;
        if (cur->kind == N_BIN && cur->op == TK_NULLISH && cur->lhs &&
            cur->lhs->kind == N_IDENT && cur->lhs->name && !strcmp(cur->lhs->name, name)) return 1;
        if (cur->lhs) stack[sp++] = cur->lhs;
        if (cur->rhs) stack[sp++] = cur->rhs;
        if (cur->third && cur->kind != N_UPDATE) stack[sp++] = cur->third;
        if (cur->obj) stack[sp++] = cur->obj;
        for (int i = 0; i < cur->nargs && sp < 512; i++) stack[sp++] = cur->args[i];
        for (int i = 0; i < cur->nstmts && sp < 512; i++) stack[sp++] = cur->stmts[i];
        for (int i = 0; i < cur->nelems && sp < 512; i++) stack[sp++] = cur->elems[i];
        for (int i = 0; i < cur->nexprs && sp < 512; i++) stack[sp++] = cur->exprs[i];
    }
    return 0;
}

CmcType fn_return_type(CmcNode *fn) {
    CmcType ret = CT_VOID;
    int saw = 0;
    CmcNode *stack[512]; int sp = 0;
    stack[sp++] = fn->body;
    while (sp) {
        CmcNode *cur = stack[--sp];
        if (!cur) continue;
        if (cur->kind == N_RETURN && cur->lhs) {
            saw = 1;
            CmcType t = CT_MOCHI_VAL;
            CmcNode *a = cur->lhs;
            if (a->kind == N_STR) t = CT_STR;
            else if (a->kind == N_BOOL) t = CT_BOOL;
            else if (a->kind == N_NUM) t = (a->num == (long long)a->num) ? CT_INT : CT_DOUBLE;
            else if (a->kind == N_BIGINT) t = CT_INT64;
            else if (a->kind == N_NULL) t = CT_NULL;
            else if (a->kind == N_ARR) t = CT_ARR;
            else if (a->kind == N_OBJ) t = CT_OBJ;
            else if (a->kind == N_ARROW || a->kind == N_FUNC) t = CT_MOCHI_VAL;
            else if (a->kind == N_CALL && a->obj && a->obj->kind == N_IDENT) {
                /* a call through a boxed callable (var/param callee) */
                const char *cn = a->obj->name;
                int isparam = 0;
                for (int i = 0; i < fn->nparams; i++)
                    if (fn->params[i]->kind == N_IDENT && fn->params[i]->name && !strcmp(fn->params[i]->name, cn)) { isparam = 1; break; }
                if (isparam) t = CT_MOCHI_VAL;
            }
            else if (is_str_expr(a)) t = CT_STR; /* concat / template */
            if (ret == CT_VOID) ret = t;
            else if (t == CT_MOCHI_VAL || ret == CT_MOCHI_VAL) ret = CT_MOCHI_VAL;
            else if (t == CT_OBJ || ret == CT_OBJ) ret = CT_OBJ;
            else if (t == CT_STR || ret == CT_STR) ret = CT_STR;
            else if (t == CT_DOUBLE || ret == CT_DOUBLE) ret = CT_DOUBLE;
        }
        if (cur->kind == N_BLOCK) for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i];
        else if (cur->kind == N_IF) { stack[sp++] = cur->test; stack[sp++] = cur->cons; stack[sp++] = cur->alt; }
        else if (cur->kind == N_WHILE || cur->kind == N_DOWHILE || cur->kind == N_FOROF) { stack[sp++] = cur->test; stack[sp++] = cur->stmt; }
        else if (cur->kind == N_FOR) { stack[sp++] = cur->init; stack[sp++] = cur->test; stack[sp++] = cur->update; stack[sp++] = cur->stmt; }
        else if (cur->kind == N_VAR) for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i];
        else if (cur->kind == N_EXPRSTMT) stack[sp++] = cur->lhs;
        else if (cur->kind == N_RETURN) stack[sp++] = cur->lhs;
        else if (cur->kind == N_TRY) { stack[sp++] = cur->stmt; stack[sp++] = cur->alt; }
        else if (cur->kind == N_SWITCH)
            for (int i = 0; i < cur->ncases; i++) stack[sp++] = cur->cases[i];
        else if (cur->kind == N_THROW) stack[sp++] = cur->lhs;
        else if (cur->kind == N_FUNC || cur->kind == N_CLASS) { /* nested: separate scope */ }
        else if (cur->lhs) stack[sp++] = cur->lhs;
    }
    /* expression-bodied arrow: infer from the body expression */
    if (!saw && fn->is_expr_body && fn->body) {
        CmcNode *b = fn->body;
        if (b->kind == N_EXPRSTMT && b->lhs) b = b->lhs;
        if (b->kind == N_NUM) return (b->num == (long long)b->num) ? CT_INT : CT_DOUBLE;
        if (b->kind == N_STR) return CT_STR;
        if (b->kind == N_BOOL) return CT_BOOL;
        if (b->kind == N_BIGINT) return CT_INT64;
        if (b->kind == N_NULL) return CT_NULL;
        if (b->kind == N_ARR) return CT_ARR;
        if (b->kind == N_OBJ) return CT_OBJ;
        if (b->kind == N_ARROW || b->kind == N_FUNC) return CT_MOCHI_VAL;
        if (b->kind == N_COND) return CT_MOCHI_VAL;
        if (b->kind == N_BIN) {
            if ((b->lhs && b->lhs->kind == N_MEMBER) || (b->rhs && b->rhs->kind == N_MEMBER)) return CT_MOCHI_VAL;
            if (b->op == TK_PLUS) {
                /* string concat if either side is a string literal */
                CmcNode *l = b->lhs, *r = b->rhs;
                if ((l->kind == N_STR && r->kind == N_STR) ||
                    (l->kind == N_STR) || (r->kind == N_STR)) return CT_STR;
            }
            if (b->op == TK_LT || b->op == TK_GT || b->op == TK_LE || b->op == TK_GE ||
                b->op == TK_EQEQ || b->op == TK_NE || b->op == TK_ANDAND || b->op == TK_OROR)
                return CT_BOOL;
            if (b->op == TK_SLASH) return CT_DOUBLE;
            if (expr_has_nullish(b)) return CT_MOCHI_VAL;
            /* arithmetic: emit_arrow resolves unknown params to CT_INT */
            return CT_INT;
        }
        if (b->kind == N_CALL && b->obj && b->obj->kind == N_MEMBER) return CT_MOCHI_VAL;
        if (b->kind == N_CALL) return CT_INT;
    }
    return saw ? ret : CT_VOID;
}

CmcType infer_param_type_lite(Emit *em, CmcNode *fn, const char *pname) {
    int has_double = 0, has_str = 0;
    CmcNode *stack[512]; int sp = 0;
    stack[sp++] = fn->body ? fn->body : fn;
    while (sp) {
        CmcNode *cur = stack[--sp];
        if (!cur) continue;
        if (cur->kind == N_BIN) {
            if (cur->op == TK_SLASH) has_double = 1;
            if (cur->lhs->kind == N_IDENT && strcmp(cur->lhs->name, pname) == 0) {
                if (is_str_expr(cur->rhs)) has_str = 1;
                else if (cur->rhs->kind == N_NUM && cur->rhs->num != (long long)cur->rhs->num) has_double = 1;
            }
            if (cur->rhs->kind == N_IDENT && strcmp(cur->rhs->name, pname) == 0) {
                if (is_str_expr(cur->lhs)) has_str = 1;
                else if (cur->lhs->kind == N_NUM && cur->lhs->num != (long long)cur->lhs->num) has_double = 1;
            }
            stack[sp++] = cur->lhs; stack[sp++] = cur->rhs;
        } else if (cur->kind == N_BLOCK) { for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i]; }
        else if (cur->kind == N_IF) { stack[sp++] = cur->test; stack[sp++] = cur->cons; stack[sp++] = cur->alt; }
        else if (cur->kind == N_WHILE || cur->kind == N_DOWHILE || cur->kind == N_FOROF) { stack[sp++] = cur->test; stack[sp++] = cur->stmt; }
        else if (cur->kind == N_FOR) { stack[sp++] = cur->init; stack[sp++] = cur->test; stack[sp++] = cur->update; stack[sp++] = cur->stmt; }
        else if (cur->kind == N_VAR) for (int i = 0; i < cur->nstmts; i++) stack[sp++] = cur->stmts[i];
        else if (cur->kind == N_EXPRSTMT) stack[sp++] = cur->lhs;
        else if (cur->kind == N_RETURN) stack[sp++] = cur->lhs;
        else if (cur->kind == N_CALL) {
            /* a param used as the callee of a call is a boxed callable */
            if (cur->obj && cur->obj->kind == N_IDENT && cur->obj->name &&
                !strcmp(cur->obj->name, pname)) return CT_MOCHI_VAL;
            stack[sp++] = cur->obj; for (int i = 0; i < cur->nargs; i++) stack[sp++] = cur->args[i];
        }
        else if (cur->kind == N_MEMBER) {
            if (cur->obj && cur->obj->kind == N_IDENT && cur->obj->name &&
                !strcmp(cur->obj->name, pname)) return CT_MOCHI_VAL;
            stack[sp++] = cur->obj; stack[sp++] = cur->prop;
        }
        else if (cur->kind == N_ASSIGN) { stack[sp++] = cur->lhs; stack[sp++] = cur->rhs; }
        else if (cur->kind == N_SWITCH)
            for (int i = 0; i < cur->ncases; i++) stack[sp++] = cur->cases[i];
        else if (cur->kind == N_UNARY) stack[sp++] = cur->lhs;
        else if (cur->kind == N_COND) { stack[sp++] = cur->lhs; stack[sp++] = cur->rhs; stack[sp++] = cur->third; }
    }
    if (has_str) return CT_STR;
    if (has_double) return CT_DOUBLE;
    return CT_MOCHI_VAL;
}

/* ---------------------- function declaration emission ---------------------- */

 /* A destructuring param slot (`function f({a, ...r})`) has no JS name, so it
 * gets a synthetic ABI name __pp<i>; its shape is recorded under that name. */
static int param_is_pattern(CmcNode *p) {
    if (p && p->kind == N_ASSIGN) p = p->lhs;
    return p && (p->kind == N_DESTRUCT_OBJ || p->kind == N_DESTRUCT_ARR);
}
static const char *param_shape_at(CmcNode *fn, int i) {
    if (!fn || i < 0 || i >= fn->nparams || !fn->params[i]) return NULL;
    CmcNode *p = fn->params[i];
    if (p->kind == N_ASSIGN) p = p->lhs;
    if (p->kind == N_IDENT) return cmc_param_shape(fn->fname, p->name);
    if (p->kind == N_DESTRUCT_OBJ || p->kind == N_DESTRUCT_ARR) {
            char buf[16]; snprintf(buf, sizeof buf, "__pp%d", i);
            return cmc_param_shape(fn->fname, buf);
        }
    return NULL;
}

void emit_function(Emit *em, CmcNode *fn) {
    int isgen = fn && fn->is_generator;
    CmcType ret = isgen ? CT_MOCHI_VAL : fn_return_type(fn);
    if (ret == CT_VOID) ret = CT_INT;
    const char *rshape = (!isgen && ret == CT_OBJ) ? fn_return_shape(em, fn) : NULL;
    CmcType *pt = (CmcType *)malloc(sizeof(CmcType) * (fn->nparams ? fn->nparams : 1));
    for (int i = 0; i < fn->nparams; i++) {
        if (fn->params[i]->kind == N_IDENT) {
            const char *psh = cmc_param_shape(fn->fname, fn->params[i]->name);
            CmcType ct = cmc_param_type(fn->fname, fn->params[i]->name);
            pt[i] = psh ? CT_OBJ : (ct != CT_UNKNOWN ? ct : infer_param_type_lite(em, fn, fn->params[i]->name));
        } else if (param_is_pattern(fn->params[i])) {
            /* destructuring param: struct when a call site revealed a shape,
             * else boxed mochi_val — but ONLY for real patterns: an
             * `x = default` ident param keeps CT_DOUBLE, its default is
             * applied as a number assignment in the prologue */
            const char *psh = param_shape_at(fn, i);
            pt[i] = psh ? CT_OBJ : CT_MOCHI_VAL;
        } else pt[i] = CT_DOUBLE;
    }
    vol_pass(em, fn->body);
    cmc_env_push(&em->env, em->ctx->arena);
    capture_ref_prepass(em, fn);   /* register shared cells for closure-captured let/var */
    Buf sig; b_init(&sig);
    const char *hot = em->ctx->aot_hints ? "MOCHI_HOT " : "";
    if (rshape) b_putf(&sig, "static %sstruct %s * %s(", hot, rshape, cmc_c_ident(fn->fname));
    else b_putf(&sig, "static %s%s %s(", hot, cmc_type_name(ret), cmc_c_ident(fn->fname));
    for (int i = 0; i < fn->nparams; i++) {
        if (i) b_put(&sig, ", ");
        if (fn->params[i]->is_rest && fn->params[i]->kind == N_IDENT) {
            b_putf(&sig, "mochi_array *%s", fn->params[i]->name);
            cmc_env_decl(&em->env, fn->params[i]->name, CT_ARR, SYM_PARAM);
        } else if (fn->params[i]->kind == N_IDENT) {
            const char *psh = cmc_param_shape(fn->fname, fn->params[i]->name);
            if (psh) {
                b_putf(&sig, "struct %s * %s", psh, fn->params[i]->name);
                CmcSym *ps = cmc_env_decl(&em->env, fn->params[i]->name, CT_OBJ, SYM_PARAM);
                ps->struct_name = psh;
            } else {
                b_putf(&sig, "%s %s", cmc_type_name(pt[i]), fn->params[i]->name);
                cmc_env_decl(&em->env, fn->params[i]->name, pt[i], SYM_PARAM);
            }
        } else if (param_is_pattern(fn->params[i])) {
            /* destructuring param: ABI slot __pp<i>, typed struct when call
             * sites revealed a shape, else a boxed mochi_val */
            char pn[16]; snprintf(pn, sizeof pn, "__pp%d", i);
            const char *psh = param_shape_at(fn, i);
            if (psh) {
                b_putf(&sig, "struct %s *%s", psh, pn);
                CmcSym *ps = cmc_env_decl(&em->env, pn, CT_OBJ, SYM_PARAM);
                ps->struct_name = psh;
            } else {
                b_putf(&sig, "mochi_val %s", pn);
                cmc_env_decl(&em->env, pn, CT_MOCHI_VAL, SYM_PARAM);
            }
        } else b_put(&sig, "double p");
    }
    int uses_args = fn_uses_arguments(fn);
        if (uses_args && fn->nparams > 0) b_put(&sig, ", ");
        if (uses_args) b_put(&sig, "int __cmc_argc, mochi_val *__cmc_argv");
        b_put(&sig, ") {");
        {
            size_t flen = sig.len;
            while (flen > 0 && (sig.s[flen - 1] == ' ' || sig.s[flen - 1] == '{')) flen--;
            b_putn(&em->fn_fwd, sig.s, flen);
        }
    b_put(&em->fn_fwd, ";\n");
    e_line(em, sig.s);
        free(sig.s);
        em->indent++;
        if (uses_args) {
            /* the `arguments` object: a live array of this call's positional args */
            e_linef(em, "mochi_val __cmc_arguments = mochi_argv_box(__cmc_argc, __cmc_argv);");
            CmcSym *asym = cmc_env_decl(&em->env, "arguments", CT_MOCHI_VAL, SYM_LOCAL);
            asym->cname = "__cmc_arguments";
        }
        /* destructuring params: apply the `= default`, then bind the pattern
         * leaves from the ABI slot (struct-typed reads when the shape is known,
         * dynamic reads otherwise) */
        for (int i = 0; i < fn->nparams; i++) {
            if (!param_is_pattern(fn->params[i])) continue;
            CmcNode *p = fn->params[i];
            CmcNode *pat = p, *def = NULL;
            if (p->kind == N_ASSIGN) { pat = p->lhs; def = p->rhs; }
            if (!pat) continue;
            char pn[16]; snprintf(pn, sizeof pn, "__pp%d", i);
            const char *psh = param_shape_at(fn, i);
            if (def) {
                EStr dv = emit_expr(em, def);
                flush_pre(em);
                if (psh) {
                    if (dv.struct_name && !strcmp(dv.struct_name, psh))
                        e_linef(em, "if (!%s) %s = %s;", pn, pn, dv.code);
                    else
                        /* a default with a different shape (`= {}`): zero-construct
                         * the param-typed struct (fields default like JS) */
                        e_linef(em, "if (!%s) { struct %s *__dv = (struct %s *)CMC_ALLOC(sizeof(struct %s)); %s = __dv; }",
                                pn, psh, psh, psh, pn);
                } else {
                    Buf db; b_init(&db); co_box(&db, dv);
                    e_linef(em, "if (mochi_val_is_undef(%s)) %s = %s;", pn, pn, db.s);
                    free(db.s);
                }
            }
            if (psh)
                emit_destruct_from(em, pat, estr(pn, CT_OBJ, 0, 0, psh));
            else
                emit_destruct_from(em, pat, estr(pn, CT_MOCHI_VAL, 0, 0, NULL));
        }
        int save_top = em->top_level;
        em->top_level = 0;
        const char *save_gen = em->gen_values;
    if (isgen) {
        const char *gv = tmp_name(em, "genvals");
        em->gen_values = gv;
        Buf gb; b_init(&gb);
        b_putf(&gb, "mochi_array *%s = mochi_array_new();", gv);
        e_preline(em, gb.s);
        free(gb.s);
    }
    emit_block(em, fn->body);
    if (isgen) {
        flush_pre(em);
        Buf gr; b_init(&gr);
        b_putf(&gr, "return cmc_generator_box(%s);", em->gen_values);
        e_preline(em, gr.s);
        free(gr.s);
        flush_pre(em);
        em->gen_values = save_gen;
    }
    em->top_level = save_top;
    em->indent--;
    e_line(em, "}");
    /* first-class shim: uniform callable ABI for this function */
    {
        Buf sh; b_init(&sh);
        /* forward decl so the shim can call the (later-defined) function */
        if (rshape) b_putf(&sh, "static struct %s * %s(", rshape, cmc_c_ident(fn->fname));
        else b_putf(&sh, "static %s %s(", cmc_type_name(ret == CT_VOID ? CT_INT : ret), cmc_c_ident(fn->fname));
        for (int i = 0; i < fn->nparams; i++) {
            if (i) b_put(&sh, ", ");
            if (fn->params[i]->is_rest && fn->params[i]->kind == N_IDENT)
                b_putf(&sh, "mochi_array *%s", fn->params[i]->name);
            else if (fn->params[i]->kind == N_IDENT) {
                const char *psh = cmc_param_shape(fn->fname, fn->params[i]->name);
                if (psh) b_putf(&sh, "struct %s * %s", psh, fn->params[i]->name);
                else b_putf(&sh, "%s %s", cmc_type_name(pt[i]), fn->params[i]->name);
            } else if (param_is_pattern(fn->params[i])) {
                char pn[16]; snprintf(pn, sizeof pn, "__pp%d", i);
                const char *psh = param_shape_at(fn, i);
                if (psh) b_putf(&sh, "struct %s *%s", psh, pn);
                else b_putf(&sh, "mochi_val %s", pn);
            } else b_put(&sh, "double p");
        }
        b_put(&sh, ");\n");
        b_putf(&sh, "static mochi_val __shim_%s(int argc, mochi_val *argv, void *env) {\n", cmc_c_ident(fn->fname));
        b_put(&sh, "    (void)argc; (void)env;\n");
        b_put(&sh, "    ");
        if (rshape) b_putf(&sh, "struct %s *", rshape);
        else if (ret == CT_VOID) b_putf(&sh, "int");
        else b_putf(&sh, "%s", cmc_type_name(ret));
        b_putf(&sh, " __r = %s(", cmc_c_ident(fn->fname));
        for (int i = 0; i < fn->nparams; i++) {
            if (i) b_put(&sh, ", ");
            const char *pn = (fn->params[i]->kind == N_IDENT) ? fn->params[i]->name : "p";
            if (fn->params[i]->is_rest) {
                b_putf(&sh, "(mochi_array_from_argv(argv, %d, argc))", i);
            } else if (pt[i] == CT_STR) {
                b_putf(&sh, "(argc > %d ? mochi_str_or_empty(argv[%d]) : \"undefined\")", i, i);
            } else if (pt[i] == CT_ARR) {
                b_putf(&sh, "(argc > %d ? mochi_arr_or_empty(argv[%d]) : NULL)", i, i);
            } else if (pt[i] == CT_OBJ) {
                            const char *psh = param_shape_at(fn, i);
                            b_putf(&sh, "(argc > %d && argv[%d].p ? (struct %s *)argv[%d].p : NULL)",
                                   i, i, psh ? psh : "CmcStruct_1", i);
                        } else if (pt[i] == CT_MOCHI_VAL) {
                b_putf(&sh, "(argc > %d ? argv[%d] : mochi_undef())", i, i);
            } else if (pt[i] == CT_BOOL) {
                b_putf(&sh, "(argc > %d ? mochi_val_bool(argv[%d]) : 0)", i, i);
            } else {
                b_putf(&sh, "(argc > %d ? mochi_val_num(argv[%d]) : 0)", i, i);
            }
        }
        if (uses_args) { if (fn->nparams > 0) b_put(&sh, ", "); b_put(&sh, "argc, argv"); }
        b_put(&sh, ");\n");
        b_put(&sh, "    ");
        if (ret == CT_STR) b_put(&sh, "return mochi_str(__r);\n");
        else if (ret == CT_BOOL) b_put(&sh, "return mochi_bool(__r);\n");
        else if (ret == CT_ARR) b_put(&sh, "return mochi_arr_box(__r);\n");
        else if (ret == CT_OBJ && rshape) b_put(&sh, "return mochi_obj_box(__r);\n");
        else if (ret == CT_MOCHI_VAL) b_put(&sh, "return __r;\n");
        else b_put(&sh, "return mochi_num((double)__r);\n");
        b_put(&sh, "}\n");
        b_put(&em->fn_extra, sh.s);
        free(sh.s);
    }
    cmc_env_pop(&em->env);
    free(pt);
}

/* ---------------------- entry ---------------------- */
