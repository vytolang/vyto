/* vyto/net/http native backing — a full request over libcurl.

   Same opaque-handle + explicit-free shape as net_shim.c: http_request returns
   an HttpResp owned by a Vyto Response whose deinit calls http_free exactly
   once. Response body and header block are captured into growable buffers;
   the Vyto side copies out (str / http_body_copy) so nothing aliases the
   malloc'd memory past the free. */

#include <stdint.h>
#include "net_ca.h"
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>
#endif

typedef struct {
    char *body; size_t blen, bcap;
    char *hdr;  size_t hlen, hcap;
    long status;
    struct curl_slist *hl;  /* request headers, freed in http_free */
    int64_t body_len;       /* request body length, to tell a part sent from all */
    int err;                /* CURLcode of the transfer; 0 = it completed */
    int sent;               /* SENT_NONE / SENT_SOME / SENT_ALL, below */
    int blocked;            /* Request.publicOnly refused the address it was to connect to */
    int64_t max_body;       /* Request.maxResponseBytes: keep at most this much body; 0 = no cap */
    int truncated;          /* the cap was reached and the transfer stopped there */
} HttpResp;

/* How much of the request reached the socket before the transfer ended. A
   caller that must not do a thing twice (a payment, a signed invoice) retries
   SENT_NONE freely; after SENT_SOME or SENT_ALL the server may have acted, so
   the outcome is unknown until asked. Mirrors SENT_* in http.vt. */
#define SENT_NONE 0
#define SENT_SOME 1
#define SENT_ALL  2

/* Redirects are followed for GET and HEAD only. Following one on a POST or
   PUT resends the request somewhere else (307/308 keep the method and body),
   which is exactly what a non-repeatable request must never do silently; the
   30x is returned to the caller instead. */
static long follow_for(const char *method) {
    if (!method || !*method) return 1L;
    return (strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0) ? 1L : 0L;
}

static int grow(char **buf, size_t *len, size_t *cap, const char *p, size_t n) {
    if (*len + n + 1 > *cap) {
        size_t nc = *cap ? *cap : 8192;
        while (nc < *len + n + 1) nc *= 2;
        char *nb = (char *)realloc(*buf, nc);
        if (!nb) return 0;
        *buf = nb;
        *cap = nc;
    }
    memcpy(*buf + *len, p, n);
    *len += n;
    (*buf)[*len] = 0;
    return 1;
}

/* With a cap (Request.maxResponseBytes), the body is kept up to it and the
   transfer stops there: returning short of `n` ends it with
   CURLE_WRITE_ERROR, which record_outcome reads back as a completed transfer
   with its status, marked truncated. Stopping rather than reading on and
   discarding: a receiver that streams forever would otherwise hold the
   caller until its timeout. */
static size_t body_cb(void *ptr, size_t sz, size_t nm, void *ud) {
    HttpResp *r = (HttpResp *)ud;
    size_t n = sz * nm;
    size_t keep = n;
    if (r->max_body > 0 && (int64_t)(r->blen + n) > r->max_body) {
        keep = (size_t)(r->max_body - (int64_t)r->blen);
        r->truncated = 1;
    }
    if (keep > 0 && !grow(&r->body, &r->blen, &r->bcap, (const char *)ptr, keep)) return 0;
    return r->truncated ? 0 : n;
}
static size_t hdr_cb(void *ptr, size_t sz, size_t nm, void *ud) {
    HttpResp *r = (HttpResp *)ud;
    size_t n = sz * nm;
    /* FOLLOWLOCATION delivers every hop's header block through this callback.
       A status line starts each block — reset so only the FINAL response's
       headers are kept (a redirect's stale values must not shadow them). */
    if (n >= 5 && strncmp((const char *)ptr, "HTTP/", 5) == 0) {
        r->hlen = 0;
        if (r->hdr) r->hdr[0] = 0;
    }
    grow(&r->hdr, &r->hlen, &r->hcap, (const char *)ptr, n); /* best-effort */
    return n;
}

