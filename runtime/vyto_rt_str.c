/* vyto_rt_str.c — string builtin-method runtime helpers.
 *
 * Amalgamated into vyto_rt.c (included at its end); shares its host hooks and
 * mem* availability. All operations are byte-oriented; case + whitespace are
 * ASCII-only (multibyte sequences are passed through untouched, and reverse()
 * is a raw byte reversal — documented at the call surface). */

#include "vyto_rt.h"

static bool str_is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

/* first index >= from where needle occurs in hay, else -1. Empty needle -> from. */
/* First occurrence of byte c in [p, p+n), or NULL. memchr where libc exists
   (it is word-at-a-time or SIMD); a plain loop on a freestanding target, where
   the runtime supplies only the mem* functions vyto_rt.h declares. */
static const char *str_chr(const char *p, char c, int64_t n) {
#ifdef VT_NO_LIBC
    for (int64_t i = 0; i < n; i++)
        if (p[i] == c) return p + i;
    return NULL;
#else
    return (const char *)memchr(p, (unsigned char)c, (size_t)n);
#endif
}

/* Scan for the needle's first byte, then compare the rest. The old loop called
   memcmp at EVERY position -- a function call per byte of haystack -- which
   was most of split()'s 2.8x gap against C. A one-byte needle (the common
   split separator) never calls memcmp at all. */
static int64_t str_find(const char *hay, int64_t hlen, const char *ndl, int64_t nlen,
                        int64_t from) {
    if (nlen == 0) return from <= hlen ? from : -1;
    if (nlen > hlen) return -1;
    const char *p = hay + from, *last = hay + (hlen - nlen);
    while (p <= last) {
        p = str_chr(p, ndl[0], (int64_t)(last - p) + 1);
        if (!p) return -1;
        if (nlen == 1 || memcmp(p + 1, ndl + 1, (size_t)(nlen - 1)) == 0)
            return (int64_t)(p - hay);
        p++;
    }
    return -1;
}

/* s.compare(t): byte order, -1, 0 or 1. For UTF-8 this is also code-point
   order. A null argument orders as the empty string. */
int64_t vt_str_compare(VtString *a, VtString *b) {
    return vt_byte_comp(a, 0, a ? a->len : 0, b, 0, b ? b->len : 0);
}

/* is_char_less_than / is_char_greater_than: byte order with ASCII letters
   compared as lower case, so "apple" comes before "Banana". In place: no
   lowered copies. Bytes past ASCII compare as they are. */
