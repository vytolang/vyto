#include "vyto_rt.h"
#include "vyto_host.h"

#include <stdarg.h> /* vt_snprintf; part of freestanding C */

/* VT_NO_LIBC (freestanding) implies no filesystem unless the embedder opts
   back in by defining host file hooks (a future extension). */
#if defined(VT_NO_LIBC) && !defined(VT_NO_FS)
#define VT_NO_FS
#endif

/* Hosted host hooks: thin wrappers over libc, kept here (not in vyto_host.h)
   so no stdio/stdlib type leaks into the module headers that include vyto_rt.h.
   Static, so the compiler inlines them and the hosted path stays zero-overhead
   and byte-for-byte the same as the old direct libc calls. */
#ifndef VT_NO_LIBC
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- transparent size-class pool allocator (VT_POOL) --------------------
 *
 * Vyto allocates one small, refcounted object per node/string/array/map-entry
 * and frees each individually. Under a raw calloc/free that is the dominant
 * cost on allocation-heavy workloads. This pool sits under the host hooks so
 * EVERY runtime allocation benefits with no caller or semantic change: small
 * requests are served from per-size-class slabs carved out of 64 KiB chunks
 * (bump on first use, freelist on reuse); large requests fall through to libc.
 *
 * Layout: every allocation carries an 8-byte header word. Small: the word is
 * the class index (< VT_NCLASS). Large: low byte 0xFF, high 56 bits the size.
 * free()/realloc() read the header to route. Pools are thread-local (__thread)
 * so alloc/free are lock-free; a cross-thread free just migrates a same-size
 * slot onto the freeing thread's freelist (each object is freed exactly once).
 * Chunks are never returned to the OS (reused via freelists) — MVP simple.
 *
 * The 8-byte header trades a little per-object memory for a portable, robust
 * pointer->class lookup; a later pass can move to aligned spans to reclaim it.
 * Disable with -DVT_NO_POOL (then the hooks are plain calloc/realloc/free). */
#if !defined(VT_NO_POOL)
#define VT_POOL 1
#endif

#ifdef VT_POOL
#define VT_HDR       8u
#define VT_CHUNK     (64u * 1024u)
#define VT_LARGE_TAG 0xFFu
static const unsigned pool_slot[] = {16, 32, 48, 64, 96, 128, 192, 256, 384, 512};
#define VT_NCLASS ((int)(sizeof pool_slot / sizeof pool_slot[0]))
#define VT_POOL_MAX 512u

typedef struct { void *freelist; char *bump, *end; } PoolClass;
static __thread PoolClass g_pool[VT_NCLASS];

/* Size -> class in one load: entry k serves totals in (16k, 16(k+1)]. Was a
   linear scan over pool_slot, up to ten compares on every allocation. Must
   agree with pool_slot above (checked by hand: each entry is the first class
   whose slot is >= 16(k+1)). */
static const unsigned char pool_class_tab[VT_POOL_MAX / 16] = {
    0, 1, 2, 3, 4, 4, 5, 5,           /*  16 ..128 */
    6, 6, 6, 6, 7, 7, 7, 7,           /* 144 ..256 */
    8, 8, 8, 8, 8, 8, 8, 8,           /* 272 ..384 */
    9, 9, 9, 9, 9, 9, 9, 9,           /* 400 ..512 */
};
static int pool_class_of(size_t total) { /* total includes VT_HDR; <= VT_POOL_MAX */
    return pool_class_tab[(total - 1) >> 4];
}

/* `zero` = the caller relies on zeroed memory. Objects do (vt_alloc promises
   zeroed fields); string payloads do not -- every str_alloc caller overwrites
   all len bytes -- so they skip the memset of a reused slot, and a large one
   takes malloc instead of calloc. */
static void *pool_alloc(size_t n, int zero) {
    if (!n) n = 1;
    size_t total = n + VT_HDR;
    int c = (total <= VT_POOL_MAX) ? pool_class_of(total) : -1;
    if (c < 0) { /* large: calloc keeps the OS lazy-zero-page win for big
                    buffers (malloc+memset would eagerly fault every page).
                    Header carries the size for realloc/copy. */
        uint64_t *h = (uint64_t *)(zero ? calloc(1, n + VT_HDR) : malloc(n + VT_HDR));
        if (!h) return NULL;
        h[0] = ((uint64_t)n << 8) | VT_LARGE_TAG;
        return (char *)h + VT_HDR;
    }
    PoolClass *pc = &g_pool[c];
    char *slot;
    if (pc->freelist) {
        slot = (char *)pc->freelist;
        pc->freelist = *(void **)slot;
        if (zero) memset(slot, 0, pool_slot[c]); /* reused slot is dirty */
    } else {
        if (pc->bump + pool_slot[c] > pc->end) {
            char *chunk = (char *)calloc(1, VT_CHUNK); /* zeroed once */
            if (!chunk) return NULL;
            pc->bump = chunk;
            pc->end = chunk + VT_CHUNK;
        }
        slot = pc->bump;
        pc->bump += pool_slot[c]; /* fresh chunk bytes are already zero */
    }
    *(uint64_t *)slot = (uint64_t)c;
    return slot + VT_HDR;
}
static void *vt_host_alloc(size_t n) { return pool_alloc(n, 1); }
static void *vt_host_alloc_raw(size_t n) { return pool_alloc(n, 0); }

static void vt_host_free(void *p) {
    if (!p) return;
    uint64_t *h = (uint64_t *)((char *)p - VT_HDR);
    uint64_t hv = *h;
    if ((hv & 0xFF) == VT_LARGE_TAG) { free(h); return; }
    int c = (int)hv;
    *(void **)h = g_pool[c].freelist; /* intrusive freelist, next at slot start */
    g_pool[c].freelist = h;
}

static void *vt_host_realloc(void *p, size_t n) {
    if (!p) return vt_host_alloc(n);
    if (!n) { vt_host_free(p); return NULL; }
    uint64_t *h = (uint64_t *)((char *)p - VT_HDR);
    uint64_t hv = *h;
    int newc = (n + VT_HDR <= VT_POOL_MAX) ? pool_class_of(n + VT_HDR) : -1;
    if ((hv & 0xFF) == VT_LARGE_TAG) {
        size_t oldn = (size_t)(hv >> 8);
        if (newc < 0) { /* large -> large: libc realloc, refresh header */
            uint64_t *nh = (uint64_t *)realloc(h, n + VT_HDR);
            if (!nh) return NULL;
            nh[0] = ((uint64_t)n << 8) | VT_LARGE_TAG;
            return (char *)nh + VT_HDR;
        }
        void *np = vt_host_alloc(n); /* large -> small */
        if (!np) return NULL;
        memcpy(np, p, oldn < n ? oldn : n);
        vt_host_free(p);
        return np;
    }
    int c = (int)hv;
    if (newc == c) return p; /* same class, fits in place */
    void *np = vt_host_alloc(n);
    if (!np) return NULL;
    size_t oldpayload = pool_slot[c] - VT_HDR;
    memcpy(np, p, oldpayload < n ? oldpayload : n);
    vt_host_free(p);
    return np;
}
#else
static void *vt_host_alloc(size_t n) { return calloc(1, n ? n : 1); }
static void *vt_host_alloc_raw(size_t n) { return malloc(n ? n : 1); }
static void *vt_host_realloc(void *p, size_t n) { return realloc(p, n); }
static void vt_host_free(void *p) { free(p); }
#endif

static void vt_host_write(const char *buf, size_t len) { fwrite(buf, 1, len, stdout); }
static void vt_host_write_err(const char *buf, size_t len) { fwrite(buf, 1, len, stderr); }
VT_NORETURN static void vt_host_abort(void) { exit(101); }
#else
/* Freestanding: allocation is the embedder's vt_host_alloc hook (vyto_host.h),
   which promises zeroed memory. There is no cheaper raw variant to ask for. */
#define vt_host_alloc_raw vt_host_alloc
#endif

#ifndef VT_NO_FS
#include "vyto_win.h" /* vt_fopen; on Windows, UTF-8 paths via the W APIs */
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif
#endif

/* ---- freestanding libc shims ----
   A bare toolchain provides no library. Supply the handful of mem/str routines
   the runtime and the C compiler own codegen (struct copies, array init) rely
   on. The driver compiles the runtime with -fno-builtin under VT_NO_LIBC so the
   optimizer cannot turn these loops back into self-calls. */
#ifdef VT_NO_LIBC
void *memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = dst;
    const unsigned char *s = src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dst;
}
void *memset(void *dst, int c, size_t n) {
    unsigned char *d = dst;
    for (size_t i = 0; i < n; i++) d[i] = (unsigned char)c;
    return dst;
}
void *memmove(void *dst, const void *src, size_t n) {
    unsigned char *d = dst;
    const unsigned char *s = src;
    if (d < s) { for (size_t i = 0; i < n; i++) d[i] = s[i]; }
    else if (d > s) { for (size_t i = n; i > 0; i--) d[i - 1] = s[i - 1]; }
    return dst;
}
int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = a, *y = b;
    for (size_t i = 0; i < n; i++)
        if (x[i] != y[i]) return (int)x[i] - (int)y[i];
    return 0;
}
size_t strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}
int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}
int strncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
        if (!a[i]) break;
    }
    return 0;
}
#endif /* VT_NO_LIBC */

