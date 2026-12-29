/* vyto/util/text native backing — a growable string buffer for StringBuilder.

   Owns a doubling char buffer, kept NUL-terminated so the Vyto side can read it
   back with str(sb_cstr(h)). The buffer is an opaque rawptr owned by a Vyto
   StringBuilder whose deinit calls sb_free exactly once — the same
   opaque-handle + explicit-free shape as file_shim.c / socket_shim.c.

   append() takes an explicit byte count, so building is binary-safe (interior
   NULs are preserved); only the strlen-based toString() truncates at a NUL,
   matching str(bytes as cstring) everywhere else in the stdlib. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *buf;
    size_t len, cap;
} StrBuf;

/* ensure room for `extra` more bytes plus the NUL terminator */
static int sb_ensure(StrBuf *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return 1;
    size_t nc = b->cap ? b->cap : 64;
    while (nc < b->len + extra + 1) nc *= 2;
    char *nb = (char *)realloc(b->buf, nc);
    if (!nb) return 0;
    b->buf = nb;
    b->cap = nc;
    return 1;
}

void *sb_new(int64_t cap) {
    StrBuf *b = (StrBuf *)calloc(1, sizeof *b);
    if (!b) return NULL;
    size_t c0 = cap > 0 ? (size_t)cap : 64;
    b->buf = (char *)malloc(c0);
    if (!b->buf) { free(b); return NULL; }
    b->cap = c0;
    b->len = 0;
    b->buf[0] = 0;
    return b;
}

void sb_append(void *h, const char *s, int64_t n) {
    if (!h || !s || n <= 0) return;
    StrBuf *b = (StrBuf *)h;
    if (!sb_ensure(b, (size_t)n)) return;
    memcpy(b->buf + b->len, s, (size_t)n);
    b->len += (size_t)n;
    b->buf[b->len] = 0;
}

/* Append the byte range [lo, hi) of `s`. The offset has to happen here because
   Vyto has no pointer arithmetic on cstring, and without it appending part of a
   string means slicing it first -- an allocation per chunk. Bounds are the
   caller's to validate against the source length; hi <= lo is a no-op. */
void sb_append_slice(void *h, const char *s, int64_t lo, int64_t hi) {
    if (!h || !s || hi <= lo) return;
    sb_append(h, s + lo, hi - lo);
}

/* Decimal digits two at a time from a 200-byte table, straight into the
   buffer: the same method and output as the runtime's vt_fmt_i64 (str(int)),
   which no shim can call. It was snprintf("%lld"), whose format interpreter
   was 43% of an HTTP server's response writing: every Content-Length.
   INT64_MIN is handled by negating in unsigned. examples/133_sb_append_int.vt
   checks it against str() over every digit count and both extremes. */
static const char sb_digits2[201] =
    "00010203040506070809101112131415161718192021222324252627282930313233343536373839"
    "40414243444546474849505152535455565758596061626364656667686970717273747576777879"
    "8081828384858687888990919293949596979899";

void sb_append_i64(void *h, long long v) {
    if (!h) return;
    StrBuf *b = (StrBuf *)h;
    char tmp[20];
    char *p = tmp + sizeof tmp;
    unsigned long long u = v < 0 ? 0ULL - (unsigned long long)v : (unsigned long long)v;
    while (u >= 100) {
        unsigned d = (unsigned)(u % 100) * 2;
        u /= 100;
        *--p = sb_digits2[d + 1];
        *--p = sb_digits2[d];
    }
    if (u >= 10) {
        unsigned d = (unsigned)u * 2;
        *--p = sb_digits2[d + 1];
        *--p = sb_digits2[d];
    } else {
        *--p = (char)('0' + u);
    }
    size_t k = (size_t)(tmp + sizeof tmp - p);
    size_t n = k + (v < 0 ? 1 : 0);
    if (!sb_ensure(b, n)) return;
    char *w = b->buf + b->len;
    if (v < 0) *w++ = '-';
    memcpy(w, p, k);
    b->len += n;
    b->buf[b->len] = 0;
}

void sb_append_f64(void *h, double v) {
    if (!h) return;
    char tmp[40];
    int n = snprintf(tmp, sizeof tmp, "%g", v); /* matches vt_str_from_float */
    if (n > 0) sb_append(h, tmp, n);
}

void sb_append_byte(void *h, int byte) {
    if (!h) return;
    StrBuf *b = (StrBuf *)h;
    if (!sb_ensure(b, 1)) return;
    b->buf[b->len++] = (char)(byte & 0xFF);
    b->buf[b->len] = 0;
}

int64_t sb_len(void *h) { return h ? (int64_t)((StrBuf *)h)->len : 0; }

const char *sb_cstr(void *h) { return h ? ((StrBuf *)h)->buf : ""; }

void sb_clear(void *h) {
    if (!h) return;
    StrBuf *b = (StrBuf *)h;
    b->len = 0;
    b->buf[0] = 0;
}

/* Drop the first n bytes, keeping the capacity. memmove: the ranges overlap. */
void sb_drop_front(void *h, int64_t n) {
    if (!h || n <= 0) return;
    StrBuf *b = (StrBuf *)h;
    if (n >= (int64_t)b->len) { b->len = 0; b->buf[0] = 0; return; }
    memmove(b->buf, b->buf + n, b->len - n);
    b->len -= n;
    b->buf[b->len] = 0;
}

void sb_free(void *h) {
    if (!h) return;
    StrBuf *b = (StrBuf *)h;
    free(b->buf);
    free(b);
}

/* 1 when b[lo, hi) is well-formed UTF-8, else 0. RFC 3629: no overlong forms,
   no surrogates (U+D800..U+DFFF), nothing past U+10FFFF, no truncated
   sequence at the end. ASCII runs take the first branch and nothing else. */
int32_t vt_utf8_valid(const char *s, int64_t lo, int64_t hi) {
    const unsigned char *b = (const unsigned char *)s;
    int64_t i = lo;
    while (i < hi) {
        unsigned c = b[i];
        if (c < 0x80) { i++; continue; }
        int n;
        uint32_t cp, min;
        if (c >= 0xC2 && c <= 0xDF)      { n = 1; cp = c & 0x1F; min = 0x80; }
        else if (c >= 0xE0 && c <= 0xEF) { n = 2; cp = c & 0x0F; min = 0x800; }
        else if (c >= 0xF0 && c <= 0xF4) { n = 3; cp = c & 0x07; min = 0x10000; }
        else return 0;
        if (i + n >= hi) return 0;
        for (int k = 1; k <= n; k++) {
            unsigned d = b[i + k];
            if ((d & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (d & 0x3F);
        }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
        i += n + 1;
    }
    return 1;
}
