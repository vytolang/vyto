/* vyto/net/smtp native backing: send messages over SMTP through libcurl.

   libcurl already speaks the protocol (EHLO, STARTTLS, AUTH, MAIL FROM,
   RCPT TO, DATA, and the dot-stuffing of DATA), so this only hands it the
   envelope and the message and reports how it went.

   One handle (smtp_conn_new) sends any number of messages, and libcurl
   keeps its connection open between them: a mailer draining a queue says
   EHLO, STARTTLS and AUTH once instead of once a message. A connection idle
   longer than idle_s is not reused (CURLOPT_MAXAGE_CONN), and freeing the
   handle says QUIT.

   A reused connection can be found dead only when used (the server timed it
   out). libcurl retries that for HTTP but not for SMTP, so smtp_conn_send
   does: once, on a fresh connection, and only when the server had not yet
   said 354 (go ahead) to DATA. Before that it cannot have taken the
   message; after it, it may have, and sending again could deliver twice.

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
    int reused;                  /* sent on a connection an earlier message opened */
    int retried;                 /* a reused connection was dead: sent again on a fresh one */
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

/* The connection was lost: what a dead reused connection ends with. */
static int conn_lost(CURLcode e) {
    return e == CURLE_SEND_ERROR || e == CURLE_RECV_ERROR || e == CURLE_GOT_NOTHING
        || e == CURLE_WEIRD_SERVER_REPLY;
}

static void one_send(CURL *curl, SmtpResult *r, int fresh,
                     const char *url, const char *user, const char *password, int64_t tls,
                     const char *sender, struct curl_slist *rcpt,
                     const char *data, int64_t data_len, int64_t timeout_ms, int64_t idle_s) {
    Upload up = { data ? data : "", data ? (size_t)data_len : 0, 0 };
    /* every option again: reset keeps the connection, not the settings */
    curl_easy_reset(curl);
    r->text[0] = 0;
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_MAIL_FROM, sender);
    curl_easy_setopt(curl, CURLOPT_MAIL_RCPT, rcpt);
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(curl, CURLOPT_READFUNCTION, read_cb);
    curl_easy_setopt(curl, CURLOPT_READDATA, &up);
    curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, (curl_off_t)up.len);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, r->text);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXAGE_CONN, (long)(idle_s > 0 ? idle_s : 60));
    if (fresh) curl_easy_setopt(curl, CURLOPT_FRESH_CONNECT, 1L);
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
    r->code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &r->code);
    long made = 1;
    curl_easy_getinfo(curl, CURLINFO_NUM_CONNECTS, &made);
    r->reused = made == 0;
    if (r->err != 0 && r->text[0] == 0) {
        const char *s = curl_easy_strerror((CURLcode)r->err);
        strncpy(r->text, s ? s : "failed", sizeof r->text - 1);
    }
    /* nothing of this call's may outlive it */
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, NULL);
    curl_easy_setopt(curl, CURLOPT_MAIL_RCPT, NULL);
    curl_easy_setopt(curl, CURLOPT_READDATA, NULL);
}

/* A handle that keeps its connection between sends; NULL when out of
   memory. Freed by smtp_conn_free, which says QUIT if a connection is open. */
void *smtp_conn_new(void) { return curl_easy_init(); }

void smtp_conn_free(void *c) { if (c) curl_easy_cleanup((CURL *)c); }

/* tls: 0 = never, 1 = STARTTLS when offered, 2 = STARTTLS required (an
   smtps:// URL is TLS from the start whatever this says). recipients: one
   address per line. idle_s: how long an unused connection may be reused
   (0 = 60 s). */
void *smtp_conn_send(void *c, const char *url, const char *user, const char *password, int64_t tls,
                     const char *sender, const char *recipients,
                     const char *data, int64_t data_len, int64_t timeout_ms, int64_t idle_s) {
    SmtpResult *r = (SmtpResult *)calloc(1, sizeof *r);
    if (!r) return NULL;
    CURL *curl = (CURL *)c;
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

    one_send(curl, r, 0, url, user, password, tls, sender, rcpt, data, data_len, timeout_ms, idle_s);
    if (r->err != 0 && r->reused && conn_lost((CURLcode)r->err) && r->code != 354) {
        /* the server dropped the idle connection before taking anything */
        one_send(curl, r, 1, url, user, password, tls, sender, rcpt, data, data_len, timeout_ms, idle_s);
        r->retried = 1;
    }
    curl_slist_free_all(rcpt);
    return r;
}

int64_t smtp_result_err(void *h) { return h ? ((SmtpResult *)h)->err : CURLE_OUT_OF_MEMORY; }
int64_t smtp_result_code(void *h) { return h ? ((SmtpResult *)h)->code : 0; }
const char *smtp_result_text(void *h) { return h ? ((SmtpResult *)h)->text : "out of memory"; }
int64_t smtp_unsupported(int64_t err) { return err == CURLE_UNSUPPORTED_PROTOCOL; }
int64_t smtp_result_reused(void *h) { return h ? ((SmtpResult *)h)->reused : 0; }
int64_t smtp_result_retried(void *h) { return h ? ((SmtpResult *)h)->retried : 0; }
void smtp_result_free(void *h) { free(h); }