/* ---- diagnostics: byte output + abort, always via the host hooks ---- */

static void vt_puts_err(const char *s) {
    size_t len = 0;
    while (s[len]) len++;
    vt_host_write_err(s, len);
}

VT_NORETURN static void vt_oom(void) {
    static const char m[] = "vyto: out of memory\n";
    vt_host_write_err(m, sizeof m - 1);
    vt_host_abort();
}

/* ---- minimal formatter ----
   Replaces libc snprintf across the runtime so the freestanding build needs no
   stdio, and so host CI exercises the exact same integer/message formatting an
   MCU runs. Supports only the conversions the runtime uses: %s %d %lld %llu %g
   and %%. On hosted builds %g delegates to libc so float output stays
   byte-for-byte identical to before; freestanding uses the compact formatter
   below (and emits "<float>" under VT_NO_FLOAT). */

static void fmt_putc(char *buf, size_t n, size_t *pos, char c) {
    if (*pos + 1 < n) buf[*pos] = c; /* always leave room for the NUL */
    (*pos)++;
}

static void fmt_puts(char *buf, size_t n, size_t *pos, const char *s) {
    if (!s) s = "(null)";
    while (*s) fmt_putc(buf, n, pos, *s++);
}

static void fmt_u64(char *buf, size_t n, size_t *pos, uint64_t v) {
    char tmp[20];
    int i = 0;
    if (v == 0) tmp[i++] = '0';
    while (v) { tmp[i++] = (char)('0' + v % 10); v /= 10; }
    while (i) fmt_putc(buf, n, pos, tmp[--i]);
}

static void fmt_i64(char *buf, size_t n, size_t *pos, int64_t v) {
    if (v < 0) {
        fmt_putc(buf, n, pos, '-');
        fmt_u64(buf, n, pos, (uint64_t)(-(v + 1)) + 1); /* safe at INT64_MIN */
    } else {
        fmt_u64(buf, n, pos, (uint64_t)v);
    }
}

#if defined(VT_NO_LIBC) && !defined(VT_NO_FLOAT)
/* Compact float -> decimal, ~6 significant digits with rounding. Follows the
   %g fixed-vs-scientific rule but is not shortest-round-trip; adequate for
   diagnostics and embedded UI. */
static void fmt_g(char *buf, size_t n, size_t *pos, double v) {
    if (__builtin_isnan(v)) { fmt_puts(buf, n, pos, "nan"); return; }
    if (v < 0) { fmt_putc(buf, n, pos, '-'); v = -v; }
    if (__builtin_isinf(v)) { fmt_puts(buf, n, pos, "inf"); return; }
    if (v == 0.0) { fmt_putc(buf, n, pos, '0'); return; }

    int e = 0; /* decimal exponent: v in [10^e, 10^(e+1)) */
    while (v >= 10.0) { v /= 10.0; e++; }
    while (v < 1.0) { v *= 10.0; e--; }

    int digits[6];
    int nd = 6;
    for (int i = 0; i < nd; i++) {
        int d = (int)v;
        if (d > 9) d = 9;
        digits[i] = d;
        v = (v - d) * 10.0;
    }
    if ((int)v >= 5) { /* round up on the discarded 7th digit */
        int i = nd - 1;
        for (;;) {
            if (++digits[i] < 10) break;
            digits[i] = 0;
            if (i == 0) { /* 9.99999 -> 10.0000: shift and bump exponent */
                for (int k = nd - 1; k > 0; k--) digits[k] = digits[k - 1];
                digits[0] = 1;
                e++;
                break;
            }
            i--;
        }
    }
    while (nd > 1 && digits[nd - 1] == 0) nd--; /* trim trailing zeros */

    if (e < -4 || e >= 6) { /* scientific */
        fmt_putc(buf, n, pos, (char)('0' + digits[0]));
        if (nd > 1) {
            fmt_putc(buf, n, pos, '.');
            for (int i = 1; i < nd; i++) fmt_putc(buf, n, pos, (char)('0' + digits[i]));
        }
        fmt_putc(buf, n, pos, 'e');
        fmt_putc(buf, n, pos, e < 0 ? '-' : '+');
        int ae = e < 0 ? -e : e;
        char eb[4];
        int ei = 0;
        if (ae == 0) eb[ei++] = '0';
        while (ae) { eb[ei++] = (char)('0' + ae % 10); ae /= 10; }
        if (ei < 2) eb[ei++] = '0'; /* printf-style two-digit exponent */
        while (ei) fmt_putc(buf, n, pos, eb[--ei]);
    } else if (e >= 0) { /* fixed, magnitude >= 1 */
        for (int i = 0; i < nd; i++) {
            if (i == e + 1) fmt_putc(buf, n, pos, '.');
            fmt_putc(buf, n, pos, (char)('0' + digits[i]));
        }
        for (int i = nd; i <= e; i++) fmt_putc(buf, n, pos, '0'); /* pad integer part */
    } else { /* fixed, magnitude < 1: 0.00ddd */
        fmt_putc(buf, n, pos, '0');
        fmt_putc(buf, n, pos, '.');
        for (int i = 0; i < -e - 1; i++) fmt_putc(buf, n, pos, '0');
        for (int i = 0; i < nd; i++) fmt_putc(buf, n, pos, (char)('0' + digits[i]));
    }
}
#endif

static int vt_snprintf(char *buf, size_t n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    size_t pos = 0;
    for (const char *f = fmt; *f; f++) {
        if (*f != '%') { fmt_putc(buf, n, &pos, *f); continue; }
        f++;
        if (*f == '%') { fmt_putc(buf, n, &pos, '%'); continue; }
        if (*f == 's') { fmt_puts(buf, n, &pos, va_arg(ap, const char *)); continue; }
        if (*f == 'd') { fmt_i64(buf, n, &pos, (int64_t)va_arg(ap, int)); continue; }
        if (*f == 'g') {
            double dv = va_arg(ap, double);
#if defined(VT_NO_LIBC)
#if defined(VT_NO_FLOAT)
            (void)dv;
            fmt_puts(buf, n, &pos, "<float>");
#else
            fmt_g(buf, n, &pos, dv);
#endif
#else
            char t[40];
            snprintf(t, sizeof t, "%g", dv);
            fmt_puts(buf, n, &pos, t);
#endif
            continue;
        }
        if (*f == 'l' && f[1] == 'l') {
            f += 2;
            if (*f == 'd') fmt_i64(buf, n, &pos, va_arg(ap, long long));
            else if (*f == 'u') fmt_u64(buf, n, &pos, va_arg(ap, unsigned long long));
            continue;
        }
        /* unrecognized specifier: emit it verbatim */
        fmt_putc(buf, n, &pos, '%');
        fmt_putc(buf, n, &pos, *f);
    }
    if (n) buf[pos < n ? pos : n - 1] = '\0';
    va_end(ap);
    return (int)pos;
}

/* ---- object counts (vyto_rt_objstats.c) ----
   On in debug builds and --objstats release builds (-DVT_OBJSTATS); never on
   a freestanding target. Off, every hook below is an empty macro. */
#if defined(VT_OBJSTATS) && !defined(VT_NO_LIBC)
#define VT_OS_ON 1
static void vt_os_made(const VtType *t);
static void vt_os_freed(const VtType *t);
static void vt_os_kept(const VtType *t);
static void vt_objstats_init(void);
#define VT_OS_MADE(t) vt_os_made(t)
#define VT_OS_FREED(t) vt_os_freed(t)
#define VT_OS_KEPT(t) vt_os_kept(t)
#else
#define VT_OS_MADE(t) ((void)0)
#define VT_OS_FREED(t) ((void)0)
#define VT_OS_KEPT(t) ((void)0)
#endif

/* ---- core RC ---- */

void *vt_alloc(size_t size, const VtType *type) {
    VtObj *o = vt_host_alloc(size); /* zeroed */
    if (!o) vt_oom();
    o->rc = 1;
    o->type = type;
    VT_OS_MADE(type);
    return o;
}

/* ---- regions (Phase 2) ---- */
#define VT_REGION_CHUNK (64u * 1024u)
struct VtRegionChunk { VtRegionChunk *next; }; /* header; object bytes follow */

void vt_region_open(VtRegion *r) { r->bump = NULL; r->end = NULL; r->chunks = NULL; }

static void region_grow(VtRegion *r, size_t need) {
    size_t csz = VT_REGION_CHUNK;
    if (need + sizeof(VtRegionChunk) > csz) csz = need + sizeof(VtRegionChunk);
    VtRegionChunk *c = vt_host_alloc(csz); /* zeroed */
    if (!c) vt_oom();
    c->next = r->chunks;
    r->chunks = c;
    r->bump = (char *)c + sizeof(VtRegionChunk);
    r->end = (char *)c + csz;
}

void *vt_ralloc(VtRegion *r, size_t size, const VtType *type) {
    size = (size + 7u) & ~(size_t)7u; /* 8-align the next slot */
    if (r->bump + size > r->end) region_grow(r, size);
    VtObj *o = (VtObj *)r->bump;
    r->bump += size;
    o->rc = VT_RC_REGION; /* negative => retain/release no-op, never freed alone */
    o->type = type;
    return o; /* remaining bytes already zero (chunk came zeroed) */
}

