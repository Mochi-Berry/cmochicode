/*
 * emit_expr_core.c — literals, identifiers, member access, string/json helpers.
 *
 * Split out of the former monolithic emit_expr.c; behaviour is
 * unchanged, only the module boundaries are new.
 */
#include "emit_internal.h"
#include "emit_expr_parts.h"

int cmc_js_kind(CmcType t) {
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
        case N_STR: c_lit(&b, n->str); return estr(b.s, CT_STR, 0, 1, NULL);
        case N_BOOL: return estr(n->boolval ? "1" : "0", CT_BOOL, 0, 0, NULL);
        case N_NULL: return estr("NULL", CT_NULL, 0, 1, NULL);
        case N_UNDEF: return estr("0", CT_UNDEF, 0, 0, NULL);
        default: return estr("0", CT_INT, 0, 0, NULL);
    }
}

EStr emit_ident(Emit *em, CmcNode *n) {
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
        "decodeURIComponent","process",   /* only process.stdout.write() is lowered;
                                            the receiver is emitted but the call
                                            path special-cases it and never uses it */
        NULL};
    for (int i = 0; runtime_globals[i]; i++)
        if (!strcmp(n->name, runtime_globals[i]))
            return estr(n->name, CT_UNKNOWN, 0, 0, NULL);
    /* node module system: a real, explainable capability gap */
    /* NOTE: `process` is deliberately NOT here — emit_member special-cases
     * process.stdout.write(...) (print without a newline), so a bare process
     * is a legitimate receiver there and must not be rejected. */
    static const char *nodeish[] = {"require","import","module","exports",
        "Buffer","__dirname","__filename","global","fs","path","os","http","https",
        "url","crypto","events","stream","util","zlib","child_process","net","tls",
        "querystring","assert","buffer", NULL};
    for (int i = 0; nodeish[i]; i++)
        if (!strcmp(n->name, nodeish[i])) {
            fprintf(stderr,
                "cmochi: error: '%s' is a node module-system identifier — cmochicode "
                "does not load node modules\n"
                "           (no require()/import resolution: no CommonJS/ESM loader, "
                "no fs/path/os, no npm packages)\n",
                n->name);
            exit(1);
        }
    fprintf(stderr,
        "cmochi: error: '%s' is not defined in this program, so the C emitter "
        "cannot know its type\n"
        "           (a typo, a node built-in, or an import that did not resolve)\n",
        n->name);
    exit(1);
}

void ensure_dk_helpers(Emit *em, const char *sn);
const char *fn_return_shape(Emit *em, CmcNode *fn);
void cmc_emit_str_helper(Emit *em, const char *sn);
void cmc_emit_json_helper(Emit *em, const char *sn);

