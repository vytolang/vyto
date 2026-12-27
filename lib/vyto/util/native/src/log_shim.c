/* vyto/util/log native backing: one write(2) per record.

   A log record must reach its file descriptor in ONE write call, newline
   included. Several processes commonly share one log: a pre-fork server's
   workers inherit the supervisor's stdout, and systemd hands every process of a
   unit the same journal stream. Through stdio, each process flushes its buffer
   in fixed-size blocks wherever a block happens to end, so two processes'
   blocks interleave mid-line and records arrive torn. One write per record
   cannot tear: on Linux a write to a regular file is atomic with respect to the
   shared offset (and to O_APPEND), and a pipe write of up to PIPE_BUF (4096)
   bytes is atomic.

   It also means a record is on its way when log() returns, instead of waiting
   in a buffer for 4 KB to accumulate, which on a quiet server was minutes.

   vlog_write empties stdout's stdio buffer first when it writes to fd 1, so a
   program's print() lines and its log records stay in the order they were made.

   Under VT_NO_LIBC every entry point reports failure (-1), and the logger falls
   back to print(). */

/* O_CLOEXEC is POSIX.1-2008: declared under -std=c99 only when asked for. */
#if !defined(_WIN32) && !defined(VT_NO_LIBC) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdint.h>

#ifdef VT_NO_LIBC

int64_t vlog_write(int32_t fd, const char *p, int64_t n) { (void)fd; (void)p; (void)n; return -1; }
int32_t vlog_open(const char *path) { (void)path; return -1; }
void vlog_close(int32_t fd) { (void)fd; }

#elif defined(_WIN32)

#include <stdio.h>
#include <io.h>
#include <fcntl.h>
#include <sys/stat.h>

/* Windows: stdout through the CRT (text mode, as print() writes it), flushed
   at once; a file through _write on an append-mode descriptor. */
int64_t vlog_write(int32_t fd, const char *p, int64_t n) {
    if (fd == 1) {
        if (fwrite(p, 1, (size_t)n, stdout) != (size_t)n) return -1;
        return fflush(stdout) == 0 ? n : -1;
    }
    int64_t done = 0;
    while (done < n) {
        int64_t left = n - done;
        unsigned int chunk = left > 0x40000000 ? 0x40000000u : (unsigned int)left;
        int w = _write(fd, p + done, chunk);
        if (w <= 0) return -1;
        done += w;
    }
    return done;
}

int32_t vlog_open(const char *path) {
    return (int32_t)_open(path, _O_WRONLY | _O_CREAT | _O_APPEND | _O_BINARY | _O_NOINHERIT,
                          _S_IREAD | _S_IWRITE);
}

void vlog_close(int32_t fd) { if (fd >= 0) _close(fd); }

#else

#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

int64_t vlog_write(int32_t fd, const char *p, int64_t n) {
    if (fd == 1) fflush(stdout);
    int64_t done = 0;
    while (done < n) {
        ssize_t w = write(fd, p + done, (size_t)(n - done));
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        done += w;
    }
    return done;
}

/* Appending, never truncating: a log is a file several processes and several
   runs add to. */
int32_t vlog_open(const char *path) {
    return (int32_t)open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
}

void vlog_close(int32_t fd) { if (fd >= 0) close(fd); }

#endif