void vt_region_close(VtRegion *r) {
    VtRegionChunk *c = r->chunks;
    while (c) {
        VtRegionChunk *n = c->next;
#ifdef VT_REGION_POISON
        /* debug: scribble freed arena bytes so a mistaken use-after-close reads
           garbage loudly instead of stale-but-plausible data */
        memset(c, 0xDE, sizeof *c);
#endif
        vt_host_free(c);
        c = n;
    }
    r->bump = NULL;
    r->end = NULL;
    r->chunks = NULL;
}

/* ---- auto-zeroing weak references ----
   A `weak` field stores a raw, non-owning T*. We record the address of every
   such slot in a side table keyed by the target object; when the target is
   freed, every slot that pointed at it is nulled. A stale weak read then yields
   null (a clean crash on use) instead of a dangling pointer into freed memory.
   Single-threaded: the table is unguarded, matching the current RC model. */
typedef struct WeakNode {
    void **slot;
    struct WeakNode *next;
} WeakNode;

typedef struct WeakEntry {
    void *target;
    WeakNode *slots;
    struct WeakEntry *next; /* bucket chain */
} WeakEntry;

#define VT_WEAK_BUCKETS 1024
static WeakEntry *vt_weak_tab[VT_WEAK_BUCKETS];
static int64_t vt_weak_live; /* registered slots; 0 => release skips the probe */

static size_t weak_hash(void *p) {
    uintptr_t x = (uintptr_t)p >> 4; /* drop alignment bits */
    return (size_t)(x & (VT_WEAK_BUCKETS - 1));
}

static void weak_detach(void **slot, void *target) {
    WeakEntry **pe = &vt_weak_tab[weak_hash(target)];
    for (WeakEntry *e = *pe; e; pe = &e->next, e = e->next) {
        if (e->target != target) continue;
        for (WeakNode **pn = &e->slots; *pn; pn = &(*pn)->next) {
            if ((*pn)->slot == slot) {
                WeakNode *n = *pn;
                *pn = n->next;
                vt_host_free(n);
                vt_weak_live--;
                break;
            }
        }
        if (!e->slots) { *pe = e->next; vt_host_free(e); }
        return;
    }
}

static void weak_attach(void **slot, void *target) {
    size_t h = weak_hash(target);
    WeakEntry *e = vt_weak_tab[h];
    for (; e; e = e->next) if (e->target == target) break;
    if (!e) {
        e = vt_host_alloc(sizeof *e);
        if (!e) vt_oom();
        e->target = target;
        e->next = vt_weak_tab[h];
        vt_weak_tab[h] = e;
    }
    WeakNode *n = vt_host_alloc(sizeof *n);
    if (!n) vt_oom();
    n->slot = slot;
    n->next = e->slots;
    e->slots = n;
    vt_weak_live++;
}

/* Assign `target` into a weak slot, keeping the registry in step. */
void vt_weak_set(void **slot, void *target) {
    void *old = *slot;
    if (old == target) return;
    if (old) weak_detach(slot, old);
    *slot = target;
    if (target) weak_attach(slot, target);
}

/* Unregister a weak slot whose owner is being torn down, so the registry never
   holds the address of freed memory. Called from a class deinit per weak field. */
void vt_weak_drop(void **slot) {
    void *old = *slot;
    if (old) weak_detach(slot, old);
    *slot = 0;
}

/* Null every weak slot pointing at `target`; called as `target` is freed. */
static void vt_weak_on_free(void *target) {
    WeakEntry **pe = &vt_weak_tab[weak_hash(target)];
    for (WeakEntry *e = *pe; e; pe = &e->next, e = e->next) {
        if (e->target != target) continue;
        for (WeakNode *n = e->slots; n;) {
            WeakNode *nx = n->next;
            *n->slot = 0;
            vt_host_free(n);
            vt_weak_live--;
            n = nx;
        }
        *pe = e->next;
        vt_host_free(e);
        return;
    }
}

/* The last reference went away (non-atomic build: reached from the inline
   fast path in vyto_rt.h with rc == 1). */
void vt_release_last(VtObj *o) {
    o->rc = 0;
    if (vt_weak_live) vt_weak_on_free(o);
    VT_OS_FREED(o->type);
    if (o->type && o->type->deinit) o->type->deinit(o);
    vt_host_free(o);
}

/* Parenthesised name: vyto_rt.h defines vt_release as a function-like macro
   over the inline fast path, and this keeps the real symbol for callers that
   take its address or were compiled without the header. */
void (vt_release)(void *p) {
    if (!p) return;
    VtObj *o = (VtObj *)p;
    if (o->rc < 0) return; /* immortal */
#ifdef VT_ATOMIC_RC
    /* Release on the decrement, acquire before running the destructor, so a
       concurrent releaser's writes are visible to the thread that frees. */
    if (__atomic_fetch_sub(&o->rc, 1, __ATOMIC_RELEASE) == 1) {
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (vt_weak_live) vt_weak_on_free(o);
        VT_OS_FREED(o->type);
        if (o->type && o->type->deinit) o->type->deinit(o);
        vt_host_free(o);
    }
#else
    if (--o->rc == 0) vt_release_last(o);
#endif
}

void vt_free_now(void *p) { vt_host_free(p); }

bool vt_isa(const void *p, const VtType *t) {
    if (!p) return false;
    for (const VtType *ty = ((const VtObj *)p)->type; ty; ty = ty->parent)
        if (ty == t) return true;
    return false;
}

void *vt_checked_cast(void *p, const VtType *t, const char *file, int line) {
    if (!p) return NULL;
    if (!vt_isa(p, t)) {
        char buf[256];
        vt_snprintf(buf, sizeof buf, "%s:%d: panic: invalid cast from %s to %s\n", file, line,
                    ((VtObj *)p)->type->name, t->name);
        vt_puts_err(buf);
        vt_host_abort();
    }
    return p;
}

VT_NORETURN void vt_panic_c(const char *file, int line, const char *msg) {
    /* The message goes out whole, not through the fixed buffer: a panic that
       lists several problems (WinManifest.emit names every one) was cut off
       at 255 bytes, mid-sentence. Only the short prefix is formatted. */
    char buf[256];
    vt_snprintf(buf, sizeof buf, "%s:%d: panic: ", file, line);
    vt_puts_err(buf);
    vt_puts_err(msg ? msg : "(null)");
    vt_puts_err("\n");
    vt_host_abort();
}

/* ---- Windows: a GUI exe started from a console ----
   A program that opens windows is linked for the GUI subsystem (vytoc picks it
   when the program imports vyto/surface), so double-clicking it shows no
   console window. The price is that it gets no console either: started from
   cmd, its print() output would vanish. So when a standard stream has no
   handle, attach to the parent's console and reopen just that stream there.
   A stream that already has one (redirected to a file or pipe, as run.ps1
   does, or a console-subsystem exe) is left exactly as it is. Started from
   Explorer there is no parent console, AttachConsole fails, and nothing
   changes. */
#if defined(_WIN32) && !defined(VT_NO_LIBC)
#include <windows.h>
static int vt_std_missing(DWORD which) {
    HANDLE h = GetStdHandle(which);
    return h == NULL || h == INVALID_HANDLE_VALUE;
}
static void vt_attach_console(void) {
    int out = vt_std_missing(STD_OUTPUT_HANDLE), err = vt_std_missing(STD_ERROR_HANDLE);
    if (!out && !err) return;
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    if (out) freopen("CONOUT$", "w", stdout);
    if (err) freopen("CONOUT$", "w", stderr);
}
#endif

/* ---- command-line arguments ---- */
static int g_argc;
static char **g_argv;

#if defined(_WIN32) && !defined(VT_NO_LIBC)
#include "vyto_win.h"
/* main()'s argv on Windows is msvcrt's ANSI conversion of the command line: a
   character outside the code page arrives as '?', so `app.exe Zoë.txt` opens
   the wrong file. msvcrt also keeps the UTF-16 parse, using the same quoting
   rules, behind __wgetmainargs (exported by every msvcrt.dll, Windows 7
   included). Convert that once to UTF-8 and keep it for the process. */
typedef struct { int newmode; } vt_startupinfo;
extern int __wgetmainargs(int *argc, wchar_t ***argv, wchar_t ***envp,
                          int glob, vt_startupinfo *si);
static void vt_utf8_args(int *argc, char ***argv) {
    int wc = 0;
    wchar_t **wv = NULL, **we = NULL;
    vt_startupinfo si = {0};
    if (__wgetmainargs(&wc, &wv, &we, 0, &si) != 0 || !wv || wc <= 0) return;
    char **out = (char **)malloc(sizeof(char *) * ((size_t)wc + 1));
    if (!out) return;
    for (int i = 0; i < wc; i++) {
        out[i] = vt_utf8_from_w(wv[i]);
        if (!out[i]) { while (i--) free(out[i]); free(out); return; }
    }
    out[wc] = NULL;
    *argc = wc;
    *argv = out; /* process lifetime, like the CRT's own argv */
}
#endif