/* Build a curl_slist from newline-separated "Key: Value" lines (NULL if empty). */
static struct curl_slist *build_headers(const char *header_lines) {
    struct curl_slist *hl = NULL;
    if (!header_lines || !*header_lines) return NULL;
    const char *s = header_lines;
    while (*s) {
        const char *nl = strchr(s, '\n');
        size_t linelen = nl ? (size_t)(nl - s) : strlen(s);
        if (linelen > 0) {
            char *line = (char *)malloc(linelen + 1);
            if (line) {
                memcpy(line, s, linelen);
                line[linelen] = 0;
                hl = curl_slist_append(hl, line);
                free(line);
            }
        }
        if (!nl) break;
        s = nl + 1;
    }
    return hl;
}

static void ensure_global_init(void) {
    static int inited = 0;
    if (!inited) { curl_global_init(CURL_GLOBAL_DEFAULT); inited = 1; }
}

/* Address family to resolve with, applied to every request this process makes.

   Process-global rather than a per-request argument on purpose: which families
   resolve usefully is a property of the network the process is running on, not
   of any individual call, and it has to apply to every request equally — a
   per-request flag would mean every call site opting in, and would have meant
   changing the http_perform / http_multi_add signatures that callers (and
   apps binding these symbols directly) already depend on.

   Use it when a network only carries one family and connections to the other
   waste time failing, or when a server's records for one family are broken.

   What it is NOT a reliable cure for: slow COLD DNS lookups on a host whose
   resolver stalls resolving both families at once. That failure looks like an
   obvious candidate, and on the machine this was written on `getent ahosts`
   (A+AAAA) took ~5.1s against ~0.02s for `getent ahostsv4` — but forcing V4
   here measured no better than the default over repeated cold-host trials
   (~5.5-7.6s either way). The stall in that case lives in glibc's AF_UNSPEC
   getaddrinfo path rather than anywhere libcurl can be steered away from; the
   fix for it is resolver configuration (e.g. `options single-request-reopen`),
   not this option. Measure before assuming this helps.

   Default is CURL_IPRESOLVE_WHATEVER, so behaviour is unchanged unless an app
   asks for something else. */
static long g_ip_resolve = CURL_IPRESOLVE_WHATEVER;

/* mode: 0 = whatever (default), 4 = IPv4 only, 6 = IPv6 only. Anything else is
   treated as 0. Affects requests started after the call. */
void http_ipresolve_set(int mode) {
    if (mode == 4)      g_ip_resolve = CURL_IPRESOLVE_V4;
    else if (mode == 6) g_ip_resolve = CURL_IPRESOLVE_V6;
    else                g_ip_resolve = CURL_IPRESOLVE_WHATEVER;
}

/* An extra CA bundle to trust, for a host whose issuer is not in the system
   store: a private CA, a corporate root, or a local test server such as
   Pebble.

   Process-wide for the same reason as g_ip_resolve above -- which trust
   anchors are usable is a property of the environment the process runs in, and
   a per-request option would change http_perform's signature, which callers
   binding these symbols directly depend on.

   Note this ADDS a trust anchor; it does not disable verification. There is
   deliberately no switch for that: a client that can be told to skip
   verification is one config mistake away from accepting anyone's
   certificate. libcurl reads $CURL_CA_BUNDLE only as a COMPILE-TIME default,
   not at runtime, so an explicit CURLOPT_CAINFO is the only way to do this
   from inside a program. */
/* The trust store itself lives in net_ca.c, shared with net_shim.c. */

/* path: a PEM bundle to trust instead of the default store, or NULL/"" to go
   back to the default. Affects requests started after the call. */
void http_ca_file_set(const char *path) { vnet_ca_file_set(path); }

/* Configure a fresh easy handle to write into `r`. Stashes the header slist in
   r->hl so it outlives the transfer (needed for the multi path) and is freed by
   http_free. */
/* Flags for http_perform_x / http_multi_add_x (Request.atMostOnce,
   Request.publicOnly). */
#define HTTP_AT_MOST_ONCE 1
#define HTTP_PUBLIC_ONLY  2

