/* vyto/net/smtp native backing: send one message over SMTP through libcurl.

   libcurl already speaks the protocol (EHLO, STARTTLS, AUTH, MAIL FROM,
   RCPT TO, DATA, and the dot-stuffing of DATA), so this only hands it the
   envelope and the message and reports how it went. One call, one
   connection, one message: SMTP servers expect a mail job to be short, and
   a sender that keeps connections open would need a pool and a reaper for
   no gain at the rates a web app sends mail.

   The vendored windows-x64 curl is built with SMTP disabled
   (refresh-curl.sh), so there the transfer ends with
   CURLE_UNSUPPORTED_PROTOCOL and smtp.vt says "not supported". */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "net_ca.h"

typedef struct {
    int err;                     /* CURLcode; 0 = the server took the message */
    long code;                   /* the server's last reply code (250, 550...), 0 if none */
    char text[CURL_ERROR_SIZE];  /* curl's error detail, or "" */
} SmtpResult;

typedef struct {
    const char *data;
    size_t len, off;
} Upload;

static size_t read_cb(char *buf, size_t sz, size_t nm, void *ud) {
    Upload *u = (Upload *)ud;
    size_t n = sz * nm;
    size_t left = u->len - u->off;
    if (n > left) n = left;
    memcpy(buf, u->data + u->off, n);
    u->off += n;
    return n;
}

/* tls: 0 = never, 1 = STARTTLS when offered, 2 = STARTTLS required (an
   smtps:// URL is TLS from the start whatever this says). recipients: one
   address per line. */
void *smtp_send(const char *url, const char *user, const char *password, int64_t tls,
                const char *sender, const char *recipients,
                const char *data, int64_t data_len, int64_t timeout_ms) {
    SmtpResult *r = (SmtpResult *)calloc(1, sizeof *r);
    if (!r) return NULL;
    CURL *curl = curl_easy_init();
    if (!curl) { r->err = CURLE_FAILED_INIT; return r; }

    struct curl_slist *rcpt = NULL;
    const char *p = recipients ? recipients : "";
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n > 0) {
            char *one = (char *)malloc(n + 1);
            if (one) {
                memcpy(one, p, n);
                one[n] = 0;
                rcpt = curl_slist_append(rcpt, one);
                free(one);
            }
        }
        if (!e) break;
        p = e + 1;
    }

    Upload up = { data ? data : "", data ? (size_t)data_len : 0, 0 };
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_MAIL_FROM, sender);
    curl_easy_setopt(curl, CURLOPT_MAIL_RCPT, rcpt);
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(curl, CURLOPT_READFUNCTION, read_cb);
    curl_easy_setopt(curl, CURLOPT_READDATA, &up);
    curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, (curl_off_t)up.len);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, r->text);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    if (user && *user) {
        curl_easy_setopt(curl, CURLOPT_USERNAME, user);
        curl_easy_setopt(curl, CURLOPT_PASSWORD, password ? password : "");
    }
    curl_easy_setopt(curl, CURLOPT_USE_SSL,
                     tls == 2 ? (long)CURLUSESSL_ALL : tls == 1 ? (long)CURLUSESSL_TRY : (long)CURLUSESSL_NONE);
    vnet_ca_apply(curl);
    if (timeout_ms > 0) {
        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, (long)timeout_ms);
    } else {
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 60L);
    }

    r->err = (int)curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &r->code);
    if (r->err != 0 && r->text[0] == 0) {
        const char *s = curl_easy_strerror((CURLcode)r->err);
        strncpy(r->text, s ? s : "failed", sizeof r->text - 1);
    }
    curl_slist_free_all(rcpt);
    curl_easy_cleanup(curl);
    return r;
}

int64_t smtp_result_err(void *h) { return h ? ((SmtpResult *)h)->err : CURLE_OUT_OF_MEMORY; }
int64_t smtp_result_code(void *h) { return h ? ((SmtpResult *)h)->code : 0; }
const char *smtp_result_text(void *h) { return h ? ((SmtpResult *)h)->text : "out of memory"; }
int64_t smtp_unsupported(int64_t err) { return err == CURLE_UNSUPPORTED_PROTOCOL; }
void smtp_result_free(void *h) { free(h); }