void vt_set_args(int argc, char **argv) {
#if defined(_WIN32) && !defined(VT_NO_LIBC)
    vt_attach_console();
    vt_utf8_args(&argc, &argv);
#endif
    g_argc = argc;
    g_argv = argv;
#ifdef VT_OS_ON
    vt_objstats_init();
#endif
}
VtArray *vt_args(void) {
    VtArray *a = vt_arr_new(sizeof(VtString *), true);
    for (int i = 1; i < g_argc; i++) { /* skip argv[0], the program name */
        VtString *s = vt_str_from_cstr(g_argv[i]);
        vt_arr_push(a, &s); /* push retains */
        vt_release(s);
    }
    return a;
}

/* ---- checked signed integer arithmetic ----
   Compute in the int64 domain (which holds any i8..i32 sum/product), detect
   i64 overflow, then range-check against the target type's [lo,hi]. GCC/Clang
   use __builtin_*_overflow; tcc/others fall back to portable sign tests. */
#if defined(__GNUC__) || defined(__clang__)
#define VT_HAS_OVF_BUILTINS 1
#endif

static void vt_overflow(const char *file, int line, const char *op) {
    char msg[64];
    vt_snprintf(msg, sizeof msg, "integer overflow in '%s'", op);
    vt_panic_c(file, line, msg);
}

static void vt_div_zero(const char *file, int line, const char *op) {
    char msg[64];
    vt_snprintf(msg, sizeof msg, "division by zero in '%s'", op);
    vt_panic_c(file, line, msg);
}

/* `n as SomeEnum` in a debug build: the caller has already compared v against
   every variant inline, so reaching here means it names none of them. */
int64_t vt_ck_enum(int64_t v, const char *ename, const char *file, int line) {
    char msg[96];
    vt_snprintf(msg, sizeof msg, "%lld is not a variant of enum '%s'", (long long)v, ename);
    vt_panic_c(file, line, msg);
    return v;
}

/* `Enum.parse(s)` where s names no variant. Unlike vt_ck_enum this fires in
   release builds too: the caller asked for a variant and there is no in-band
   value to hand back, so continuing would fabricate one. has() is the way to
   ask without risking this. */
int64_t vt_enum_parse_fail(VtString *s, const char *ename, const char *file, int line) {
    char msg[160];
    /* The name is file- or network-supplied, so bound what we echo. vt_snprintf
       has no precision specifier, so truncate by copy; data is NUL-terminated. */
    char got[64];
    size_t n = s && s->len > 0 ? (size_t)s->len : 0;
    if (n > sizeof got - 1) n = sizeof got - 1;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s->data[i];
        /* The name came from outside the program; keep escape sequences out of
           the panic line rather than letting them reach a terminal. */
        got[i] = (ch < 0x20 || ch == 0x7f) ? '?' : (char)ch;
    }
    got[n] = '\0';
    vt_snprintf(msg, sizeof msg, "\"%s\" is not a variant of enum '%s'", got, ename);
    vt_panic_c(file, line, msg);
    return 0;
}

/* Signed divide/modulo: trap zero divisor (would SIGFPE) and the INT_MIN/-1
   overflow (C UB), then range-check the quotient against the target type. */
int64_t vt_ck_div(int64_t a, int64_t b, int64_t lo, int64_t hi, const char *file, int line) {
    if (b == 0) vt_div_zero(file, line, "/");
    if (b == -1 && a == INT64_MIN) vt_overflow(file, line, "/");
    int64_t r = a / b;
    if (r < lo || r > hi) vt_overflow(file, line, "/");
    return r;
}

int64_t vt_ck_mod(int64_t a, int64_t b, const char *file, int line) {
    if (b == 0) vt_div_zero(file, line, "%");
    if (b == -1) return 0; /* a % -1 is 0; dodge the INT_MIN/-1 UB */
    return a % b;
}

uint64_t vt_ck_udiv(uint64_t a, uint64_t b, const char *file, int line) {
    if (b == 0) vt_div_zero(file, line, "/");
    return a / b;
}

uint64_t vt_ck_umod(uint64_t a, uint64_t b, const char *file, int line) {
    if (b == 0) vt_div_zero(file, line, "%");
    return a % b;
}

int64_t vt_ck_add(int64_t a, int64_t b, int64_t lo, int64_t hi, const char *file, int line) {
    int64_t r;
#ifdef VT_HAS_OVF_BUILTINS
    bool of = __builtin_add_overflow(a, b, &r);
#else
    r = (int64_t)((uint64_t)a + (uint64_t)b);
    bool of = ((a ^ r) & (b ^ r)) < 0; /* operands same sign, result differs */
#endif
    if (of || r < lo || r > hi) vt_overflow(file, line, "+");
    return r;
}

int64_t vt_ck_sub(int64_t a, int64_t b, int64_t lo, int64_t hi, const char *file, int line) {
    int64_t r;
#ifdef VT_HAS_OVF_BUILTINS
    bool of = __builtin_sub_overflow(a, b, &r);
#else
    r = (int64_t)((uint64_t)a - (uint64_t)b);
    bool of = ((a ^ b) & (a ^ r)) < 0;
#endif
    if (of || r < lo || r > hi) vt_overflow(file, line, "-");
    return r;
}

int64_t vt_ck_mul(int64_t a, int64_t b, int64_t lo, int64_t hi, const char *file, int line) {
    int64_t r;
#ifdef VT_HAS_OVF_BUILTINS
    bool of = __builtin_mul_overflow(a, b, &r);
#else
    r = (int64_t)((uint64_t)a * (uint64_t)b);
    bool of = (a != 0) && (r / a != b || (a == -1 && b == INT64_MIN));
#endif
    if (of || r < lo || r > hi) vt_overflow(file, line, "*");
    return r;
}

int64_t vt_ck_neg(int64_t a, int64_t lo, int64_t hi, const char *file, int line) {
    if (a == INT64_MIN) vt_overflow(file, line, "-");
    int64_t r = -a;
    if (r < lo || r > hi) vt_overflow(file, line, "-");
    return r;
}

static void vt_bad_shift(const char *file, int line, int64_t b, int bits) {
    char msg[64];
    vt_snprintf(msg, sizeof msg, "shift amount %lld out of range [0, %d)", (long long)b, bits);
    vt_panic_c(file, line, msg);
}

int64_t vt_ck_shl(int64_t a, int64_t b, int bits, const char *file, int line) {
    if (b < 0 || b >= bits) vt_bad_shift(file, line, b, bits);
    return (int64_t)((uint64_t)a << b); /* wraps like the release-mode C operator */
}

int64_t vt_ck_shr(int64_t a, int64_t b, int bits, const char *file, int line) {
    if (b < 0 || b >= bits) vt_bad_shift(file, line, b, bits);
    return a >> b;
}

uint64_t vt_ck_shru(uint64_t a, int64_t b, int bits, const char *file, int line) {
    if (b < 0 || b >= bits) vt_bad_shift(file, line, b, bits);
    return a >> b;
}

VT_NORETURN void vt_panic(const char *file, int line, VtString *msg) {
    vt_panic_c(file, line, msg ? msg->data : "(null)");
}

/* ---- strings ---- */

static void str_deinit(void *self) { (void)self; }
/* Not static: VT_STR_LIT_DECL (vyto_rt.h) points emitted literals at it. */
const VtType vt_string_type = {"string", str_deinit, NULL, NULL};

/* Not zeroed: every caller fills all len bytes, and the header and the NUL are
   written here. */
static VtString *str_alloc(int64_t len) {
    VtString *s = vt_host_alloc_raw(sizeof(VtString) + (size_t)len + 1);
    if (!s) vt_oom();
    s->hdr.rc = 1;
    s->hdr.type = &vt_string_type;
    VT_OS_MADE(&vt_string_type);
    s->len = len;
    s->data[len] = 0;
    return s;
}

VtString *vt_str_new(const char *bytes, int64_t len) {
    VtString *s = str_alloc(len);
    memcpy(s->data, bytes, (size_t)len);
    return s;
}

VtString *vt_str_immortal(const char *bytes, int64_t len) {
    VtString *s = vt_str_new(bytes, len);
    s->hdr.rc = -1;
    VT_OS_KEPT(&vt_string_type);
    return s;
}

VtString *vt_str_concat(VtString *a, VtString *b) {
    int64_t la = a ? a->len : 0, lb = b ? b->len : 0;
    VtString *s = str_alloc(la + lb);
    if (a) memcpy(s->data, a->data, (size_t)la);
    if (b) memcpy(s->data + la, b->data, (size_t)lb);
    return s;
}

/* Join n parts in a single allocation — what a template literal lowers to.
   Chaining vt_str_concat instead costs one allocation per part and recopies the
   whole prefix each time; this measures once and copies once.

   Parts are BORROWED: neither retained nor released. The caller owns them (the
   emitter spills each freshly-built part into a temp it releases at the end of
   the statement, and literal chunks are immortals). NULL counts as empty, as in
   vt_str_concat above. */
VtString *vt_str_join(int n, VtString **parts) {
    int64_t total = 0;
    for (int i = 0; i < n; i++)
        if (parts[i]) total += parts[i]->len;
    VtString *s = str_alloc(total);
    char *d = s->data;
    for (int i = 0; i < n; i++) {
        VtString *p = parts[i];
        if (p && p->len) { memcpy(d, p->data, (size_t)p->len); d += p->len; }
    }
    return s;
}