/* ---- public addresses only ----------------------------------------------

   For a URL someone outside chose (a webhook a customer registered): the
   request may connect only to an address on the public internet, never to
   loopback, a private or carrier-grade NAT range, link-local (cloud metadata
   at 169.254.169.254), multicast, or the documentation and benchmark ranges,
   in IPv4 or IPv6, an IPv4 address inside IPv6 (mapped, NAT64, 6to4)
   judged as the IPv4 address it carries.

   The check runs in curl's open-socket callback, on the very address curl
   is about to connect to, after its own DNS lookup. So a name that resolved
   to a public address when the URL was checked and to 127.0.0.1 now (DNS
   rebinding) is still refused: there is no second lookup to race. Proxies
   from the environment are turned off for such a request, since a proxy
   would connect for us to wherever it is told. */

static int v4_public(const unsigned char *a) {
    unsigned b0 = a[0], b1 = a[1], b2 = a[2];
    if (b0 == 0 || b0 == 10 || b0 == 127) return 0;           /* this net, private, loopback */
    if (b0 == 100 && (b1 & 0xC0) == 64) return 0;             /* 100.64/10 carrier-grade NAT */
    if (b0 == 169 && b1 == 254) return 0;                     /* link-local, cloud metadata */
    if (b0 == 172 && (b1 & 0xF0) == 16) return 0;             /* 172.16/12 */
    if (b0 == 192 && b1 == 168) return 0;                     /* 192.168/16 */
    if (b0 == 192 && b1 == 0 && (b2 == 0 || b2 == 2)) return 0; /* IETF protocol, TEST-NET-1 */
    if (b0 == 198 && (b1 & 0xFE) == 18) return 0;             /* 198.18/15 benchmarking */
    if (b0 == 198 && b1 == 51 && b2 == 100) return 0;         /* TEST-NET-2 */
    if (b0 == 203 && b1 == 0 && b2 == 113) return 0;          /* TEST-NET-3 */
    if (b0 >= 224) return 0;                                  /* multicast, reserved, broadcast */
    return 1;
}

static int v6_public(const unsigned char *a) {
    static const unsigned char zero10[10] = {0};
    if (memcmp(a, zero10, 10) == 0) {
        if (a[10] == 0xFF && a[11] == 0xFF) return v4_public(a + 12);  /* ::ffff:a.b.c.d mapped */
        return 0;                                  /* ::, ::1, and the old ::a.b.c.d compatible */
    }
    if (a[0] == 0x00 && a[1] == 0x64 && a[2] == 0xFF && a[3] == 0x9B) return v4_public(a + 12); /* 64:ff9b::/96 NAT64 */
    if (a[0] == 0x20 && a[1] == 0x02) return v4_public(a + 2);          /* 2002::/16 6to4 */
    if (a[0] == 0x20 && a[1] == 0x01 && a[2] == 0x00 && a[3] == 0x00) return 0; /* 2001::/32 Teredo */
    if (a[0] == 0x20 && a[1] == 0x01 && a[2] == 0x0D && a[3] == 0xB8) return 0; /* 2001:db8::/32 documentation */
    if (a[0] == 0x01 && a[1] == 0x00 && memcmp(a + 2, zero10, 6) == 0) return 0; /* 100::/64 discard */
    if ((a[0] & 0xFE) == 0xFC) return 0;           /* fc00::/7 unique local */
    if (a[0] == 0xFE && (a[1] & 0xC0) == 0x80) return 0; /* fe80::/10 link-local */
    if (a[0] == 0xFE && (a[1] & 0xC0) == 0xC0) return 0; /* fec0::/10 old site-local */
    if (a[0] == 0xFF) return 0;                    /* multicast */
    return 1;
}

static int sockaddr_public(const struct sockaddr *sa) {
    if (sa->sa_family == AF_INET)  return v4_public((const unsigned char *)&((const struct sockaddr_in *)sa)->sin_addr);
    if (sa->sa_family == AF_INET6) return v6_public((const unsigned char *)&((const struct sockaddr_in6 *)sa)->sin6_addr);
    return 0;                                      /* unix sockets and anything else */
}

