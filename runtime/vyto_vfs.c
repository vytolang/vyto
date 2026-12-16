/* Vyto embedded-asset registry — see vyto_vfs.h. */
#include "vyto_vfs.h"
#include "vyto_host.h"   /* vt_host_realloc: freestanding-safe (no bare libc realloc) */
#ifndef VT_NO_LIBC
#include <stdlib.h>
#include <string.h>
#endif
/* Freestanding, vyto_rt.h declares strlen/memcmp/memcpy and vyto_rt.c defines
   them: a toolchain with no libc headers at all (bare wasm32) has no <string.h>. */

typedef struct {
    const char *logical;
    const unsigned char *data;
    long len;
} VtVfsEntry;

static VtVfsEntry *g_vfs;
static int g_vfs_n, g_vfs_cap;

void vt_vfs_register(const char *logical, const unsigned char *data, long len) {
    if (g_vfs_n == g_vfs_cap) {
        int cap = g_vfs_cap ? g_vfs_cap * 2 : 16;
        VtVfsEntry *n = (VtVfsEntry *)vt_host_realloc(g_vfs, (size_t)cap * sizeof *n);
        if (!n) return; /* drop silently: a missing asset falls through to disk */
        g_vfs = n;
        g_vfs_cap = cap;
    }
    g_vfs[g_vfs_n].logical = logical;
    g_vfs[g_vfs_n].data = data;
    g_vfs[g_vfs_n].len = len;
    g_vfs_n++;
}

/* The shared scan. `exact` drops the path-component-suffix arm, leaving only
   whole-string equality — see vt_vfs_get_exact for why a caller wants that. */
static int vfs_lookup(const char *key, const unsigned char **out, long *out_len,
                      int exact) {
    if (!key) return 0;
    size_t kn = strlen(key);
    for (int i = 0; i < g_vfs_n; i++) {
        const char *e = g_vfs[i].logical;
        size_t en = strlen(e);
        int hit = (kn == en && memcmp(key, e, en) == 0) ||
                  (!exact && kn > en && key[kn - en - 1] == '/' &&
                   memcmp(key + kn - en, e, en) == 0);
        if (hit) {
            if (out) *out = g_vfs[i].data;
            if (out_len) *out_len = g_vfs[i].len;
            return 1;
        }
    }
    return 0;
}

int vt_vfs_get(const char *key, const unsigned char **out, long *out_len) {
    return vfs_lookup(key, out, out_len, 0);
}

int vt_vfs_get_exact(const char *key, const unsigned char **out, long *out_len) {
    return vfs_lookup(key, out, out_len, 1);
}

long vt_vfs_size_exact(const char *key) {
    long n = -1;
    return vfs_lookup(key, NULL, &n, 1) ? n : -1;
}

int vt_vfs_has(const char *key) { return vt_vfs_get(key, NULL, NULL); }

const unsigned char *vt_vfs_ptr(const char *key) {
    const unsigned char *p = NULL;
    return vt_vfs_get(key, &p, NULL) ? p : NULL;
}

/* The exact-match twin of vt_vfs_ptr. A caller that wants BOTH a borrowed
   .rodata pointer (no copy per response) and a whole-string match needs this
   one: the pair above trades one for the other. */
const unsigned char *vt_vfs_ptr_exact(const char *key) {
    const unsigned char *p = NULL;
    return vt_vfs_get_exact(key, &p, NULL) ? p : NULL;
}

long vt_vfs_size(const char *key) {
    long n = -1;
    return vt_vfs_get(key, NULL, &n) ? n : -1;
}

long vt_vfs_read(const char *key, unsigned char *buf, long cap) {
    const unsigned char *p; long n;
    if (!vt_vfs_get(key, &p, &n)) return -1;
    if (n > cap) n = cap;
    if (n > 0) memcpy(buf, p, (size_t)n);
    return n;
}

long vt_vfs_read_exact(const char *key, unsigned char *buf, long cap) {
    const unsigned char *p; long n;
    if (!vt_vfs_get_exact(key, &p, &n)) return -1;
    if (n > cap) n = cap;
    if (n > 0) memcpy(buf, p, (size_t)n);
    return n;
}

int vt_vfs_count(void) { return g_vfs_n; }

const char *vt_vfs_key(int i) {
    return (i >= 0 && i < g_vfs_n) ? g_vfs[i].logical : NULL;
}