bool vt_str_eq(VtString *a, VtString *b) {
    if (a == b) return true;
    if (!a || !b) return false;
    return a->len == b->len && memcmp(a->data, b->data, (size_t)a->len) == 0;
}

/* Decimal int64 into buf (no NUL), returning the length. Two digits per step
   from a 200-byte table, so 123456 costs three divides instead of six -- and,
   more to the point, no trip through vt_snprintf's format interpreter, which
   was most of the cost of `"k" + i` (35 ns vs 10 ns for plain C). Handles
   INT64_MIN by negating in unsigned. buf must hold 20 bytes. */
static const char vt_digits2[201] =
    "00010203040506070809101112131415161718192021222324252627282930313233343536373839"
    "40414243444546474849505152535455565758596061626364656667686970717273747576777879"
    "8081828384858687888990919293949596979899";
static int vt_fmt_i64(char *buf, int64_t v) {
    char tmp[20];
    char *p = tmp + sizeof tmp;
    uint64_t u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    while (u >= 100) {
        unsigned d = (unsigned)(u % 100) * 2;
        u /= 100;
        *--p = vt_digits2[d + 1];
        *--p = vt_digits2[d];
    }
    if (u >= 10) {
        unsigned d = (unsigned)u * 2;
        *--p = vt_digits2[d + 1];
        *--p = vt_digits2[d];
    } else {
        *--p = (char)('0' + u);
    }
    int n = 0;
    if (v < 0) buf[n++] = '-';
    int k = (int)(tmp + sizeof tmp - p);
    memcpy(buf + n, p, (size_t)k);
    return n + k;
}

VtString *vt_str_from_int(int64_t v) {
    char buf[24];
    int n = vt_fmt_i64(buf, v);
    return vt_str_new(buf, n);
}

/* Fused string + int concat: one allocation instead of vt_str_from_int (alloc)
   then vt_str_concat (alloc). Same result as concat(a, from_int(v)). */
VtString *vt_str_concat_int(VtString *a, int64_t v) {
    char buf[24];
    int n = vt_fmt_i64(buf, v);
    int64_t la = a ? a->len : 0;
    VtString *s = str_alloc(la + n);
    if (a) memcpy(s->data, a->data, (size_t)la);
    memcpy(s->data + la, buf, (size_t)n);
    return s;
}

VtString *vt_str_from_float(double v) {
    char buf[40];
    int n = vt_snprintf(buf, sizeof buf, "%g", v);
    return vt_str_new(buf, n);
}

VtString *vt_str_from_bool(bool v) { return vt_str_new(v ? "true" : "false", v ? 4 : 5); }

/* The range is checked. It was not: strbytes(b, n) copied n bytes from b's
   buffer whatever b's length, so a length past the end read the heap beyond it
   into the string, and a negative one made a string of negative length. */
VtString *vt_strbytes(VtArray *a, int64_t lo, int64_t hi, const char *file, int line) {
    if (!a) vt_panic_c(file, line, "strbytes of null array");
    if (lo < 0 || hi < lo || hi > a->len) {
        char buf[96];
        vt_snprintf(buf, sizeof buf, "strbytes [%lld, %lld) out of bounds (len %lld)",
                    (long long)lo, (long long)hi, (long long)a->len);
        vt_panic_c(file, line, buf);
    }
    return vt_str_new(a->data + lo, hi - lo);
}

VtString *vt_str_from_cstr(const char *p) {
    if (!p) return vt_str_new("", 0);
    return vt_str_new(p, (int64_t)strlen(p));
}

VtString *vt_str_slice(VtString *s, int64_t lo, int64_t hi, const char *file, int line) {
    if (!s) vt_panic_c(file, line, "slice of null string");
    int64_t len = s->len;
    if (lo < 0 || hi < lo || hi > len) {
        char buf[96];
        vt_snprintf(buf, sizeof buf, "slice [%lld, %lld) out of bounds (len %lld)", (long long)lo,
                    (long long)hi, (long long)len);
        vt_panic_c(file, line, buf);
    }
    return vt_str_new(s->data + lo, hi - lo);
}

VT_NORETURN void vt_str_oob(const char *file, int line) {
    vt_panic_c(file, line, "string index out of bounds");
}

void vt_print(VtString *s) {
    if (s) vt_host_write(s->data, (size_t)s->len);
    vt_host_write("\n", 1);
}

/* ---- file I/O ----
   Needs a hosted filesystem. Under VT_NO_FS the symbols remain (so programs
   that never touch File still link) but each panics or reports absence. */
#ifndef VT_NO_FS

static FILE *file_open(VtString *path, const char *mode, const char *file, int line) {
    FILE *f = vt_fopen(vt_str_cstr(path), mode);
    if (!f) {
        char buf[512];
        vt_snprintf(buf, sizeof buf, "cannot open file: %s", vt_str_cstr(path));
        vt_panic_c(file, line, buf);
    }
    return f;
}

/* The size of an open file, for readfile's one-read fast path; -1 when it
   cannot be known (a pipe). Plain ftell returns a C long, which is 32 bits on
   Windows, so a file past 2 GB used to report -1 there and fall back to the
   doubling path at twice the memory. _fseeki64 is in Windows 7's msvcrt;
   _ftelli64 is not, but fgetpos is, and its fpos_t is a 64-bit offset. */
static int64_t file_size_hint(FILE *f) {
#ifdef _WIN32
    if (_fseeki64(f, 0, SEEK_END) != 0) return -1;
    fpos_t p;
    int64_t n = fgetpos(f, &p) == 0 ? (int64_t)p : -1;
    if (_fseeki64(f, 0, SEEK_SET) != 0) return -1;
    return n;
#else
    if (fseek(f, 0, SEEK_END) != 0) return -1;
    long n = ftell(f);
    if (fseek(f, 0, SEEK_SET) != 0) return -1;
    return (int64_t)n;
#endif
}

/* fread/fwrite of a large buffer in 1 GiB pieces. msvcrt's underlying
   _read/_write take an unsigned int count, so one call of 4 GB or more is not
   safe to hand it; the chunking costs nothing anywhere else. */
#define VT_IO_CHUNK ((size_t)1 << 30)
static size_t fread_big(void *p, size_t n, FILE *f) {
    size_t got = 0;
    while (got < n) {
        size_t want = n - got < VT_IO_CHUNK ? n - got : VT_IO_CHUNK;
        size_t r = fread((char *)p + got, 1, want, f);
        got += r;
        if (r < want) break;
    }
    return got;
}
static size_t fwrite_big(const void *p, size_t n, FILE *f) {
    size_t put = 0;
    while (put < n) {
        size_t want = n - put < VT_IO_CHUNK ? n - put : VT_IO_CHUNK;
        size_t r = fwrite((const char *)p + put, 1, want, f);
        put += r;
        if (r < want) break;
    }
    return put;
}

/* readfile, and file_read when `soft`: then a path that cannot be opened or
   read gives NULL instead of a panic. Running out of memory panics either
   way; it is not something the caller can do anything about. */
static VtString *file_read_impl(VtString *path, const char *file, int line, bool soft) {
    /* Embedded asset (--with-assets) shadows disk: readfile/readlines and any
       config/JSON built on them resolve from the binary when a key matches. */
    const unsigned char *ad; long alen;
    if (vt_vfs_get(vt_str_cstr(path), &ad, &alen)) {
        VtString *s = str_alloc((int64_t)alen);
        memcpy(s->data, ad, (size_t)alen);
        return s;
    }
    FILE *f = soft ? vt_fopen(vt_str_cstr(path), "rb") : file_open(path, "rb", file, line);
    if (!f) return NULL;
#ifndef _WIN32
    /* A directory opens fine on POSIX, and seeking to its end reports a
       size such as INT64_MAX (ext4's hash offsets), which the fast path then
       tried to allocate: "out of memory". Windows' fopen refuses one. */
    {
        struct stat st;
        if (fstat(fileno(f), &st) == 0 && S_ISDIR(st.st_mode)) {
            fclose(f);
            if (soft) return NULL;
            char buf[512];
            vt_snprintf(buf, sizeof buf, "cannot read a directory as a file: %s", vt_str_cstr(path));
            vt_panic_c(file, line, buf);
        }
    }
#endif
    /* Fast path: a regular file whose size is known is read ONCE, straight into
       the result string. The growing-buffer path below copies every byte
       twice (realloc doubling, then into the string) and peaks at ~2x the
       file size; on a 55 MB log this halved readfile's time and dropped the
       ~55 MB transient buffer entirely.

       A seek rather than fstat so Windows needs nothing extra. It is only a
       hint: a size of 0 (/proc, /sys) or a failed seek (pipes) falls back to
       the growing path, and a file that grows mid-read is caught by the extra
       byte probe and finished there too. */
    size_t cap = 65536, len = 0;
    char *buf = NULL;
    int64_t hint = file_size_hint(f);
    if (hint > 0) {
        VtString *s = str_alloc(hint);
        size_t got = fread_big(s->data, (size_t)hint, f);
        int extra = (got == (size_t)hint) ? fgetc(f) : EOF;
        if (extra == EOF) {
            if (ferror(f)) {
                vt_release(s); fclose(f);
                if (soft) return NULL;
                vt_panic_c(file, line, "error reading file");
            }
            fclose(f);
            s->len = (int64_t)got; /* shrank under us: keep what was there */
            s->data[got] = 0;
            return s;
        }
        /* Grew while we read it: carry on in the general loop. */
        cap = (size_t)hint * 2 + 65536;
        buf = vt_host_alloc(cap);
        if (!buf) { vt_release(s); fclose(f); vt_panic_c(file, line, "out of memory reading file"); }
        memcpy(buf, s->data, got);
        buf[got] = (char)extra;
        len = got + 1;
        vt_release(s);
    } else {
        buf = vt_host_alloc(cap);
        if (!buf) { fclose(f); vt_panic_c(file, line, "out of memory reading file"); }
    }
    for (;;) {
        if (len == cap) {
            cap *= 2;
            char *nb = vt_host_realloc(buf, cap);
            if (!nb) { vt_host_free(buf); fclose(f); vt_panic_c(file, line, "out of memory reading file"); }
            buf = nb;
        }
        size_t got = fread_big(buf + len, cap - len, f);
        len += got;
        if (got == 0) break; /* EOF or error */
    }
    if (ferror(f)) {
        vt_host_free(buf); fclose(f);
        if (soft) return NULL;
        vt_panic_c(file, line, "error reading file");
    }
    fclose(f);
    VtString *s = str_alloc((int64_t)len);
    memcpy(s->data, buf, len);
    vt_host_free(buf);
    return s;
}

