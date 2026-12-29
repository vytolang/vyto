/* vyto/net/websocket native backing: random bytes, and the two byte loops the
   frame codec runs over every payload.

   Framing, the handshake, base64 and SHA-1 are Vyto. What is here is what a
   Vyto loop would do one bounds-checked byte at a time:

   - ws_random: cryptographic-quality bytes for Sec-WebSocket-Key and the
     client's per-frame masks; RFC 6455 requires client masks to be
     unpredictable. Source order: getrandom(2) (Linux; never fails once the
     entropy pool is initialized), BCryptGenRandom (Windows), /dev/urandom,
     then -- only if all are unavailable, e.g. a stripped-down container -- a
     time-seeded PRNG as the last resort.
   - ws_xor_mask: XOR a payload with its 4-byte mask, in place (both
     directions: masking and unmasking are the same operation).
   - ws_copy: move bytes between two byte arrays, for the parser's carry
     buffer.

   VT_NO_LIBC (--freestanding): there is no entropy source and no socket to
   send on, so ws_random fills zeros; the two loops are plain C and stay. */

#include <stdint.h>

void ws_xor_mask(char *buf, int64_t off, int64_t n, const char *mask) {
    unsigned char *p = (unsigned char *)buf + off;
    const unsigned char *m = (const unsigned char *)mask;
    for (int64_t i = 0; i < n; i++) p[i] ^= m[i & 3];
}

void ws_copy(char *dst, int64_t doff, const char *src, int64_t soff, int64_t n) {
    char *d = dst + doff;
    const char *s = src + soff;
    if (d == s || n <= 0) return;
    if (d < s) { for (int64_t i = 0; i < n; i++) d[i] = s[i]; }
    else { for (int64_t i = n; i > 0; i--) d[i - 1] = s[i - 1]; }
}

#if defined(VT_NO_LIBC)

void ws_random(char *out, int n) {
    for (int i = 0; i < n; i++) out[i] = 0;
}

#else

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#if defined(__linux__)
#include <sys/random.h>
#elif defined(_WIN32)
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>
#include <bcrypt.h>
#endif

/* RFC 6455 requires the masking key to be unpredictable, so this must reach a
   real CSPRNG on every platform. The rand() tail below is a last resort that
   should never be hit: seeded from the clock, it would make keys guessable. */
void ws_random(char *out, int n) {
    if (n <= 0) return;
    size_t got = 0;
#if defined(__linux__)
    while (got < (size_t)n) {
        ssize_t r = getrandom(out + got, (size_t)n - got, 0);
        if (r <= 0) break;
        got += (size_t)r;
    }
#elif defined(_WIN32)
    /* Windows has neither getrandom nor /dev/urandom, so without this the
       fallback chain below lands straight on rand(). */
    if (BCRYPT_SUCCESS(BCryptGenRandom(NULL, (PUCHAR)out, (ULONG)n,
                                       BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
        got = (size_t)n;
#endif
    if (got < (size_t)n) {
        FILE *f = fopen("/dev/urandom", "rb");
        if (f) {
            got += fread(out + got, 1, (size_t)n - got, f);
            fclose(f);
        }
    }
    if (got < (size_t)n) {
        static int seeded = 0;
        if (!seeded) { srand((unsigned)time(NULL) ^ (unsigned)(size_t)out); seeded = 1; }
        for (size_t i = got; i < (size_t)n; i++) out[i] = (char)(rand() & 0xFF);
    }
}

#endif /* VT_NO_LIBC */