static curl_socket_t open_public_socket(void *ud, curlsocktype purpose, struct curl_sockaddr *a) {
    (void)purpose;
    if (!sockaddr_public(&a->addr)) {
        ((HttpResp *)ud)->blocked = 1;
        return CURL_SOCKET_BAD;
    }
    return socket(a->family, a->socktype, a->protocol);
}

/* 1 when every address `host` resolves to is public, 0 when one is not, -1
   when it does not resolve. A literal address is judged as it is. For
   refusing a URL when it is registered; the request itself is guarded
   again by HTTP_PUBLIC_ONLY when it connects. */
int64_t http_host_public(const char *host) {
    ensure_global_init();                 /* WSAStartup on Windows */
    if (!host || !*host) return -1;
    char buf[256];
    size_t n = strlen(host);
    /* a bracketed IPv6 literal, as it is written in a URL */
    if (n >= 2 && host[0] == '[' && host[n - 1] == ']' && n - 2 < sizeof buf) {
        memcpy(buf, host + 1, n - 2);
        buf[n - 2] = 0;
        host = buf;
    }
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) return -1;
    int out = 1;
    for (struct addrinfo *p = res; p; p = p->ai_next) {
        if (!sockaddr_public(p->ai_addr)) { out = 0; break; }
    }
    freeaddrinfo(res);
    return out;
}

static void configure_easy(CURL *curl, const char *method, const char *url,
                           const char *header_lines, const char *body,
                           long body_len, long timeout_ms, int64_t flags, HttpResp *r) {
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, body_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, r);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, hdr_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, r);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, follow_for(method));
    r->body_len = (body && body_len > 0) ? body_len : 0;
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "vyto-http/0.1");
    curl_easy_setopt(curl, CURLOPT_IPRESOLVE, g_ip_resolve);
    vnet_ca_apply(curl);
    if (timeout_ms > 0) {
        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout_ms);
    } else {
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    }

    if (method && *method && strcmp(method, "GET") != 0)
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method);

    if (body && body_len > 0) {
        /* COPYPOSTFIELDS (size set first, per curl docs): POSTFIELDS is the
           one string option curl does NOT copy, and on the multi path the
           Vyto Request (and its body string) may be freed long before the
           transfer runs — a use-after-free with plain POSTFIELDS. */
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, body_len);
        curl_easy_setopt(curl, CURLOPT_COPYPOSTFIELDS, body);
    } else if (method && strcmp(method, "POST") == 0) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, "");
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, 0L);
    }

    if (flags & HTTP_AT_MOST_ONCE) {
        /* libcurl resends a request, once and silently, when a connection it
           reused from its cache dies before any of the answer arrives
           ("Connection died, retrying a fresh connect"). It cannot tell a
           kept-alive connection the server had already closed from one that
           carried the request and then dropped, so the server may get it
           twice. A request on a new connection that is never cached is not
           "reused", and that retry cannot happen: the drop comes back as an
           error with sent=ALL instead. */
        curl_easy_setopt(curl, CURLOPT_FRESH_CONNECT, 1L);
        curl_easy_setopt(curl, CURLOPT_FORBID_REUSE, 1L);
    }
    if (flags & HTTP_PUBLIC_ONLY) {
        curl_easy_setopt(curl, CURLOPT_OPENSOCKETFUNCTION, open_public_socket);
        curl_easy_setopt(curl, CURLOPT_OPENSOCKETDATA, r);
        curl_easy_setopt(curl, CURLOPT_PROXY, "");
        /* a connection made for another request was checked for that
           request only (or not at all): never reuse one, never leave one */
        curl_easy_setopt(curl, CURLOPT_FRESH_CONNECT, 1L);
        curl_easy_setopt(curl, CURLOPT_FORBID_REUSE, 1L);
    }

    r->hl = build_headers(header_lines);
    if (r->hl) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, r->hl);
}

/* Record how a finished transfer ended: status on success, else the curl
   error, and in both cases how much of the request was written.
   CURLINFO_REQUEST_SIZE counts the request bytes curl wrote (headers, and a
   body sent with them); CURLINFO_SIZE_UPLOAD_T counts body bytes sent on their
   own. Nothing written means the request never left: no connection, or one
   that failed before the first byte. */
