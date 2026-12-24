/* vyto/net/server native backing: the few OS calls the server makes outside
   vyto/net/socket, so that it links and runs on Windows too.

   These used to be plain libc externs in server.vt. Two of them do not exist
   under mingw (fork, sendfile), one has another spelling (sysconf), and two
   are silently wrong there: lseek takes and returns a 32-bit `long` on LLP64,
   and open() without O_BINARY reads a file in text mode, turning every \r\n
   it serves into \n.

   Windows arm:
     vt_srv_fork / vt_srv_waitpid   -1: pre-fork is POSIX-only. Server.run()
     vt_srv_kill / vt_srv_wnohang   falls back to one reactor (runSingle).
     vt_srv_cores                   GetSystemInfo's processor count
     vt_srv_open / vt_srv_lseek     _open(_O_BINARY) and _lseeki64
     vt_srv_sendfile                a read from the file and one send(); what
                                    the socket did not take is seeked back, so
                                    the file offset stays where the next call
                                    must start, as sendfile's would.

   VT_NO_LIBC (--freestanding): every entry point returns its failure
   sentinel. Nothing is served without sockets anyway; the arm keeps a program
   that merely imports the package linking. */

#include <stdint.h>

#if defined(VT_NO_LIBC)

int32_t vt_srv_fork(void) { return -1; }
int32_t vt_srv_waitpid(int32_t pid, int32_t options) { (void)pid; (void)options; return -1; }
int32_t vt_srv_kill(int32_t pid, int32_t sig) { (void)pid; (void)sig; return -1; }
int32_t vt_srv_wnohang(void) { return 0; }
void vt_srv_worker_exit(int32_t code) { (void)code; }
int64_t vt_srv_cores(void) { return 1; }
int32_t vt_srv_open(const char *path) { (void)path; return -1; }
int32_t vt_srv_close(int32_t fd) { (void)fd; return -1; }
int64_t vt_srv_lseek(int32_t fd, int64_t off, int32_t whence) { (void)fd; (void)off; (void)whence; return -1; }
int64_t vt_srv_sendfile(int32_t sock, int32_t fd, int64_t count) { (void)sock; (void)fd; (void)count; return -1; }
int32_t vt_srv_is_windows(void) { return 0; }

#elif defined(_WIN32)

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <winsock2.h>
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>

int32_t vt_srv_fork(void) { return -1; }
int32_t vt_srv_waitpid(int32_t pid, int32_t options) { (void)pid; (void)options; return -1; }
int32_t vt_srv_kill(int32_t pid, int32_t sig) { (void)pid; (void)sig; return -1; }
int32_t vt_srv_wnohang(void) { return 0; }
void vt_srv_worker_exit(int32_t code) { _exit(code); }

int64_t vt_srv_cores(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors > 0 ? (int64_t)si.dwNumberOfProcessors : 1;
}

int32_t vt_srv_open(const char *path) { return _open(path, _O_RDONLY | _O_BINARY); }
int32_t vt_srv_close(int32_t fd) { return _close(fd); }
int64_t vt_srv_lseek(int32_t fd, int64_t off, int32_t whence) { return _lseeki64(fd, off, whence); }

int64_t vt_srv_sendfile(int32_t sock, int32_t fd, int64_t count) {
    char buf[65536];
    int want = count > (int64_t)sizeof buf ? (int)sizeof buf : (int)count;
    if (want <= 0) return 0;
    int got = _read(fd, buf, (unsigned)want);
    if (got <= 0) return got;          /* 0: end of file; -1: an error */
    int sent = send((SOCKET)(intptr_t)sock, buf, got, 0);
    int took = sent > 0 ? sent : 0;
    if (took < got) _lseeki64(fd, -(int64_t)(got - took), SEEK_CUR);
    if (sent < 0) return -1;           /* would block, or dead: the caller cannot tell either */
    return sent;
}

int32_t vt_srv_is_windows(void) { return 1; }

#else

#define _GNU_SOURCE
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <signal.h>
#ifdef __linux__
#include <sys/sendfile.h>
#include <sys/prctl.h>
#else
#include <sys/socket.h>
#include <sys/uio.h>
#endif

/* Forks a worker, which must not outlive its supervisor. Nothing else ends a
   worker whose supervisor is gone: it keeps the port and serves on, an orphan.
   A stop that SIGTERMs the workers and then the supervisor did exactly that,
   since the supervisor re-forked in between. On Linux the kernel sends the
   worker SIGTERM when the supervisor exits, and a worker whose supervisor
   died before that was set up exits at once. Other POSIX systems have no
   equivalent; there an orphaned worker still has to be stopped by hand. */
int32_t vt_srv_fork(void) {
#ifdef __linux__
    pid_t parent = getpid();
    pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != parent) _exit(0);
    }
    return (int32_t)pid;
#else
    return (int32_t)fork();
#endif
}
int32_t vt_srv_waitpid(int32_t pid, int32_t options) { return (int32_t)waitpid((pid_t)pid, NULL, options); }
/* For the supervisor's stop: forward the stop to each worker, and reap
   without blocking so a signal of its own is noticed between reaps. */
int32_t vt_srv_kill(int32_t pid, int32_t sig) { return (int32_t)kill((pid_t)pid, sig); }
int32_t vt_srv_wnohang(void) { return WNOHANG; }
/* A worker's end. _exit, not exit: the atexit handlers and stdio buffers it
   inherited are the supervisor's too. But its OWN buffered output -- its log
   lines -- would be thrown away with them whenever stdout is a file or a
   pipe, so that is flushed first. */
void vt_srv_worker_exit(int32_t code) { fflush(NULL); _exit(code); }

int64_t vt_srv_cores(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int64_t)n : 1;
}

int32_t vt_srv_open(const char *path) { return (int32_t)open(path, O_RDONLY); }
int32_t vt_srv_close(int32_t fd) { return (int32_t)close(fd); }
int64_t vt_srv_lseek(int32_t fd, int64_t off, int32_t whence) { return (int64_t)lseek(fd, (off_t)off, whence); }

int64_t vt_srv_sendfile(int32_t sock, int32_t fd, int64_t count) {
#ifdef __linux__
    return (int64_t)sendfile(sock, fd, NULL, (size_t)count);
#else
    /* macOS/BSD sendfile has another shape: a read and a send, as on Windows */
    char buf[65536];
    size_t want = count > (int64_t)sizeof buf ? sizeof buf : (size_t)count;
    if (want == 0) return 0;
    ssize_t got = read(fd, buf, want);
    if (got <= 0) return (int64_t)got;
    ssize_t sent = send(sock, buf, (size_t)got, 0);
    ssize_t took = sent > 0 ? sent : 0;
    if (took < got) lseek(fd, -(off_t)(got - took), SEEK_CUR);
    return (int64_t)sent;
#endif
}

int32_t vt_srv_is_windows(void) { return 0; }

#endif