int64_t vt_str_compare_nocase(VtString *a, VtString *b) {
    int64_t an = a ? a->len : 0, bn = b ? b->len : 0;
    int64_t m = an < bn ? an : bn;
    for (int64_t i = 0; i < m; i++) {
        unsigned char ca = (unsigned char)a->data[i], cb = (unsigned char)b->data[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + 32);
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    if (an < bn) return -1;
    if (an > bn) return 1;
    return 0;
}

bool vt_str_starts_with(VtString *s, VtString *p) {
    return p->len <= s->len && memcmp(s->data, p->data, (size_t)p->len) == 0;
}
bool vt_str_ends_with(VtString *s, VtString *p) {
    return p->len <= s->len &&
           memcmp(s->data + s->len - p->len, p->data, (size_t)p->len) == 0;
}
int64_t vt_str_index_of(VtString *s, VtString *sub) {
    return str_find(s->data, s->len, sub->data, sub->len, 0);
}
int64_t vt_str_last_index_of(VtString *s, VtString *sub) {
    if (sub->len == 0) return s->len;
    if (sub->len > s->len) return -1;
    for (int64_t i = s->len - sub->len; i >= 0; i--)
        if (memcmp(s->data + i, sub->data, (size_t)sub->len) == 0) return i;
    return -1;
}
bool vt_str_contains(VtString *s, VtString *sub) {
    return vt_str_index_of(s, sub) >= 0;
}
int64_t vt_str_count(VtString *s, VtString *sub) {
    if (sub->len == 0) return 0;
    int64_t n = 0, i = 0;
    while (i + sub->len <= s->len) {
        if (memcmp(s->data + i, sub->data, (size_t)sub->len) == 0) { n++; i += sub->len; }
        else i++;
    }
    return n;
}

VtString *vt_str_char_at(VtString *s, int64_t i, const char *file, int line) {
    if (i < 0 || i >= s->len) vt_panic_c(file, line, "char_at index out of bounds");
    return vt_str_new(s->data + i, 1);
}

VtString *vt_str_to_upper(VtString *s) {
    VtString *r = vt_str_new(s->data, s->len);
    for (int64_t i = 0; i < r->len; i++)
        if (r->data[i] >= 'a' && r->data[i] <= 'z') r->data[i] = (char)(r->data[i] - 32);
    return r;
}
VtString *vt_str_to_lower(VtString *s) {
    VtString *r = vt_str_new(s->data, s->len);
    for (int64_t i = 0; i < r->len; i++)
        if (r->data[i] >= 'A' && r->data[i] <= 'Z') r->data[i] = (char)(r->data[i] + 32);
    return r;
}

VtString *vt_str_trim_start(VtString *s) {
    int64_t lo = 0;
    while (lo < s->len && str_is_space(s->data[lo])) lo++;
    return vt_str_new(s->data + lo, s->len - lo);
}
VtString *vt_str_trim_end(VtString *s) {
    int64_t hi = s->len;
    while (hi > 0 && str_is_space(s->data[hi - 1])) hi--;
    return vt_str_new(s->data, hi);
}
VtString *vt_str_trim(VtString *s) {
    int64_t lo = 0, hi = s->len;
    while (lo < hi && str_is_space(s->data[lo])) lo++;
    while (hi > lo && str_is_space(s->data[hi - 1])) hi--;
    return vt_str_new(s->data + lo, hi - lo);
}

VtString *vt_str_repeat(VtString *s, int64_t n, const char *file, int line) {
    if (n <= 0 || s->len == 0) return vt_str_new("", 0);
    if (n > INT64_MAX / s->len) vt_panic_c(file, line, "repeat result too large");
    int64_t total = s->len * n;
    char *buf = vt_host_alloc((size_t)total);
    if (!buf) vt_oom();
    for (int64_t i = 0; i < n; i++) memcpy(buf + i * s->len, s->data, (size_t)s->len);
    VtString *r = vt_str_new(buf, total);
    vt_host_free(buf);
    return r;
}

/* pad `s` to width `w` by prepending/appending copies of `ch` (truncated to
 * fill exactly). Returns a copy of `s` when already wide enough or `ch` empty. */
static VtString *str_pad(VtString *s, int64_t w, VtString *ch, bool at_start) {
    if (s->len >= w || ch->len == 0) return vt_str_new(s->data, s->len);
    int64_t padlen = w - s->len;
    char *buf = vt_host_alloc((size_t)w);
    if (!buf) vt_oom();
    char *pad_dst = at_start ? buf : buf + s->len;
    for (int64_t i = 0; i < padlen; i++) pad_dst[i] = ch->data[i % ch->len];
    memcpy(at_start ? buf + padlen : buf, s->data, (size_t)s->len);
    VtString *r = vt_str_new(buf, w);
    vt_host_free(buf);
    return r;
}
VtString *vt_str_pad_start(VtString *s, int64_t w, VtString *ch) { return str_pad(s, w, ch, true); }
VtString *vt_str_pad_end(VtString *s, int64_t w, VtString *ch) { return str_pad(s, w, ch, false); }

VtString *vt_str_replace(VtString *s, VtString *old, VtString *neu) {
    if (old->len == 0) return vt_str_new(s->data, s->len);
    int64_t occ = vt_str_count(s, old);
    if (occ == 0) return vt_str_new(s->data, s->len);
    int64_t total = s->len + occ * (neu->len - old->len);
    char *buf = total > 0 ? vt_host_alloc((size_t)total) : NULL;
    if (total > 0 && !buf) vt_oom();
    int64_t si = 0, di = 0;
    while (si < s->len) {
        if (si + old->len <= s->len && memcmp(s->data + si, old->data, (size_t)old->len) == 0) {
            if (neu->len) memcpy(buf + di, neu->data, (size_t)neu->len);
            di += neu->len;
            si += old->len;
        } else {
            buf[di++] = s->data[si++];
        }
    }
    VtString *r = vt_str_new(buf ? buf : "", total);
    if (buf) vt_host_free(buf);
    return r;
}

VtString *vt_str_reverse(VtString *s) {
    VtString *r = vt_str_new(s->data, s->len);
    for (int64_t i = 0, j = r->len - 1; i < j; i++, j--) {
        char t = r->data[i]; r->data[i] = r->data[j]; r->data[j] = t;
    }
    return r;
}

/* split on `sep`. Empty `sep` yields a single element equal to `s`. */
VtArray *vt_str_split(VtString *s, VtString *sep) {
    VtArray *a = vt_arr_new(sizeof(VtString *), true);
    if (sep->len == 0) {
        VtString *whole = vt_str_new(s->data, s->len);
        vt_arr_push(a, &whole);
        vt_release(whole);
        return a;
    }
    /* Count first, so the result is sized once instead of doubling 8 -> 16 ->
       ... A count pass is a memchr sweep -- far cheaper than the reallocs. */
    int64_t n = 1;
    for (int64_t at = 0;;) {
        int64_t hit = str_find(s->data, s->len, sep->data, sep->len, at);
        if (hit < 0) break;
        n++;
        at = hit + sep->len;
    }
    a->data = vt_host_realloc(a->data, (size_t)n * sizeof(VtString *));
    if (!a->data) vt_oom();
    a->cap = n;
    /* Each piece is fresh (rc 1) and the array takes that reference: stored
       directly, not pushed-then-released, which was two RC calls per piece. */
    VtString **slot = (VtString **)a->data;
    int64_t start = 0;
    for (;;) {
        int64_t hit = str_find(s->data, s->len, sep->data, sep->len, start);
        int64_t stop = hit < 0 ? s->len : hit;
        slot[a->len++] = vt_str_new(s->data + start, stop - start);
        if (hit < 0) break;
        start = hit + sep->len;
    }
    return a;
}

/* split into lines on '\n', stripping a trailing '\r' (CRLF) and not emitting a
 * spurious empty final element when the text ends in a newline. */
VtArray *vt_str_lines(VtString *s) {
    VtArray *a = vt_arr_new(sizeof(VtString *), true);
    const char *p = s->data, *end = s->data + s->len;
    while (p < end) {
        const char *nl = p;
        while (nl < end && *nl != '\n') nl++;
        if (nl == end) nl = NULL;
        const char *stop = nl ? nl : end;
        int64_t l = (int64_t)(stop - p);
        if (l > 0 && stop[-1] == '\r') l--;
        VtString *line = vt_str_new(p, l);
        vt_arr_push(a, &line);
        vt_release(line);
        if (!nl) break;
        p = nl + 1;
    }
    return a;
}

int64_t vt_str_to_int(VtString *s, const char *file, int line) {
    int64_t i = 0, n = s->len;
    while (i < n && str_is_space(s->data[i])) i++;
    bool neg = false;
    if (i < n && (s->data[i] == '+' || s->data[i] == '-')) { neg = s->data[i] == '-'; i++; }
    if (i >= n || s->data[i] < '0' || s->data[i] > '9')
        vt_panic_c(file, line, "to_int: not an integer");
    /* accumulate unsigned so the limit check covers INT64_MIN exactly */
    uint64_t v = 0, lim = neg ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
    while (i < n && s->data[i] >= '0' && s->data[i] <= '9') {
        uint64_t d = (uint64_t)(s->data[i++] - '0');
        if (v > (lim - d) / 10) vt_panic_c(file, line, "to_int: integer overflow");
        v = v * 10 + d;
    }
    while (i < n && str_is_space(s->data[i])) i++;
    if (i != n) vt_panic_c(file, line, "to_int: trailing characters");
    if (neg) return v == (uint64_t)INT64_MAX + 1 ? INT64_MIN : -(int64_t)v;
    return (int64_t)v;
}

/* Core float parser over data[i, n). Shared by vt_str_to_float (whole string)
   and vt_str_to_float_at (byte range) — the latter avoids a substring alloc
   when a caller (e.g. the JSON number parser) already knows the bounds. */
static double str_to_float_core(const char *data, int64_t i, int64_t n,
                                const char *file, int line) {
    while (i < n && str_is_space(data[i])) i++;
    int64_t start = i;
    bool neg = false;
    if (i < n && (data[i] == '+' || data[i] == '-')) { neg = data[i] == '-'; i++; }
    bool any = false;
    double v = 0.0;
    while (i < n && data[i] >= '0' && data[i] <= '9') { v = v * 10.0 + (data[i++] - '0'); any = true; }
    if (i < n && data[i] == '.') {
        i++;
        double scale = 0.1;
        while (i < n && data[i] >= '0' && data[i] <= '9') {
            v += (data[i++] - '0') * scale; scale *= 0.1; any = true;
        }
    }
    if (!any) vt_panic_c(file, line, "to_float: not a number");
    if (i < n && (data[i] == 'e' || data[i] == 'E')) {
        i++;
        bool eneg = false;
        if (i < n && (data[i] == '+' || data[i] == '-')) { eneg = data[i] == '-'; i++; }
        if (i >= n || data[i] < '0' || data[i] > '9')
            vt_panic_c(file, line, "to_float: bad exponent");
        int exp = 0;
        while (i < n && data[i] >= '0' && data[i] <= '9') exp = exp * 10 + (data[i++] - '0');
        double p10 = 1.0;
        for (int k = 0; k < exp; k++) p10 *= 10.0;
        v = eneg ? v / p10 : v * p10;
    }
    int64_t end = i;
    while (i < n && str_is_space(data[i])) i++;
    if (i != n) vt_panic_c(file, line, "to_float: trailing characters");
#ifndef VT_NO_LIBC
    /* The loop above checks the syntax and is the parser on a freestanding
       target. Its arithmetic is not correctly rounded, though: "-0.0025" came
       out one step from the nearest double, so a value printed with its
       fewest exact digits (vyto/util/json) did not read back as itself.
       strtod is correctly rounded. Only LC_CTYPE is ever set, never
       LC_NUMERIC, so its decimal point is always ".". The text it sees has
       already passed the check, so it parses all of it. */
    {
        char small[64];
        int64_t len = end - start;
        char *buf = len < (int64_t)sizeof small ? small : (char *)malloc((size_t)len + 1);
        if (buf) {
            memcpy(buf, data + start, (size_t)len);
            buf[len] = '\0';
            v = strtod(buf, NULL);
            if (buf != small) free(buf);
            return v;
        }
    }
#endif
    return neg ? -v : v;
}

double vt_str_to_float(VtString *s, const char *file, int line) {
    return str_to_float_core(s->data, 0, s->len, file, line);
}

/* [+-]?digits, the whole string, within int64. Writes *out only on success. */
static bool str_int_strict(const char *d, int64_t n, int64_t *out) {
    int64_t i = 0;
    bool neg = false;
    if (i < n && (d[i] == '+' || d[i] == '-')) { neg = d[i] == '-'; i++; }
    if (i >= n) return false;
    uint64_t v = 0, lim = neg ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
    for (; i < n; i++) {
        if (d[i] < '0' || d[i] > '9') return false;
        uint64_t dg = (uint64_t)(d[i] - '0');
        if (v > (lim - dg) / 10) return false;
        v = v * 10 + dg;
    }
    if (out) *out = neg ? (v == (uint64_t)INT64_MAX + 1 ? INT64_MIN : -(int64_t)v) : (int64_t)v;
    return true;
}

/* [+-]?digits[.digits][(e|E)[+-]digits], the whole string, and the value
   finite. The syntax check runs first, so str_to_float_core never panics. */
static bool str_float_strict(const char *d, int64_t n, double *out) {
    int64_t i = 0, k;
    if (i < n && (d[i] == '+' || d[i] == '-')) i++;
    for (k = i; i < n && d[i] >= '0' && d[i] <= '9'; i++) {}
    if (i == k) return false;
    if (i < n && d[i] == '.') {
        i++;
        for (k = i; i < n && d[i] >= '0' && d[i] <= '9'; i++) {}
        if (i == k) return false;
    }
    if (i < n && (d[i] == 'e' || d[i] == 'E')) {
        i++;
        if (i < n && (d[i] == '+' || d[i] == '-')) i++;
        for (k = i; i < n && d[i] >= '0' && d[i] <= '9'; i++) {}
        if (i == k) return false;
        /* an exponent past any finite double: refuse before the freestanding
           loop in str_to_float_core multiplies that many times */
        if (i - k > 4) return false;
    }
    if (i != n) return false;
    double v = str_to_float_core(d, 0, n, "", 0);
    if (!(v - v == 0.0)) return false;   /* inf or nan */
    if (out) *out = v;
    return true;
}

bool vt_str_is_int(VtString *s) { return str_int_strict(s->data, s->len, NULL); }
bool vt_str_is_float(VtString *s) { return str_float_strict(s->data, s->len, NULL); }

int64_t vt_str_to_int_or(VtString *s, int64_t dflt) {
    int64_t v;
    return str_int_strict(s->data, s->len, &v) ? v : dflt;
}

double vt_str_to_float_or(VtString *s, double dflt) {
    double v;
    return str_float_strict(s->data, s->len, &v) ? v : dflt;
}

double vt_str_to_float_at(VtString *s, int64_t lo, int64_t hi, const char *file, int line) {
    if (!s) vt_panic_c(file, line, "to_float_at on null string");
    if (lo < 0 || hi < lo || hi > s->len) vt_panic_c(file, line, "to_float_at range out of bounds");
    return str_to_float_core(s->data, lo, hi, file, line);
}