static void record_outcome(CURL *curl, CURLcode res, HttpResp *r) {
    if (res == CURLE_WRITE_ERROR && r->truncated) res = CURLE_OK;  /* stopped at the cap */
    r->err = (int)res;
    if (res == CURLE_OK)
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &r->status);
    else
        r->status = 0; /* transport failure — soft, status 0 */
    long req = 0;
    curl_off_t up = 0;
    curl_easy_getinfo(curl, CURLINFO_REQUEST_SIZE, &req);
    curl_easy_getinfo(curl, CURLINFO_SIZE_UPLOAD_T, &up);
    if (req <= 0 && up <= 0)               r->sent = SENT_NONE;
    else if (res == CURLE_OK)              r->sent = SENT_ALL;
    else if (r->body_len == 0 || up >= r->body_len || req >= r->body_len)
                                           r->sent = SENT_ALL;
    else                                   r->sent = SENT_SOME;
}

/* header_lines: newline-separated "Key: Value" entries (may be empty).
   body/body_len: request body (may be NULL/0). timeout_ms: 0 => defaults. */
/* http_perform with flags (HTTP_AT_MOST_ONCE). The old entry points keep
   their signatures for callers that bind them directly. */
HttpResp *http_perform_x(const char *method, const char *url, const char *header_lines,
                         const char *body, int64_t body_len, int64_t timeout_ms, int64_t flags,
                         int64_t max_body) {
    ensure_global_init();

    CURL *curl = curl_easy_init();
    if (!curl) return NULL;
    HttpResp *r = (HttpResp *)calloc(1, sizeof *r);
    if (!r) { curl_easy_cleanup(curl); return NULL; }
    r->max_body = max_body;

    configure_easy(curl, method, url, header_lines, body, body_len, timeout_ms, flags, r);

    CURLcode res = curl_easy_perform(curl);
    record_outcome(curl, res, r);

    curl_easy_cleanup(curl);
    return r;
}

HttpResp *http_perform(const char *method, const char *url, const char *header_lines,
                       const char *body, int64_t body_len, int64_t timeout_ms) {
    return http_perform_x(method, url, header_lines, body, body_len, timeout_ms, 0, 0);
}

int64_t http_status(HttpResp *r) { return r ? r->status : 0; }
/* The transfer's CURLcode (0 = completed), its text, and how much of the
   request was sent (SENT_*). A NULL handle reads as "failed, nothing sent". */
int64_t http_errcode(HttpResp *r) { return r ? (int64_t)r->err : (int64_t)CURLE_OUT_OF_MEMORY; }
const char *http_errtext(HttpResp *r) {
    if (!r) return curl_easy_strerror(CURLE_OUT_OF_MEMORY);
    return r->err ? curl_easy_strerror((CURLcode)r->err) : "";
}
int64_t http_sent(HttpResp *r) { return r ? (int64_t)r->sent : SENT_NONE; }
/* 1 when Request.publicOnly refused the address (the transfer then failed
   with CURLE_COULDNT_CONNECT, nothing sent). */
int64_t http_blocked(HttpResp *r) { return r ? (int64_t)r->blocked : 0; }
/* 1 when the body was cut at Request.maxResponseBytes. */
int64_t http_truncated(HttpResp *r) { return r ? (int64_t)r->truncated : 0; }
const char *http_body_data(HttpResp *r) { return (r && r->body) ? r->body : ""; }
int64_t http_body_len(HttpResp *r) { return r ? (int64_t)r->blen : 0; }
const char *http_headers(HttpResp *r) { return (r && r->hdr) ? r->hdr : ""; }

/* Binary-safe copy of up to `cap` body bytes into a Vyto buffer; returns the
   number copied. */
int64_t http_body_copy(HttpResp *r, char *out, int64_t cap) {
    if (!r || !r->body || cap <= 0) return 0;
    long n = (long)r->blen;
    if (n > cap) n = cap;
    memcpy(out, r->body, (size_t)n);
    return n;
}

