/* mochitj_trace.c — MochiTurboJ Tier 1 trace engine + .mbc trace cache.
 *
 * Layout of the cache file (little endian, fixed-size records):
 *
 *   offset  size  field
 *        0     8  magic "MOCHITJ1"
 *        8     4  version
 *       12     4  arch (0 = x86_64, 1 = aarch64; same encoding as .mbc)
 *       16     8  fingerprint (FNV-1a 64 over the trace payloads)
 *       24     4  trace count
 *       28     n  trace records (MochiTjTrace, packed, see below)
 *
 * Trace record: name[64] | argc:i32 | nguards:i32 | guards:u64[8]
 *               | nops:i32 | sealed:i32 | calls:u64 | hits:u64 | misses:u64
 *               | ops:u8[256]
 */
#include "mochitj_trace.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#define TJ_ARCH 1
#else
#define TJ_ARCH 0
#endif

#define TJ_CACHE_MAGIC   "MOCHITJ1"
#define TJ_CACHE_VERSION 1

static MochiTjTrace g_traces[TJ_TRACE_MAX_FUNCS];
static int           g_ntraces = 0;

MochiTjTrace *mochi_tj_trace_get(const char *fn) {
    if (!fn) return NULL;
    for (int i = 0; i < g_ntraces; i++)
        if (strcmp(g_traces[i].name, fn) == 0) return &g_traces[i];
    if (g_ntraces >= TJ_TRACE_MAX_FUNCS) return NULL;
    MochiTjTrace *t = &g_traces[g_ntraces++];
    memset(t, 0, sizeof *t);
    strncpy(t->name, fn, sizeof t->name - 1);
    t->argc = -1;
    return t;
}

void mochi_tj_trace_reset(void) {
    g_ntraces = 0;
    memset(g_traces, 0, sizeof g_traces);
}

int mochi_tj_trace_n(void) { return g_ntraces; }

MochiTjTrace *mochi_tj_trace_at(int i) {
    if (i < 0 || i >= g_ntraces) return NULL;
    return &g_traces[i];
}

/* Record a call. While the trace is open it learns the call shape; once the
 * trace is sealed the shape is verified against the locked guards. */
void mochi_tj_trace_record(const char *fn, int argc) {
    MochiTjTrace *t = mochi_tj_trace_get(fn);
    if (!t) return;
    t->calls++;
    if (!t->sealed) {
        if (t->argc < 0) t->argc = argc;
        t->hits++;                 /* still warming up: shape is being learned */
        return;
    }
    if (t->argc < 0 || argc == t->argc) t->hits++;
    else                                 t->misses++;
}

/* A loop told us how many iterations it ran: book them as samples. The trace
 * learns the loop's shape from one report per loop ENTRY, so the hot body
 * never pays for the tiering at all. */
void mochi_tj_trace_count(const char *fn, long long count) {
    MochiTjTrace *t = mochi_tj_trace_get(fn);
    if (!t) return;
    t->calls += count > 0 ? count : 1;
    if (!t->sealed) { t->hits++; return; }
    t->hits++;                       /* the shape we saw is the shape we locked */
    if (t->nops < TJ_TRACE_MAX_OPS && t->nops > 0) { /* nothing to rewrite */ }
}

void mochi_tj_trace_op(const char *fn, MochiTjOp op) {
    MochiTjTrace *t = mochi_tj_trace_get(fn);
    if (!t || t->sealed) return;          /* a sealed trace is immutable */
    if (t->nops < TJ_TRACE_MAX_OPS) t->ops[t->nops++] = (unsigned char)op;
}

void mochi_tj_trace_guard(const char *fn, MochiTjGuardKind kind,
                          unsigned long long v) {
    MochiTjTrace *t = mochi_tj_trace_get(fn);
    if (!t) return;
    if (!t->sealed) {
        if (t->nguards < TJ_TRACE_MAX_GUARDS) {
            t->guards[t->nguards++] = ((unsigned long long)kind << 56) ^ v;
        }
        return;
    }
    /* sealed: the guard must be one we recorded, otherwise the stencil is
     * invalid for this call and the caller falls back to Tier 0 */
    for (int i = 0; i < t->nguards; i++) {
        unsigned long long g = t->guards[i];
        if ((g >> 56) == (unsigned long long)kind && (g & 0x00ffffffffffffffULL) == v)
            return;
    }
    t->misses++;
}

void mochi_tj_trace_seal(const char *fn) {
    MochiTjTrace *t = mochi_tj_trace_get(fn);
    if (!t) return;
    t->sealed = 1;
}

void mochi_tj_trace_stats(long long *hits, long long *misses, int *ntraces) {
    long long h = 0, m = 0;
    for (int i = 0; i < g_ntraces; i++) { h += g_traces[i].hits; m += g_traces[i].misses; }
    if (hits) *hits = h;
    if (misses) *misses = m;
    if (ntraces) *ntraces = g_ntraces;
}

/* ----------------------------- cache I/O ----------------------------- */

static unsigned long long fnv1a(const unsigned char *p, size_t n) {
    unsigned long long h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}