VtString *vt_file_read(VtString *path, const char *file, int line) {
    return file_read_impl(path, file, line, false);
}

VtString *vt_file_read_soft(VtString *path) { return file_read_impl(path, "", 0, true); }

bool vt_file_write(VtString *path, VtString *data, bool append) {
    FILE *f = vt_fopen(vt_str_cstr(path), append ? "ab" : "wb");
    if (!f) return false;
    size_t n = data ? (size_t)data->len : 0;
    bool ok = fwrite_big(data ? data->data : "", n, f) == n;
    return (fclose(f) == 0) && ok;
}

static VtArray *file_lines_impl(VtString *path, const char *file, int line, bool soft) {
    VtString *whole = file_read_impl(path, file, line, soft);
    if (!whole) return NULL;
    VtArray *a = vt_arr_new(sizeof(VtString *), true);
    const char *p = whole->data, *end = whole->data + whole->len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *stop = nl ? nl : end;
        size_t l = (size_t)(stop - p);
        if (l > 0 && stop[-1] == '\r') l--; /* CRLF */
        VtString *s = vt_str_new(p, (int64_t)l);
        vt_arr_push(a, &s); /* push retains */
        vt_release(s);
        if (!nl) break;
        p = nl + 1;
    }
    vt_release(whole);
    return a;
}

VtArray *vt_file_lines(VtString *path, const char *file, int line) {
    return file_lines_impl(path, file, line, false);
}

VtArray *vt_file_lines_soft(VtString *path) { return file_lines_impl(path, "", 0, true); }

static int cstr_cmp(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static char **dir_names_push(char **names, int *n, int *cap, const char *name) {
    if (*n == *cap) {
        *cap *= 2;
        names = vt_host_realloc(names, (size_t)*cap * sizeof *names);
        if (!names) vt_oom();
    }
    size_t len = strlen(name) + 1;
    names[*n] = vt_host_alloc(len);
    if (!names[*n]) vt_oom();
    memcpy(names[*n], name, len);
    (*n)++;
    return names;
}

/* Directory entry names, sorted ascending. listdir excludes "." and keeps
   "..", as it always has; dir_list (`soft`) excludes both and gives NULL for
   a directory it cannot open instead of panicking. */
static VtArray *dir_list_impl(VtString *path, const char *file, int line, bool soft) {
    const char *dir = vt_str_cstr(path);
    int n = 0, cap = 256;
    char **names = vt_host_alloc((size_t)cap * sizeof *names);
    if (!names) vt_oom();
#ifdef _WIN32
    /* The W API, so non-ASCII directory and entry names survive: the names
       come back UTF-16 and are handed to Vyto as UTF-8. */
    size_t dl = strlen(dir);
    char *pat = vt_host_alloc(dl + 3);
    if (!pat) vt_oom();
    memcpy(pat, dir, dl);
    memcpy(pat + dl, "\\*", 3);
    VtWBuf wp;
    vt_wbuf_from(&wp, pat);
    vt_host_free(pat);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wp.p, &fd);
    vt_wbuf_free(&wp);
    if (h == INVALID_HANDLE_VALUE) {
        if (soft) { vt_host_free(names); return NULL; }
        char buf[512];
        vt_snprintf(buf, sizeof buf, "cannot open directory: %s", dir);
        vt_panic_c(file, line, buf);
    }
    do {
        if (fd.cFileName[0] == L'.' && fd.cFileName[1] == 0) continue;
        if (soft && fd.cFileName[0] == L'.' && fd.cFileName[1] == L'.' && fd.cFileName[2] == 0)
            continue;
        char *u = vt_utf8_from_w(fd.cFileName);
        if (!u) vt_oom();
        names = dir_names_push(names, &n, &cap, u);
        free(u);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) {
        if (soft) { vt_host_free(names); return NULL; }
        char buf[512];
        vt_snprintf(buf, sizeof buf, "cannot open directory: %s", dir);
        vt_panic_c(file, line, buf);
    }
    struct dirent *de;
    while ((de = readdir(d))) {
        if (strcmp(de->d_name, ".") == 0) continue;
        if (soft && strcmp(de->d_name, "..") == 0) continue;
        names = dir_names_push(names, &n, &cap, de->d_name);
    }
    closedir(d);
#endif
    qsort(names, (size_t)n, sizeof names[0], cstr_cmp);
    VtArray *a = vt_arr_new(sizeof(VtString *), true);
    for (int i = 0; i < n; i++) {
        VtString *s = vt_str_from_cstr(names[i]);
        vt_arr_push(a, &s); /* push retains */
        vt_release(s);
        vt_host_free(names[i]);
    }
    vt_host_free(names);
    return a;
}

VtArray *vt_dir_list(VtString *path, const char *file, int line) {
    return dir_list_impl(path, file, line, false);
}

VtArray *vt_dir_list_soft(VtString *path) { return dir_list_impl(path, "", 0, true); }

bool vt_is_dir(VtString *path) {
    const char *p = vt_str_cstr(path);
#ifdef _WIN32
    VtWBuf w;
    vt_wbuf_from(&w, p);
    DWORD a = GetFileAttributesW(w.p);
    vt_wbuf_free(&w);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

#else /* VT_NO_FS: no hosted filesystem */

static const char vt_no_fs_msg[] = "no filesystem in this build";
VtString *vt_file_read(VtString *path, const char *file, int line) {
    (void)path;
    vt_panic_c(file, line, vt_no_fs_msg);
    return NULL;
}
bool vt_file_write(VtString *path, VtString *data, bool append) {
    (void)path; (void)data; (void)append;
    return false;
}
VtArray *vt_file_lines(VtString *path, const char *file, int line) {
    (void)path;
    vt_panic_c(file, line, vt_no_fs_msg);
    return NULL;
}
VtArray *vt_dir_list(VtString *path, const char *file, int line) {
    (void)path;
    vt_panic_c(file, line, vt_no_fs_msg);
    return NULL;
}
bool vt_is_dir(VtString *path) { (void)path; return false; }
VtString *vt_file_read_soft(VtString *path) { (void)path; return NULL; }
VtArray *vt_file_lines_soft(VtString *path) { (void)path; return NULL; }
VtArray *vt_dir_list_soft(VtString *path) { (void)path; return NULL; }

#endif /* VT_NO_FS */

/* ---- arrays ---- */

static void arr_deinit(void *self) {
    VtArray *a = self;
    if (a->owner) {
        /* Borrowed pages: never touch the elements, never free the buffer --
           just drop the lender. Views are elem_ref == false by construction
           (vt_arr_view enforces it); the early return states that invariant
           rather than relying on the loop below being dead by luck. */
        vt_release(a->owner);
        return;
    }
    if (a->elem_ref)
        for (int64_t i = 0; i < a->len; i++)
            vt_release(*(void **)(a->data + i * a->elem_size));
    vt_host_free(a->data);
}
static const VtType vt_array_type = {"array", arr_deinit, NULL, NULL};

VtArray *vt_arr_new(int32_t elem_size, bool elem_ref) {
    VtArray *a = vt_alloc(sizeof(VtArray), &vt_array_type);
    a->elem_size = elem_size;
    a->elem_ref = elem_ref;
    return a;
}

/* Stable merge sort over an array's raw elements, with a caller-supplied
   comparator. Bottom-up so there is no recursion, and stable because a merge
   takes from the left run whenever the two compare equal.

   This replaces an inline insertion sort that was emitted per call site. That
   sort was stable and correct, and O(n^2): sorting a million-row column with it
   is tens of seconds. Stability is a documented property of `arr.sort`, so the
   fix is merge sort rather than quicksort — the promise is kept and the
   complexity is not.

   Falls back to insertion sort if the scratch buffer cannot be had, so sorting
   never fails for want of memory; it only gets slow. */
void vt_arr_msort(VtArray *a, VtCmpFn cmp, void *env) {
    if (!a || a->len < 2) return;
    int64_t n = a->len;
    int32_t es = a->elem_size;
    char *base = a->data;

    char *buf = vt_host_alloc((size_t)n * (size_t)es);
    if (!buf) {
        for (int64_t i = 1; i < n; i++) {
            int64_t j = i - 1;
            while (j >= 0 && cmp(env, base + j * es, base + i * es) > 0) j--;
            j++;
            if (j != i) {
                /* rotate element i down to j, one element at a time: no scratch
                   is available, which is why we are on this path at all */
                for (int64_t k = i; k > j; k--) {
                    for (int32_t b = 0; b < es; b++) {
                        char t = base[k * es + b];
                        base[k * es + b] = base[(k - 1) * es + b];
                        base[(k - 1) * es + b] = t;
                    }
                }
            }
        }
        return;
    }

    char *from = base, *to = buf;
    for (int64_t w = 1; w < n; w *= 2) {
        for (int64_t lo = 0; lo < n; lo += 2 * w) {
            int64_t mid = lo + w, hi = lo + 2 * w;
            if (mid > n) mid = n;
            if (hi > n) hi = n;
            int64_t i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                /* take the RIGHT run only when it is strictly smaller: ties go
                   left, which is what makes this stable */
                if (cmp(env, from + j * es, from + i * es) < 0)
                    memcpy(to + k++ * es, from + j++ * es, (size_t)es);
                else
                    memcpy(to + k++ * es, from + i++ * es, (size_t)es);
            }
            while (i < mid) memcpy(to + k++ * es, from + i++ * es, (size_t)es);
            while (j < hi)  memcpy(to + k++ * es, from + j++ * es, (size_t)es);
        }
        char *t = from; from = to; to = t;
    }
    if (from != base) memcpy(base, from, (size_t)n * (size_t)es);
    vt_host_free(buf);
}