void http_free(HttpResp *r) {
    if (!r) return;
    if (r->hl) curl_slist_free_all(r->hl);
    free(r->body);
    free(r->hdr);
    free(r);
}

/* ---- streaming ----------------------------------------------------------

   Instead of buffering the whole body, invoke `sink(ud, chunk, len)` for each
   piece libcurl delivers. `sink`/`ud` come from the Vyto side as
   cthunk(closure) + (closure as rawptr): cthunk prepends the userdata, so the
   pointer matches `chunk_sink` exactly. Returns the HTTP status (0 on error).
   No total-time cap by default (streams can be long-lived, e.g. SSE); only a
   connect timeout, plus an optional total cap when timeout_ms > 0. */

typedef void (*chunk_sink)(void *ud, const char *data, int len);

typedef struct {
    chunk_sink sink;
    void *ud;
} StreamCtx;

static size_t stream_write_cb(void *ptr, size_t sz, size_t nm, void *ud) {
    StreamCtx *c = (StreamCtx *)ud;
    size_t n = sz * nm;
    if (c->sink && n > 0) c->sink(c->ud, (const char *)ptr, (int)n);
    return n; /* always consume everything so curl keeps going */
}

int64_t http_stream(const char *method, const char *url, const char *header_lines,
                 const char *body, int64_t body_len, int64_t timeout_ms,
                 chunk_sink sink, void *sink_ud) {
    static int inited = 0;
    if (!inited) { curl_global_init(CURL_GLOBAL_DEFAULT); inited = 1; }

    CURL *curl = curl_easy_init();
    if (!curl) return 0;

    StreamCtx ctx;
    ctx.sink = sink;
    ctx.ud = sink_ud;

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, stream_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, follow_for(method));
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "vyto-http/0.1");
    curl_easy_setopt(curl, CURLOPT_IPRESOLVE, g_ip_resolve);
    vnet_ca_apply(curl);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    if (timeout_ms > 0) curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout_ms);

    if (method && *method && strcmp(method, "GET") != 0)
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method);
    if (body && body_len > 0) {
        /* copy the body (size first) — see configure_easy */
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, body_len);
        curl_easy_setopt(curl, CURLOPT_COPYPOSTFIELDS, body);
    } else if (method && strcmp(method, "POST") == 0) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, "");
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, 0L);
    }

    struct curl_slist *hl = build_headers(header_lines);
    if (hl) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hl);

    long status = 0;
    if (curl_easy_perform(curl) == CURLE_OK)
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);

    if (hl) curl_slist_free_all(hl);
    curl_easy_cleanup(curl);
    return status;
}

/* Binary-safe copy of a streamed chunk into a Vyto buffer. */
void http_chunk_copy(const char *src, char *dst, int len) {
    if (src && dst && len > 0) memcpy(dst, src, (size_t)len);
}

/* ---- concurrent client (curl_multi) -------------------------------------

   Drive N requests on one thread. http_multi_add queues an easy handle whose
   HttpResp is stashed via CURLOPT_PRIVATE; http_multi_perform pumps them all
   (curl_multi_poll blocks up to timeout_ms waiting on every handle at once);
   http_multi_next_done pops each finished transfer, detaches its easy handle,
   and hands the HttpResp to Vyto (whose Response.deinit frees it). */

typedef struct {
    CURLM *m;
    CURL **handles;   /* live easy handles, for teardown */
    int n, cap;
} HttpMulti;

HttpMulti *http_multi_new(void) {
    ensure_global_init();
    HttpMulti *hm = (HttpMulti *)calloc(1, sizeof *hm);
    if (!hm) return NULL;
    hm->m = curl_multi_init();
    if (!hm->m) { free(hm); return NULL; }
    return hm;
}

/* At most n connections to one host (0: no limit, curl's default). Transfers
   past it wait inside curl for a connection to come free. */
int http_multi_max_host(HttpMulti *hm, int n) {
    if (!hm || n < 0) return -1;
    return curl_multi_setopt(hm->m, CURLMOPT_MAX_HOST_CONNECTIONS, (long)n) == CURLM_OK ? 0 : -1;
}