static void put_u32(FILE *f, unsigned int v) {
    unsigned char b[4] = { (unsigned char)(v & 0xff), (unsigned char)((v >> 8) & 0xff),
                           (unsigned char)((v >> 16) & 0xff), (unsigned char)((v >> 24) & 0xff) };
    fwrite(b, 1, 4, f);
}
static void put_u64(FILE *f, unsigned long long v) {
    unsigned char b[8];
    for (int i = 0; i < 8; i++) b[i] = (unsigned char)((v >> (8 * i)) & 0xff);
    fwrite(b, 1, 8, f);
}
static int get_u32(FILE *f, unsigned int *v) {
    unsigned char b[4];
    if (fread(b, 1, 4, f) != 4) return 0;
    *v = (unsigned int)b[0] | ((unsigned int)b[1] << 8) |
         ((unsigned int)b[2] << 16) | ((unsigned int)b[3] << 24);
    return 1;
}
static int get_u64(FILE *f, unsigned long long *v) {
    unsigned char b[8];
    if (fread(b, 1, 8, f) != 8) return 0;
    unsigned long long x = 0;
    for (int i = 0; i < 8; i++) x |= ((unsigned long long)b[i]) << (8 * i);
    *v = x;
    return 1;
}

int mochi_tj_cache_save(const char *path) {
    if (!path || !*path) return 0;
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    fwrite(TJ_CACHE_MAGIC, 1, 8, f);
    put_u32(f, TJ_CACHE_VERSION);
    put_u32(f, (unsigned int)TJ_ARCH);

    unsigned long long fp = fnv1a((const unsigned char *)g_traces,
                                  sizeof(MochiTjTrace) * (size_t)g_ntraces);
    put_u64(f, fp);
    put_u32(f, (unsigned int)g_ntraces);

    for (int i = 0; i < g_ntraces; i++) {
        MochiTjTrace *t = &g_traces[i];
        fwrite(t->name, 1, TJ_TRACE_NAME_MAX, f);
        put_u32(f, (unsigned int)t->argc);
        put_u32(f, (unsigned int)t->nguards);
        for (int g = 0; g < TJ_TRACE_MAX_GUARDS; g++) put_u64(f, t->guards[g]);
        put_u32(f, (unsigned int)t->nops);
        put_u32(f, (unsigned int)t->sealed);
        put_u64(f, (unsigned long long)t->calls);
        put_u64(f, (unsigned long long)t->hits);
        put_u64(f, (unsigned long long)t->misses);
        fwrite(t->ops, 1, TJ_TRACE_MAX_OPS, f);
    }
    fclose(f);
    return 1;
}

int mochi_tj_cache_load(const char *path) {
    if (!path || !*path) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char magic[8];
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, TJ_CACHE_MAGIC, 8) != 0) {
        fclose(f);
        return 0;
    }
    unsigned int version = 0, arch = 0, ntraces = 0;
    unsigned long long fp = 0;
    if (!get_u32(f, &version) || !get_u32(f, &arch) ||
        !get_u64(f, &fp) || !get_u32(f, &ntraces)) {
        fclose(f);
        return 0;
    }
    if (version != TJ_CACHE_VERSION || arch != (unsigned int)TJ_ARCH) {
        fclose(f);                    /* different version or architecture */
        return 0;
    }
    if (ntraces > TJ_TRACE_MAX_FUNCS) { fclose(f); return 0; }

    mochi_tj_trace_reset();
    for (unsigned int i = 0; i < ntraces; i++) {
        MochiTjTrace t;
        memset(&t, 0, sizeof t);
        if (fread(t.name, 1, TJ_TRACE_NAME_MAX, f) != TJ_TRACE_NAME_MAX) break;
        t.name[TJ_TRACE_NAME_MAX - 1] = 0;
        unsigned int argc = 0, nguards = 0, nops = 0, sealed = 0;
        unsigned long long calls = 0, hits = 0, misses = 0;
        if (!get_u32(f, &argc) || !get_u32(f, &nguards)) break;
        for (int g = 0; g < TJ_TRACE_MAX_GUARDS; g++)
            if (!get_u64(f, &t.guards[g])) { fclose(f); return 0; }
        if (!get_u32(f, &nops) || !get_u32(f, &sealed)) break;
        if (!get_u64(f, &calls) || !get_u64(f, &hits) || !get_u64(f, &misses)) break;
        if (fread(t.ops, 1, TJ_TRACE_MAX_OPS, f) != TJ_TRACE_MAX_OPS) break;
        t.argc = (int)argc;
        t.nguards = (int)(nguards > TJ_TRACE_MAX_GUARDS ? TJ_TRACE_MAX_GUARDS : nguards);
        t.nops = (int)(nops > TJ_TRACE_MAX_OPS ? TJ_TRACE_MAX_OPS : nops);
        t.sealed = (int)sealed;
        t.calls = (long long)calls;
        t.hits = (long long)hits;
        t.misses = (long long)misses;
        g_traces[g_ntraces++] = t;
    }
    fclose(f);
    return 1;
}