/* Lexicographic comparison of two byte ranges, in place. memcmp over the common
   prefix, then the shorter range first.

   Without this, comparing two substrings means materialising both — two
   allocations per comparison, which in a sort is two per comparison times
   n log n. Ranges are clamped rather than trusted: a caller that computes an
   offset wrongly gets a defined answer, not a read outside the buffer. */
int64_t vt_byte_comp(VtString *a, int64_t alo, int64_t ahi,
                     VtString *b, int64_t blo, int64_t bhi) {
    int64_t an = a ? a->len : 0, bn = b ? b->len : 0;
    if (alo < 0) alo = 0;
    if (blo < 0) blo = 0;
    if (ahi > an) ahi = an;
    if (bhi > bn) bhi = bn;
    if (ahi < alo) ahi = alo;
    if (bhi < blo) bhi = blo;

    int64_t la = ahi - alo, lb = bhi - blo;
    int64_t m = la < lb ? la : lb;
    if (m > 0) {
        int r = memcmp(a->data + alo, b->data + blo, (size_t)m);
        if (r) return r < 0 ? -1 : 1;
    }
    if (la < lb) return -1;
    if (la > lb) return 1;
    return 0;
}

VtArray *vt_arr_bytes(int64_t n) {
    VtArray *a = vt_arr_new(1, false);
    if (n < 0) n = 0;
    a->data = vt_host_alloc((size_t)n ? (size_t)n : 1); /* zeroed */
    if (!a->data) vt_oom();
    a->len = a->cap = n;
    return a;
}

VtArray *vt_arr_view(void *data, int64_t len, int32_t elem_size, void *owner, int readonly) {
    /* Every precondition here is a memory-safety one: get any of them wrong and
       the result is an array the runtime will happily index out of the mapping,
       or free a pointer it does not own. Fail loudly at construction instead. */
    /* No caller file/line: vt_arr_view is reached only through an extern "C"
       declaration, so a failure here is a bug in the binding, not at a Vyto
       source line. Name this file instead. */
    if (elem_size <= 0)
        vt_panic_c(__FILE__, __LINE__, "array view with a non-positive element size");
    if (len < 0) vt_panic_c(__FILE__, __LINE__, "array view with a negative length");
    if (!owner) vt_panic_c(__FILE__, __LINE__, "array view with no owner (it would dangle)");
    /* vt_arr_at, the for-in load and the inlined sort all compute
       i * elem_size unchecked, so the whole span must fit in an int64_t. */
    if (len > (int64_t)9223372036854775807LL / elem_size)
        vt_panic_c(__FILE__, __LINE__, "array view is too large to index");
    if (!data && len > 0) vt_panic_c(__FILE__, __LINE__, "array view over a null pointer");
    if (len == 0) return vt_arr_bytes(0); /* nothing to borrow; a real empty array */

    VtArray *a = vt_arr_new(elem_size, false);
    a->data = data;
    a->len = a->cap = len;   /* cap == len is what makes reserve(n <= len) a no-op */
    a->readonly = readonly != 0;
    a->owner = owner;
    vt_retain(owner);
    return a;
}

/* A view has no buffer of its own, so anything that would grow, shrink or
   realloc it is a mistake rather than a resize. Called from every such site. */
void vt_arr_no_resize(VtArray *a, const char *op, const char *file, int line) {
    if (a && a->owner) {
        char buf[96];
        vt_snprintf(buf, sizeof buf, "%s on a fixed-length array view", op);
        vt_panic_c(file, line, buf);
    }
}

/* Element writes to a view over read-only pages. Without this the store faults
   with a bare SIGSEGV and no file, line or message -- unlike every other array
   misuse in the language. */
void vt_arr_no_write(VtArray *a, const char *file, int line) {
    if (a && a->readonly) vt_arr_ro(file, line);
}

void vt_arr_push(VtArray *a, const void *elem) {
    if (a->len == a->cap) {
        a->cap = a->cap ? a->cap * 2 : 8;
        a->data = vt_host_realloc(a->data, (size_t)(a->cap * a->elem_size));
        if (!a->data) vt_oom();
    }
    memcpy(a->data + a->len * a->elem_size, elem, (size_t)a->elem_size);
    if (a->elem_ref) vt_retain(*(void **)elem);
    a->len++;
}

/* Slow path of vt_arr_push_slot (vyto_rt.h): same checks and growth policy as
   vt_arr_push_at, but hands back the slot instead of copying into it. */
void *vt_arr_push_grow(VtArray *a, size_t scale, const char *file, int line) {
    if (!a) vt_panic_c(file, line, "push to null array");
    vt_arr_no_resize(a, "push", file, line);
    if (a->len == a->cap) {
        a->cap = a->cap ? a->cap * 2 : 8;
        a->data = vt_host_realloc(a->data, (size_t)a->cap * scale);
        if (!a->data) vt_oom();
    }
    return a->data + (size_t)(a->len++) * scale;
}

void vt_arr_push_at(VtArray *a, const void *elem, const char *file, int line) {
    if (!a) vt_panic_c(file, line, "push to null array");
    /* Guarded here and not in vt_arr_push, which has no file/line to report and
       is reached only from array literals and the HOFs -- where the destination
       is always a fresh vt_arr_new and can never be a view. */
    vt_arr_no_resize(a, "push", file, line);
    vt_arr_push(a, elem);
}

void vt_arr_pop(VtArray *a, void *out, const char *file, int line) {
    if (!a) vt_panic_c(file, line, "pop from null array");
    vt_arr_no_resize(a, "pop", file, line);
    if (a->len == 0) vt_panic_c(file, line, "pop from empty array");
    a->len--;
    memcpy(out, a->data + a->len * a->elem_size, (size_t)a->elem_size);
    /* ownership transfers to caller: no release, no retain */
}

VT_NORETURN void vt_arr_ro(const char *file, int line) {
    vt_panic_c(file, line, "write to a read-only array view");
}

/* Cold failure path for the inlined vt_ck_recv (see vyto_rt.h). */
VT_NORETURN void vt_null_recv(const char *what, const char *file, int line) {
    char buf[96];
    vt_snprintf(buf, sizeof buf, "%s on a null value", what);
    vt_panic_c(file, line, buf);
}

/* Cold failure path for the inlined vt_ck_ptr (see vyto_rt.h). */
VT_NORETURN void vt_null_deref(const char *what, const char *file, int line) {
    char buf[96];
    vt_snprintf(buf, sizeof buf, "null reference dereferenced (%s)", what);
    vt_panic_c(file, line, buf);
}

/* Cold failure path for the inlined vt_arr_at (see vyto_rt.h). */
VT_NORETURN void vt_arr_oob(VtArray *a, int64_t i, const char *file, int line) {
    if (!a) vt_panic_c(file, line, "index into null array");
    char buf[96];
    vt_snprintf(buf, sizeof buf, "array index %lld out of bounds (len %lld)",
                (long long)i, (long long)a->len);
    vt_panic_c(file, line, buf);
}

void vt_arr_set(VtArray *a, int64_t i, const void *elem, const char *file, int line) {
    void *slot = vt_arr_at(a, i, file, line);
    vt_arr_no_write(a, file, line);
    if (a->elem_ref) {
        vt_retain(*(void **)elem);
        vt_release(*(void **)slot);
    }
    memcpy(slot, elem, (size_t)a->elem_size);
}