static void multi_track(HttpMulti *hm, CURL *curl) {
    if (hm->n == hm->cap) {
        int want = hm->cap ? hm->cap * 2 : 8;
        CURL **nh = (CURL **)realloc(hm->handles, (size_t)want * sizeof *nh);
        if (!nh) return; /* on OOM we simply don't track it (teardown may leak it) */
        hm->handles = nh; hm->cap = want;
    }
    hm->handles[hm->n++] = curl;
}

static void multi_untrack(HttpMulti *hm, CURL *curl) {
    for (int i = 0; i < hm->n; i++) {
        if (hm->handles[i] == curl) {
            hm->handles[i] = hm->handles[hm->n - 1];
            hm->n--;
            return;
        }
    }
}

/* Queue a request; returns the HttpResp the result will land in (NULL on OOM).
   Owned by Vyto: freed by http_free once the transfer is popped. */
HttpResp *http_multi_add_x(HttpMulti *hm, const char *method, const char *url,
                           const char *header_lines, const char *body,
                           int64_t body_len, int64_t timeout_ms, int64_t flags,
                           int64_t max_body) {
    if (!hm) return NULL;
    CURL *curl = curl_easy_init();
    if (!curl) return NULL;
    HttpResp *r = (HttpResp *)calloc(1, sizeof *r);
    if (!r) { curl_easy_cleanup(curl); return NULL; }
    r->max_body = max_body;
    configure_easy(curl, method, url, header_lines, body, body_len, timeout_ms, flags, r);
    curl_easy_setopt(curl, CURLOPT_PRIVATE, r);
    curl_multi_add_handle(hm->m, curl);
    multi_track(hm, curl);
    return r;
}

HttpResp *http_multi_add(HttpMulti *hm, const char *method, const char *url,
                         const char *header_lines, const char *body,
                         int64_t body_len, int64_t timeout_ms) {
    return http_multi_add_x(hm, method, url, header_lines, body, body_len, timeout_ms, 0, 0);
}

/* Pump all queued transfers, blocking up to timeout_ms for activity. Returns
   the number still running (>=0), -1 on error. */
int http_multi_perform(HttpMulti *hm, int timeout_ms) {
    if (!hm) return -1;
    int running = 0;
    if (curl_multi_perform(hm->m, &running) != CURLM_OK) return -1;
    if (running > 0) {
        /* wait for activity so the caller loop doesn't spin */
        if (curl_multi_poll(hm->m, NULL, 0, timeout_ms, NULL) != CURLM_OK) return -1;
    }
    return running;
}

/* Pop the next completed transfer, or NULL if none finished yet. Fills status,
   detaches and frees the easy handle (leaving the HttpResp for Vyto). */
HttpResp *http_multi_next_done(HttpMulti *hm) {
    if (!hm) return NULL;
    int msgs = 0;
    CURLMsg *msg;
    while ((msg = curl_multi_info_read(hm->m, &msgs))) {
        if (msg->msg != CURLMSG_DONE) continue;
        CURL *curl = msg->easy_handle;
        HttpResp *r = NULL;
        curl_easy_getinfo(curl, CURLINFO_PRIVATE, &r);
        if (r) record_outcome(curl, msg->data.result, r);
        curl_multi_remove_handle(hm->m, curl);
        multi_untrack(hm, curl);
        curl_easy_cleanup(curl);
        return r;
    }
    return NULL;
}

/* Free the multi handle and any easy handles still attached. Does NOT free the
   HttpResps — those belong to Vyto Response objects. */
void http_multi_free(HttpMulti *hm) {
    if (!hm) return;
    /* tear down any easy handles never popped (still-running or done). Their
       HttpResps are owned by Vyto and are freed separately by http_free. */
    for (int i = 0; i < hm->n; i++) {
        curl_multi_remove_handle(hm->m, hm->handles[i]);
        curl_easy_cleanup(hm->handles[i]);
    }
    free(hm->handles);
    curl_multi_cleanup(hm->m);
    free(hm);
}