int capt_is_ref(Emit *em, const char *name);
const char *capt_lvalue(Emit *em, const char *name);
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
            b_putf(&b, "mochi_val_length(%s)", o.code);
            return estr(b.s, CT_INT, 0, 0, NULL);
        }
    if (o.type == CT_OBJ) {
        /* Unknown static key: dispatch via the shape's get helper so the
         * dynamic overflow map is consulted instead of a bogus field read. */
        const char *hasf = o.struct_name ? cmc_struct_field_type(o.struct_name, prop) : NULL;
        if (!hasf && o.struct_name) {
            ensure_dk_helpers(em, o.struct_name);
            Buf b; b_init(&b);
            b_putf(&b, "%s_get(%s, \"%s\")", o.struct_name, o.code, prop);
            return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
        }
        Buf b; b_init(&b);
        member_base(em, &b, o);
        b_put(&b, prop);
        const char *ft = hasf;
        if (!ft) ft = "double"; /* missing property -> 0 (undefined) */
        CmcType t = CT_UNKNOWN;
        if (o.struct_name && cmc_struct_field_kind(o.struct_name, prop) == CT_BOOL) t = CT_BOOL;
        else if (strcmp(ft, "int") == 0) t = CT_INT;
        else if (strcmp(ft, "int64_t") == 0) t = CT_INT64;
        else if (strcmp(ft, "double") == 0) t = CT_DOUBLE;
        else if (strcmp(ft, "const char *") == 0) t = CT_STR;
        else if (strcmp(ft, "mochi_array *") == 0) t = CT_ARR;
        else if (strcmp(ft, "mochi_val") == 0) t = CT_MOCHI_VAL;
        else if (strncmp(ft, "struct ", 7) == 0) t = CT_OBJ;
        else t = CT_UNKNOWN;
        const char *inner_sn = (t == CT_OBJ && o.struct_name)
            ? cmc_struct_field_shape(o.struct_name, prop) : NULL;
        /* optional chaining `user?.id`: yield 0/NULL instead of crashing */
        if (optional) {
            Buf w; b_init(&w);
            if (t == CT_STR) b_putf(&w, "(%s != NULL ? %s : NULL)", o.code, b.s);
            else if (t == CT_ARR) b_putf(&w, "(%s != NULL ? %s : NULL)", o.code, b.s);
            else b_putf(&w, "(%s != NULL ? %s : 0)", o.code, b.s);
            free(b.s);
            return estr(w.s, t, 0, t == CT_STR || t == CT_ARR ? 1 : 0, inner_sn);
        }
        /* object/array fields hold POINTERS: member_base must use `->` */
        return estr(b.s, t, 0, (t == CT_OBJ || t == CT_ARR) ? 1 : 0, inner_sn);
    }
    Buf b; b_init(&b);
    member_base(em, &b, o);
    b_put(&b, prop);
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
char *dk_box(CmcType k, const char *expr) {
    if (k == CT_MOCHI_VAL) return strdup(expr);  /* already a mochi_val */
    if (k == CT_STR) { Buf b; b_init(&b); b_putf(&b, "mochi_str(%s)", expr); return b.s; }
    if (k == CT_BOOL) { Buf b; b_init(&b); b_putf(&b, "mochi_bool(%s)", expr); return b.s; }
    if (k == CT_ARR) { Buf b; b_init(&b); b_putf(&b, "mochi_arr_box(%s)", expr); return b.s; }
    if (k == CT_OBJ) { Buf b; b_init(&b); b_putf(&b, "mochi_obj_box(%s)", expr); return b.s; }
    Buf b; b_init(&b); b_putf(&b, "mochi_num(%s)", expr); return b.s;
}
const char *dk_unbox(CmcType k) {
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
        b_putf(&g, "    if (!first) off += snprintf(buf + off, sizeof buf - off, \",\"); first = 0;\n");
        b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"\\\"%s\\\":\", \"%s\");\n", fn, fn);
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
        else
            b_putf(&g, "    off += snprintf(buf + off, sizeof buf - off, \"%%s\", mochi_val_json(o->%s));\n", fn);
    }
    if (cmc_dk_is(sn)) {
        b_put(&g, "    for (MochiMapEntry *e = o->extra ? o->extra->head : NULL; e; e = e->next) {\n");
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
        b_putf(&g, "    mochi_array_push(k, mochi_str(\"%s\"));\n", fn);
    }
    if (cmc_dk_is(sn))
        b_put(&g, "    for (MochiMapEntry *e = o->extra ? o->extra->head : NULL; e; e = e->next)\n"
                  "        mochi_array_push(k, mochi_str(e->key));\n");
    b_put(&g, "    return k;\n}\n\n");
    /* membership test: `key in obj` */
    b_putf(&g, "static int %s_has(const struct %s *o, const char *k) {\n", sn, sn);
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(sn, f);
        if (!fn) break;
        b_putf(&g, "    if (!strcmp(k, \"%s\")) return 1;\n", fn);
    }
    if (cmc_dk_is(sn)) b_put(&g, "    if (o->extra) return mochi_map_has(o->extra, k);\n");
    b_put(&g, "    return 0;\n}\n\n");
    /* values in key order: Object.values(obj) */
    b_putf(&g, "static mochi_array *%s_values(const struct %s *o) {\n", sn, sn);
    b_put(&g, "    mochi_array *v = mochi_array_new();\n");
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(sn, f);
        if (!fn) break;
        Buf rhs; b_init(&rhs); b_putf(&rhs, "o->%s", fn);
        char *bx = dk_box(cmc_struct_field_kind(sn, fn), rhs.s);
        b_putf(&g, "    mochi_array_push(v, %s);\n", bx);
        free(bx); free(rhs.s);
    }
    if (cmc_dk_is(sn))
        b_put(&g, "    for (MochiMapEntry *e = o->extra ? o->extra->head : NULL; e; e = e->next)\n"
                  "        mochi_array_push(v, e->val);\n");
    b_put(&g, "    return v;\n}\n\n");
    /* [key, value] pairs: Object.entries(obj) */
    b_putf(&g, "static mochi_array *%s_entries(const struct %s *o) {\n", sn, sn);
    b_put(&g, "    mochi_array *e = mochi_array_new();\n");
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(sn, f);
        if (!fn) break;
        Buf rhs; b_init(&rhs); b_putf(&rhs, "o->%s", fn);
        char *bx = dk_box(cmc_struct_field_kind(sn, fn), rhs.s);
        b_putf(&g, "    { mochi_array *pair = mochi_array_new(); mochi_array_push(pair, mochi_str(\"%s\")); "
                   "mochi_array_push(pair, %s); mochi_array_push(e, mochi_arr_box(pair)); }\n", fn, bx);
        free(bx); free(rhs.s);
    }
    if (cmc_dk_is(sn))
        b_put(&g, "    for (MochiMapEntry *m = o->extra ? o->extra->head : NULL; m; m = m->next) {\n"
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
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(sn, f);
        if (!fn) break;
        Buf rhs; b_init(&rhs); b_putf(&rhs, "o->%s", fn);
        char *bx = dk_box(cmc_struct_field_kind(sn, fn), rhs.s);
        b_putf(&g, "    if (!strcmp(k, \"%s\")) return %s;\n", fn, bx);
        free(bx); free(rhs.s);
    }
    b_put(&g, "    if (o->extra) return mochi_map_get(o->extra, k);\n");
    b_put(&g, "    return mochi_undef();\n}\n");
    b_putf(&g, "static void %s_set(struct %s *o, const char *k, mochi_val v) {\n", sn, sn);
    for (int f = 0; f < 64; f++) {
        const char *fn = cmc_struct_field_name_n(sn, f);
        if (!fn) break;
        const char *ub = dk_unbox(cmc_struct_field_kind(sn, fn));
        b_putf(&g, "    if (!strcmp(k, \"%s\")) { o->%s = %s; return; }\n", fn, fn, ub);
    }
    b_put(&g, "    if (!o->extra) o->extra = mochi_map_new();\n");
    b_put(&g, "    mochi_map_set(o->extra, k, v);\n}\n\n");
    b_put(&em->fn_extra, g.s);
    free(g.s);
}

EStr emit_member(Emit *em, CmcNode *n) {
    EStr o = emit_expr(em, n->obj);
    if (n->computed) {
        EStr idx = emit_expr(em, n->prop);
        if (o.type == CT_ARR) {
            Buf b; b_init(&b);
            b_putf(&b, "mochi_array_get(%s, %s)", o.code, idx.code);
            return estr(b.s, CT_MOCHI_VAL, 0, 0, NULL);
        }
        if (o.type == CT_STR) {
            Buf b; b_init(&b);
            b_putf(&b, "mochi_char_at(%s, %s)", o.code, idx.code);
            return estr(b.s, CT_STR, 0, 1, NULL);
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
        b_putf(&b, "%s", o.code);
        return estr(b.s, CT_UNKNOWN, o.escapes, o.ptr, NULL);
    }
    const char *prop = n->prop ? n->prop->name : "";
    return emit_member_field(em, o, n->obj, prop, n->optional);
}