/* ---- maps ---- (layout and invariants: vyto_rt.h, above VtMapEntry) */

static void map_deinit(void *self) {
    VtMap *m = self;
    for (int64_t i = 0; i < m->nent; i++) {
        VtMapEntry *e = &m->ents[i];
        if (!e->key) continue;
        vt_release(e->key);
        if (m->val_ref) vt_release((void *)(uintptr_t)e->val);
    }
    vt_host_free(m->ents);
    vt_host_free(m->index);
}
static const VtType vt_map_type = {"map", map_deinit, NULL, NULL};

/* Nothing is allocated until the first set: an empty map is just the header,
   where the chained table used to allocate 64 buckets (512 B) up front. */
VtMap *vt_map_new(bool val_ref) {
    VtMap *m = vt_alloc(sizeof(VtMap), &vt_map_type);
    m->val_ref = val_ref;
    return m;
}

/* Per-process seed. Iteration order no longer depends on the hash, so the
   hash is free to differ between runs -- which is what makes a table keyed by
   attacker-chosen strings (HTTP headers, form fields, JSON keys) hard to
   flood with collisions. The entropy is ASLR: the address of a static. A
   freestanding or non-ASLR target gets a fixed seed, which is no worse than
   the unseeded FNV this replaced. */
static const char vt_map_seed_anchor = 0;
static uint64_t map_mix(uint64_t h) {
    h ^= h >> 32; h *= 0xd6e8feb86659fd93ull;
    h ^= h >> 32; h *= 0xd6e8feb86659fd93ull;
    h ^= h >> 32;
    return h;
}

/* Eight bytes per step instead of FNV's one. Host-endian word loads are fine:
   the value only has to agree with itself within one process. */
static uint64_t map_hash(VtString *k) {
    const unsigned char *p = (const unsigned char *)k->data;
    int64_t n = k->len;
    uint64_t h = map_mix((uint64_t)(uintptr_t)&vt_map_seed_anchor) ^ (uint64_t)n;
    while (n >= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        h = (h ^ map_mix(w)) * 0x9e3779b97f4a7c15ull;
        p += 8;
        n -= 8;
    }
    uint64_t w = 0;
    for (int64_t i = 0; i < n; i++) w |= (uint64_t)p[i] << (8 * i);
    return map_mix(h ^ w ^ ((uint64_t)n << 56));
}

#define MAP_SLOT_EMPTY 0u
static inline uint64_t map_slot_make(int64_t ent, uint64_t h) {
    return (h & 0xffffffff00000000ull) | (uint64_t)(ent + 1);
}
static inline int64_t map_slot_ent(uint64_t s) { return (int64_t)(uint32_t)s - 1; }

/* Index slot holding `key`, or the empty slot that ends its probe. Returns the
   entry number, or -1 if absent; *slotp gets the slot position either way. */
static int64_t map_find(VtMap *m, VtString *key, uint64_t h, uint64_t *slotp) {
    uint64_t pos = h & m->mask;
    uint64_t tag = h & 0xffffffff00000000ull;
    for (;;) {
        uint64_t s = m->index[pos];
        if (s == MAP_SLOT_EMPTY) { *slotp = pos; return -1; }
        if ((s & 0xffffffff00000000ull) == tag) {
            int64_t ei = map_slot_ent(s);
            VtMapEntry *e = &m->ents[ei];
            if (e->hash == h && vt_str_eq(e->key, key)) { *slotp = pos; return ei; }
        }
        pos = (pos + 1) & m->mask;
    }
}

static int64_t map_lookup(VtMap *m, VtString *key) {
    if (!m->index || !key) return -1;
    uint64_t pos;
    return map_find(m, key, map_hash(key), &pos);
}

/* Rebuild for `ncap` entries: drop removed entries (keeping order) and
   re-index from the stored hashes -- no key is rehashed, no string touched.
   The index is kept at 2x the entry capacity, so its load never passes 1/2. */
static void map_rebuild(VtMap *m, int64_t ncap) {
    if (ncap > 0x3fffffff) vt_oom(); /* entry numbers are 32-bit */
    int64_t w = 0;
    for (int64_t r = 0; r < m->nent; r++)
        if (m->ents[r].key) m->ents[w++] = m->ents[r];
    m->nent = w;
    if (ncap != m->cap) {
        VtMapEntry *ne = vt_host_realloc(m->ents, (size_t)ncap * sizeof *ne);
        if (!ne) vt_oom();
        m->ents = ne;
        m->cap = ncap;
    }
    uint64_t nslots = (uint64_t)ncap * 2;
    vt_host_free(m->index);
    m->index = vt_host_alloc((size_t)nslots * sizeof *m->index); /* zeroed = empty */
    if (!m->index) vt_oom();
    m->mask = nslots - 1;
    for (int64_t i = 0; i < m->nent; i++) {
        uint64_t pos = m->ents[i].hash & m->mask;
        while (m->index[pos] != MAP_SLOT_EMPTY) pos = (pos + 1) & m->mask;
        m->index[pos] = map_slot_make(i, m->ents[i].hash);
    }
}

void vt_map_set(VtMap *m, VtString *key, uint64_t val, const char *file, int line) {
    if (!m) vt_panic_c(file, line, "set on null map");
    if (!key) vt_panic_c(file, line, "null map key");
    uint64_t h = map_hash(key), pos = 0;
    if (m->index) {
        int64_t ei = map_find(m, key, h, &pos);
        if (ei >= 0) {
            VtMapEntry *e = &m->ents[ei];
            if (m->val_ref) {
                vt_retain((void *)(uintptr_t)val);
                vt_release((void *)(uintptr_t)e->val);
            }
            e->val = val;
            return;
        }
    }
    if (m->nent == m->cap) {
        /* Full. Mostly removed slots: compact in place. Otherwise double. */
        int64_t ncap = m->cap == 0 ? 8 : (m->len <= m->cap / 2 ? m->cap : m->cap * 2);
        map_rebuild(m, ncap);
        map_find(m, key, h, &pos); /* the slot moved with the index */
    }
    int64_t ei = m->nent++;
    VtMapEntry *e = &m->ents[ei];
    e->hash = h;
    e->key = vt_retain(key);
    e->val = val;
    if (m->val_ref) vt_retain((void *)(uintptr_t)val);
    m->index[pos] = map_slot_make(ei, h);
    m->len++;
}

uint64_t vt_map_get(VtMap *m, VtString *key, const char *file, int line) {
    if (!m) vt_panic_c(file, line, "get on null map");
    int64_t ei = map_lookup(m, key);
    if (ei < 0) {
        char buf[160];
        vt_snprintf(buf, sizeof buf, "map key not found: %s", key ? key->data : "(null)");
        vt_panic_c(file, line, buf);
    }
    return m->ents[ei].val;
}

bool vt_map_has(VtMap *m, VtString *key, const char *file, int line) {
    if (!m) vt_panic_c(file, line, "has on null map");
    return map_lookup(m, key) >= 0;
}

void vt_map_remove(VtMap *m, VtString *key, const char *file, int line) {
    if (!m) vt_panic_c(file, line, "remove on null map");
    if (!m->index || !key) return;
    uint64_t h = map_hash(key), hole;
    int64_t ei = map_find(m, key, h, &hole);
    if (ei < 0) return;
    VtMapEntry *e = &m->ents[ei];
    vt_release(e->key);
    if (m->val_ref) vt_release((void *)(uintptr_t)e->val);
    e->key = NULL; /* removed: iteration skips it, the next rebuild drops it */
    e->val = 0;
    m->len--;
    /* Backward-shift deletion: pull each later slot of the same probe run back
       into the hole if that does not move it before its home slot, so lookups
       never need to step over a tombstone. */
    uint64_t j = hole;
    for (;;) {
        j = (j + 1) & m->mask;
        uint64_t s = m->index[j];
        if (s == MAP_SLOT_EMPTY) break;
        uint64_t home = m->ents[map_slot_ent(s)].hash & m->mask;
        if (((j - home) & m->mask) >= ((j - hole) & m->mask)) {
            m->index[hole] = s;
            hole = j;
        }
    }
    m->index[hole] = MAP_SLOT_EMPTY;
}

/* ---- closures ---- */

static void closure_deinit(void *self) {
    VtClosure *c = self;
    vt_release(c->env);
}
static const VtType vt_closure_type = {"closure", closure_deinit, NULL, NULL};

VtClosure *vt_closure_new(void *fn, VtObj *env) {
    VtClosure *c = vt_alloc(sizeof(VtClosure), &vt_closure_type);
    c->fn = fn;
    c->env = env; /* ownership transferred */
    return c;
}

/* ---- builtin-method helper units (amalgamated) ----
 * Included here so they share every static host hook / helper above and compile
 * into the single vyto_rt translation unit. Each file's mtime is tracked by the
 * driver (src/main.c) so edits trigger a runtime rebuild. */
#include "vyto_rt_num.c"
#include "vyto_rt_str.c"
#include "vyto_rt_arr.c"
#include "vyto_rt_map.c"
#include "vyto_vfs.c"
#include "vyto_rt_objstats.c"
