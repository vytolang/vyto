/* vytotest — the test runner behind tests/run_tests.sh.
 *
 * Runs a PLAN of independent cases in one pool, scores each strictly, and
 * prints the verdicts in plan order. run_tests.sh compiles it into tests/tmp
 * (cc is the one thing every Vyto machine has) and writes the plan.
 *
 *   vytotest [-j N] [--only GLOB]... [--list] [--timeout S] [--slowest N]
 *            [--times FILE] PLAN...        (PLAN "-" is stdin)
 *
 * A plan line is
 *
 *   case NAME [KEY=VALUE]... -- COMMAND
 *
 * COMMAND is everything after " -- ", run by /bin/sh -c from the current
 * directory, with stdin from /dev/null and stdout+stderr captured together.
 * Blank lines and lines starting with # are ignored. Keys:
 *
 *   golden=PATH  the output must equal PATH byte for byte (a missing final
 *                newline fails) and the command must exit 0, or exit=N
 *   exit=N       the status the command must exit with (default 0)
 *   timeout=S    seconds before the case's process group is sent SIGTERM,
 *                and SIGKILL 10 s later (default --timeout, else
 *                $VYTO_TEST_TIMEOUT, else 300)
 *   lock=K,...   cases sharing a key never run at the same time
 *   needs=N,...  run after those cases, and only if they passed (a case whose
 *                need failed is reported SKIP, and the need's FAIL fails the run)
 *   section=S    where a failing case's output is kept: tests/tmp/got/S/NAME
 *
 * A case without golden= is a script that reports its own verdicts: its output
 * is printed as it is, and it passes only if it exits with the expected status,
 * prints no line starting "FAIL", and prints at least one line starting "PASS "
 * or "SKIP ". The last rule is the point: a script that stops testing anything
 * (an early exit 0, a loop over an empty glob) fails instead of passing quietly.
 *
 * Each case runs in its own process group with CASE_NAME set and CASE_TMP a
 * fresh empty directory (tests/tmp/case/NAME), removed when the case passes.
 * Whatever the group still has running when the command exits is killed, so a
 * forgotten server cannot hold a port or a file for the next case. Ctrl-C
 * stops every case and exits 130.
 *
 * The pool starts the longest case first, by the durations the last run wrote
 * to --times (default tests/tmp/.vytotest-times); a case not seen before goes
 * first. That keeps one long case started late from being the whole tail.
 * The same file records each case's CPU time, and a case takes its CPU share
 * of a job slot, not a whole one: -j 4 means about four cores busy, so a case
 * that spends its 20 s waiting on timeouts no longer holds a slot real work
 * could use. At most 3 x -j cases run at once.
 */
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE /* wait4: the CPU time of each case */

#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <ftw.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define KILL_GRACE 10.0 /* seconds between SIGTERM and SIGKILL */

enum { ST_WAIT, ST_RUN, ST_DONE };
enum { V_PASS, V_FAIL, V_SKIP };

typedef struct {
    char *name, *cmd, *golden, *section;
    char **locks, **needs_s;
    int nlocks, nneeds, *needs;
    int want_exit;
    double timeout, est, est_cpu; /* last run: wall seconds, CPU seconds */
    bool selected;
    /* run state */
    int state, verdict;
    pid_t pid;
    double start, end, deadline, kill_at, cpu;
    bool termed, timed_out;
    int status;
    char *out, *tmp;     /* capture file, CASE_TMP */
    char *report;        /* what to print, built when it finishes */
    bool printed;
} Case;

static Case *cases;
static int ncases, capcases;
static int sigpipe_fd[2] = {-1, -1};
static volatile sig_atomic_t interrupted;

/* ---- small utilities ---- */

static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "vytotest: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(2);
}

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) die("out of memory");
    return p;
}

static char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = xmalloc(n);
    memcpy(p, s, n);
    return p;
}

static char *xprintf(const char *fmt, ...) {
    va_list ap, aq;
    va_start(ap, fmt);
    va_copy(aq, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *p = xmalloc((size_t)n + 1);
    vsnprintf(p, (size_t)n + 1, fmt, aq);
    va_end(aq);
    return p;
}

typedef struct { char *d; size_t n, cap; } Buf;

static void buf_add(Buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        b->d = realloc(b->d, b->cap);
        if (!b->d) die("out of memory");
    }
    memcpy(b->d + b->n, s, n);
    b->n += n;
    b->d[b->n] = 0;
}

static void buf_printf(Buf *b, const char *fmt, ...) {
    va_list ap, aq;
    va_start(ap, fmt);
    va_copy(aq, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *p = xmalloc((size_t)n + 1);
    vsnprintf(p, (size_t)n + 1, fmt, aq);
    va_end(aq);
    buf_add(b, p, (size_t)n);
    free(p);
}

static char *read_all(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    Buf b = {0};
    char tmp[65536];
    size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) buf_add(&b, tmp, n);
    fclose(f);
    if (!b.d) buf_add(&b, "", 0);
    *len = b.n;
    return b.d;
}

static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void mkdir_p(const char *path) {
    char *p = xstrdup(path);
    for (char *s = p + 1; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        mkdir(p, 0755);
        *s = '/';
    }
    mkdir(p, 0755);
    free(p);
}

static int rm_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw) {
    (void)st; (void)ftw;
    if (flag == FTW_DP) rmdir(path);
    else unlink(path);
    return 0;
}

static void rm_rf(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) { unlink(path); return; }
    nftw(path, rm_entry, 32, FTW_DEPTH | FTW_PHYS);
}

/* Split "a,b,c" into a fresh array. */
static char **split_list(const char *s, int *n) {
    int cnt = 1;
    for (const char *p = s; *p; p++) if (*p == ',') cnt++;
    char **out = xmalloc(sizeof *out * (size_t)cnt);
    char *copy = xstrdup(s);
    int i = 0;
    for (char *tok = strtok(copy, ","); tok; tok = strtok(NULL, ",")) out[i++] = xstrdup(tok);
    free(copy);
    *n = i;
    return out;
}

/* ---- the plan ---- */

static int find_case(const char *name) {
    for (int i = 0; i < ncases; i++)
        if (strcmp(cases[i].name, name) == 0) return i;
    return -1;
}

static void parse_plan(const char *path, double def_timeout) {
    FILE *f = strcmp(path, "-") == 0 ? stdin : fopen(path, "r");
    if (!f) die("cannot read the plan %s", path);
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;
    int lineno = 0;
    while ((len = getline(&line, &cap, f)) != -1) {
        lineno++;
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (!*s || *s == '#') continue;
        char *sep = strstr(s, " -- ");
        if (strncmp(s, "case ", 5) != 0 || !sep)
            die("%s:%d: want `case NAME [KEY=VALUE]... -- COMMAND`", path, lineno);
        *sep = 0;
        const char *cmd = sep + 4;
        while (*cmd == ' ') cmd++;
        if (!*cmd) die("%s:%d: no command after --", path, lineno);
        if (ncases == capcases) {
            capcases = capcases ? capcases * 2 : 256;
            cases = realloc(cases, sizeof *cases * (size_t)capcases);
            if (!cases) die("out of memory");
        }
        Case *c = &cases[ncases];
        memset(c, 0, sizeof *c);
        c->cmd = xstrdup(cmd);
        c->timeout = def_timeout;
        c->section = "cases";
        c->est = -1;
        char *save = NULL;
        strtok_r(s, " \t", &save); /* "case" */
        char *name = strtok_r(NULL, " \t", &save);
        if (!name) die("%s:%d: a case needs a name", path, lineno);
        for (const char *p = name; *p; p++)
            if (*p == '/' || *p == '=') die("%s:%d: case name '%s' may not contain / or =", path, lineno, name);
        if (find_case(name) >= 0) die("%s:%d: case '%s' appears twice", path, lineno, name);
        c->name = xstrdup(name);
        for (char *kv = strtok_r(NULL, " \t", &save); kv; kv = strtok_r(NULL, " \t", &save)) {
            char *eq = strchr(kv, '=');
            if (!eq) die("%s:%d: '%s' is not KEY=VALUE", path, lineno, kv);
            *eq = 0;
            const char *v = eq + 1;
            if (strcmp(kv, "golden") == 0) c->golden = xstrdup(v);
            else if (strcmp(kv, "exit") == 0) c->want_exit = atoi(v);
            else if (strcmp(kv, "timeout") == 0) c->timeout = atof(v);
            else if (strcmp(kv, "lock") == 0) c->locks = split_list(v, &c->nlocks);
            else if (strcmp(kv, "needs") == 0) c->needs_s = split_list(v, &c->nneeds);
            else if (strcmp(kv, "section") == 0) c->section = xstrdup(v);
            else die("%s:%d: unknown key '%s'", path, lineno, kv);
        }
        if (c->timeout <= 0) die("%s:%d: timeout must be positive", path, lineno);
        ncases++;
    }
    free(line);
    if (f != stdin) fclose(f);
}

static void resolve_needs(void) {
    for (int i = 0; i < ncases; i++) {
        Case *c = &cases[i];
        c->needs = xmalloc(sizeof *c->needs * (size_t)(c->nneeds ? c->nneeds : 1));
        for (int j = 0; j < c->nneeds; j++) {
            int k = find_case(c->needs_s[j]);
            if (k < 0) die("case '%s' needs '%s', which is not in the plan", c->name, c->needs_s[j]);
            if (k == i) die("case '%s' needs itself", c->name);
            c->needs[j] = k;
        }
    }
}

static void select_with_needs(int i) {
    if (cases[i].selected) return;
    cases[i].selected = true;
    for (int j = 0; j < cases[i].nneeds; j++) select_with_needs(cases[i].needs[j]);
}

/* ---- durations from the last run ---- */

static void load_times(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[1024], name[512];
    while (fgets(line, sizeof line, f)) {
        double t, cpu = -1;
        if (sscanf(line, "%511s %lf %lf", name, &t, &cpu) < 2) continue;
        int i = find_case(name);
        if (i >= 0) { cases[i].est = t; cases[i].est_cpu = cpu; }
    }
    fclose(f);
}

/* Keep the old entries of cases this run did not execute (an --only run must
   not forget the rest), and replace the ones it did. */
static void save_times(const char *path) {
    Buf b = {0};
    FILE *f = fopen(path, "r");
    if (f) {
        char line[1024], name[512];
        while (fgets(line, sizeof line, f)) {
            if (sscanf(line, "%511s", name) != 1) continue;
            int i = find_case(name);
            if (i >= 0 && cases[i].selected && cases[i].state == ST_DONE &&
                cases[i].verdict != V_SKIP)
                continue;
            buf_add(&b, line, strlen(line));
        }
        fclose(f);
    }
    for (int i = 0; i < ncases; i++) {
        Case *c = &cases[i];
        if (c->selected && c->state == ST_DONE && c->verdict != V_SKIP && c->start > 0)
            buf_printf(&b, "%s %.3f %.3f\n", c->name, c->end - c->start, c->cpu);
    }
    char *tmp = xprintf("%s.tmp.%ld", path, (long)getpid());
    FILE *o = fopen(tmp, "w");
    if (!o) { free(tmp); free(b.d); return; }
    if (b.d) fwrite(b.d, 1, b.n, o);
    if (fclose(o) == 0) rename(tmp, path);
    else unlink(tmp);
    free(tmp);
    free(b.d);
}

/* ---- locks ---- */

static char **held;
static int nheld, capheld;

static bool locks_free(const Case *c) {
    for (int i = 0; i < c->nlocks; i++)
        for (int j = 0; j < nheld; j++)
            if (strcmp(c->locks[i], held[j]) == 0) return false;
    return true;
}

static void locks_take(const Case *c) {
    for (int i = 0; i < c->nlocks; i++) {
        if (nheld == capheld) {
            capheld = capheld ? capheld * 2 : 16;
            held = realloc(held, sizeof *held * (size_t)capheld);
            if (!held) die("out of memory");
        }
        held[nheld++] = c->locks[i];
    }
}

static void locks_drop(const Case *c) {
    for (int i = 0; i < c->nlocks; i++)
        for (int j = 0; j < nheld; j++)
            if (held[j] == c->locks[i]) { held[j] = held[--nheld]; break; }
}

/* ---- running ---- */

static const char *g_tmproot = "tests/tmp/case";
static const char *g_gotroot = "tests/tmp/got";

static void on_signal(int sig) {
    if (sig == SIGCHLD) {
        int e = errno;
        if (sigpipe_fd[1] >= 0) { ssize_t r = write(sigpipe_fd[1], "c", 1); (void)r; }
        errno = e;
        return;
    }
    interrupted = sig;
    int e = errno;
    if (sigpipe_fd[1] >= 0) { ssize_t r = write(sigpipe_fd[1], "i", 1); (void)r; }
    errno = e;
}

static void start_case(Case *c) {
    c->tmp = xprintf("%s/%s", g_tmproot, c->name);
    rm_rf(c->tmp);
    mkdir_p(c->tmp);
    c->out = xprintf("%s/.out", c->tmp);
    c->start = now();
    c->deadline = c->start + c->timeout;
    pid_t pid = fork();
    if (pid < 0) die("fork: %s", strerror(errno));
    if (pid == 0) {
        setpgid(0, 0);
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        int in = open("/dev/null", O_RDONLY);
        int out = open(c->out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (in < 0 || out < 0) _exit(127);
        dup2(in, 0);
        dup2(out, 1);
        dup2(out, 2);
        if (in > 2) close(in);
        if (out > 2) close(out);
        close(sigpipe_fd[0]);
        close(sigpipe_fd[1]);
        setenv("CASE_NAME", c->name, 1);
        setenv("CASE_TMP", c->tmp, 1);
        execl("/bin/sh", "sh", "-c", c->cmd, (char *)NULL);
        _exit(127);
    }
    setpgid(pid, pid); /* both sides, so a kill right after fork finds the group */
    c->pid = pid;
    c->state = ST_RUN;
    locks_take(c);
}

static bool starts_with_line(const char *text, const char *prefix) {
    size_t n = strlen(prefix);
    for (const char *p = text; p && *p;) {
        if (strncmp(p, prefix, n) == 0) return true;
        p = strchr(p, '\n');
        if (p) p++;
    }
    return false;
}

static char *status_reason(const Case *c) {
    if (c->timed_out) return xprintf("timed out after %gs", c->timeout);
    if (WIFSIGNALED(c->status)) return xprintf("killed by signal %d", WTERMSIG(c->status));
    if (WIFEXITED(c->status) && WEXITSTATUS(c->status) != c->want_exit) {
        if (c->want_exit) return xprintf("exited with status %d; want %d", WEXITSTATUS(c->status), c->want_exit);
        return xprintf("exited with status %d", WEXITSTATUS(c->status));
    }
    return NULL;
}

static void keep_output(Case *c, Buf *r) {
    char *dir = xprintf("%s/%s", g_gotroot, c->section);
    mkdir_p(dir);
    char *dst = xprintf("%s/%s", dir, c->name);
    if (rename(c->out, dst) == 0) buf_printf(r, "  output kept at %s\n", dst);
    free(dir);
    free(dst);
}

static bool differs_only_in_newlines(const char *a, size_t an, const char *b, size_t bn) {
    while (an && a[an - 1] == '\n') an--;
    while (bn && b[bn - 1] == '\n') bn--;
    return an == bn && memcmp(a, b, an) == 0;
}

static void append_diff(Buf *r, const char *golden, const char *got) {
    char *cmd = xprintf("diff -u --label 'expected (%s)' --label got '%s' '%s' 2>&1 | head -80",
                        golden, golden, got);
    FILE *p = popen(cmd, "r");
    free(cmd);
    if (!p) return;
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, p)) > 0) buf_add(r, tmp, n);
    pclose(p);
}

static void finish_case(Case *c) {
    Buf r = {0};
    char *reason = status_reason(c);
    size_t olen = 0;
    char *out = read_all(c->out, &olen);
    if (!out) out = xstrdup("");
    if (c->golden) {
        size_t glen = 0;
        char *g = read_all(c->golden, &glen);
        if (!g) {
            c->verdict = V_FAIL;
            buf_printf(&r, "FAIL %s (no golden at %s)\n", c->name, c->golden);
        } else if (reason) {
            c->verdict = V_FAIL;
            buf_printf(&r, "FAIL %s (%s)\n", c->name, reason);
            append_diff(&r, c->golden, c->out);
        } else if (glen != olen || memcmp(g, out, olen) != 0) {
            c->verdict = V_FAIL;
            buf_printf(&r, "FAIL %s (%s)\n", c->name,
                       differs_only_in_newlines(g, glen, out, olen)
                           ? "output differs only in trailing newlines"
                           : "output differs from the golden");
            append_diff(&r, c->golden, c->out);
        } else {
            c->verdict = V_PASS;
            buf_printf(&r, "PASS %s\n", c->name);
        }
        free(g);
    } else {
        buf_add(&r, out, olen);
        if (olen && out[olen - 1] != '\n') buf_add(&r, "\n", 1);
        bool any_fail = starts_with_line(out, "FAIL");
        bool any_verdict = starts_with_line(out, "PASS ") || starts_with_line(out, "SKIP ");
        /* A script that said FAIL and then exited 1 (`exit $fail`, so it is
           also right when run by hand) has said everything already. */
        if (reason && any_fail && !c->timed_out && WIFEXITED(c->status) &&
            WEXITSTATUS(c->status) == 1 && c->want_exit == 0) {
            free(reason);
            reason = NULL;
        }
        if (reason) {
            c->verdict = V_FAIL;
            buf_printf(&r, "FAIL %s (%s)\n", c->name, reason);
        } else if (any_fail) {
            c->verdict = V_FAIL;
        } else if (!any_verdict) {
            c->verdict = V_FAIL;
            buf_printf(&r, "FAIL %s (printed no PASS or SKIP line: it tested nothing)\n", c->name);
        } else {
            c->verdict = V_PASS;
        }
    }
    if (c->verdict == V_FAIL) {
        keep_output(c, &r);
        buf_printf(&r, "  scratch kept at %s\n", c->tmp);
    } else {
        rm_rf(c->tmp);
    }
    free(reason);
    free(out);
    c->report = r.d ? r.d : xstrdup("");
    c->state = ST_DONE;
}

static void skip_case(Case *c, const char *need) {
    c->verdict = V_SKIP;
    c->state = ST_DONE;
    c->report = xprintf("SKIP %s (needs %s, which did not pass)\n", c->name, need);
}

static void reap(void) {
    int st;
    pid_t pid;
    struct rusage ru;
    while ((pid = wait4(-1, &st, WNOHANG, &ru)) > 0) {
        for (int i = 0; i < ncases; i++) {
            Case *c = &cases[i];
            if (c->state != ST_RUN || c->pid != pid) continue;
            c->end = now();
            c->status = st;
            /* the shell and every child it waited for */
            c->cpu = (double)ru.ru_utime.tv_sec + (double)ru.ru_utime.tv_usec / 1e6 +
                     (double)ru.ru_stime.tv_sec + (double)ru.ru_stime.tv_usec / 1e6;
            /* anything the case left running goes with it */
            kill(-pid, SIGKILL);
            locks_drop(c);
            finish_case(c);
            break;
        }
    }
}

/* How much of a job slot a case takes: its CPU share last run. A case that
   mostly waits (a server's timeout, a reconnect window, a fixed sleep) would
   otherwise hold a whole slot doing nothing while real work queues behind it.
   Never below 0.1, never above 1, and 1 for a case not seen before. */
static double weight(const Case *c) {
    if (c->est <= 0 || c->est_cpu < 0) return 1.0;
    double w = c->est_cpu / c->est;
    return w < 0.1 ? 0.1 : w > 1.0 ? 1.0 : w;
}

/* The longest ready case that fits in `room` slots (any, when nothing runs). */
static int next_ready(double room, bool idle) {
    int best = -1;
    for (int i = 0; i < ncases; i++) {
        Case *c = &cases[i];
        if (!c->selected || c->state != ST_WAIT) continue;
        bool ready = true;
        for (int j = 0; j < c->nneeds && ready; j++) {
            Case *n = &cases[c->needs[j]];
            if (n->state != ST_DONE) ready = false;
        }
        if (!ready || !locks_free(c)) continue;
        if (!idle && weight(c) > room + 1e-9) continue;
        /* a case never seen before sorts first: it may be the long one */
        double e = c->est < 0 ? 1e9 : c->est;
        double be = best < 0 ? -1 : (cases[best].est < 0 ? 1e9 : cases[best].est);
        if (best < 0 || e > be) best = i;
    }
    return best;
}

/* A waiting case whose need finished without passing is skipped right away. */
static bool skip_unmet(void) {
    bool any = false;
    for (int i = 0; i < ncases; i++) {
        Case *c = &cases[i];
        if (!c->selected || c->state != ST_WAIT) continue;
        for (int j = 0; j < c->nneeds; j++) {
            Case *n = &cases[c->needs[j]];
            if (n->state == ST_DONE && n->verdict != V_PASS) {
                skip_case(c, n->name);
                any = true;
                break;
            }
        }
    }
    return any;
}

static int next_print;

static void print_in_order(void) {
    while (next_print < ncases) {
        Case *c = &cases[next_print];
        if (c->selected) {
            if (c->state != ST_DONE) break;
            fputs(c->report, stdout);
            c->printed = true;
        }
        next_print++;
    }
    fflush(stdout);
}

static void kill_all(int sig) {
    for (int i = 0; i < ncases; i++)
        if (cases[i].state == ST_RUN) kill(-cases[i].pid, sig);
}

/* ---- main ---- */

static void usage(void) {
    fprintf(stderr,
            "usage: vytotest [-j N] [--only GLOB]... [--list] [--timeout S] [--slowest N]\n"
            "                [--times FILE] PLAN...\n");
    exit(2);
}

int main(int argc, char **argv) {
    int jobs = 0, slowest = 0;
    bool list = false;
    const char *times = "tests/tmp/.vytotest-times";
    const char *env_t = getenv("VYTO_TEST_TIMEOUT");
    double def_timeout = env_t && atof(env_t) > 0 ? atof(env_t) : 300;
    const char **only = xmalloc(sizeof *only * (size_t)argc);
    const char **plans = xmalloc(sizeof *plans * (size_t)argc);
    int nonly = 0, nplans = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-j") == 0 && i + 1 < argc) jobs = atoi(argv[++i]);
        else if (strncmp(a, "-j", 2) == 0 && a[2]) jobs = atoi(a + 2);
        else if (strcmp(a, "--only") == 0 && i + 1 < argc) only[nonly++] = argv[++i];
        else if (strcmp(a, "--list") == 0) list = true;
        else if (strcmp(a, "--timeout") == 0 && i + 1 < argc) def_timeout = atof(argv[++i]);
        else if (strcmp(a, "--slowest") == 0 && i + 1 < argc) slowest = atoi(argv[++i]);
        else if (strcmp(a, "--times") == 0 && i + 1 < argc) times = argv[++i];
        else if (a[0] == '-' && a[1]) usage();
        else plans[nplans++] = a;
    }
    if (!nplans) usage();
    if (jobs <= 0) {
        const char *e = getenv("VYTO_TEST_JOBS");
        jobs = e && atoi(e) > 0 ? atoi(e) : (int)sysconf(_SC_NPROCESSORS_ONLN);
        if (jobs <= 0) jobs = 4;
    }
    if (def_timeout <= 0) die("--timeout must be positive");
    for (int i = 0; i < nplans; i++) parse_plan(plans[i], def_timeout);
    resolve_needs();
    for (int i = 0; i < ncases; i++) {
        if (!nonly) { cases[i].selected = true; continue; }
        for (int j = 0; j < nonly; j++)
            if (fnmatch(only[j], cases[i].name, 0) == 0) select_with_needs(i);
    }
    load_times(times);
    if (list) {
        for (int i = 0; i < ncases; i++)
            if (cases[i].selected) {
                if (cases[i].est >= 0) printf("%-40s %7.2fs\n", cases[i].name, cases[i].est);
                else printf("%-40s       ?\n", cases[i].name);
            }
        return 0;
    }
    int nsel = 0;
    for (int i = 0; i < ncases; i++) nsel += cases[i].selected;
    if (!nsel) die("no case matches");

    if (pipe(sigpipe_fd) != 0) die("pipe: %s", strerror(errno));
    for (int k = 0; k < 2; k++) {
        fcntl(sigpipe_fd[k], F_SETFL, fcntl(sigpipe_fd[k], F_GETFL) | O_NONBLOCK);
        fcntl(sigpipe_fd[k], F_SETFD, FD_CLOEXEC);
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    mkdir_p(g_tmproot);

    double t0 = now();
    int running = 0;
    for (;;) {
        if (interrupted) break;
        reap();
        running = 0;
        double load = 0;
        for (int i = 0; i < ncases; i++)
            if (cases[i].state == ST_RUN) { running++; load += weight(&cases[i]); }
        while (skip_unmet()) {}
        int idx;
        while (running < 3 * jobs && (idx = next_ready(jobs - load, running == 0)) >= 0) {
            start_case(&cases[idx]);
            running++;
            load += weight(&cases[idx]);
        }
        print_in_order();
        int left = 0;
        for (int i = 0; i < ncases; i++)
            if (cases[i].selected && cases[i].state != ST_DONE) left++;
        if (!left) break;
        if (!running) die("deadlock: %d cases wait on locks or needs nothing can free", left);

        /* timeouts: SIGTERM at the deadline, SIGKILL KILL_GRACE later */
        double t = now(), wake = t + 1.0;
        for (int i = 0; i < ncases; i++) {
            Case *c = &cases[i];
            if (c->state != ST_RUN) continue;
            if (!c->termed && t >= c->deadline) {
                c->termed = c->timed_out = true;
                c->kill_at = t + KILL_GRACE;
                kill(-c->pid, SIGTERM);
            } else if (c->termed && t >= c->kill_at) {
                kill(-c->pid, SIGKILL);
                c->kill_at = t + 3600;
            }
            double w = c->termed ? c->kill_at : c->deadline;
            if (w < wake) wake = w;
        }
        int ms = (int)((wake - t) * 1000) + 1;
        if (ms < 1) ms = 1;
        struct pollfd pfd = {sigpipe_fd[0], POLLIN, 0};
        if (poll(&pfd, 1, ms) > 0) {
            char drain[64];
            while (read(sigpipe_fd[0], drain, sizeof drain) > 0) {}
        }
    }

    if (interrupted) {
        kill_all(SIGTERM);
        double until = now() + 2.0;
        for (;;) {
            bool any = false;
            int st;
            pid_t pid;
            while ((pid = waitpid(-1, &st, WNOHANG)) > 0) {
                for (int i = 0; i < ncases; i++)
                    if (cases[i].state == ST_RUN && cases[i].pid == pid) cases[i].state = ST_DONE;
            }
            for (int i = 0; i < ncases; i++) any |= cases[i].state == ST_RUN;
            if (!any || now() > until) break;
            struct timespec ts = {0, 20 * 1000 * 1000};
            nanosleep(&ts, NULL);
        }
        kill_all(SIGKILL);
        fprintf(stderr, "vytotest: interrupted; every case was stopped\n");
        return 130;
    }

    int pass = 0, failn = 0, skip = 0;
    for (int i = 0; i < ncases; i++) {
        if (!cases[i].selected) continue;
        if (cases[i].verdict == V_PASS) pass++;
        else if (cases[i].verdict == V_FAIL) failn++;
        else skip++;
    }
    save_times(times);
    if (slowest > 0) {
        printf("slowest cases:\n");
        for (int k = 0; k < slowest; k++) {
            int best = -1;
            double bt = -1;
            for (int i = 0; i < ncases; i++) {
                Case *c = &cases[i];
                if (!c->selected || c->verdict == V_SKIP || c->printed == false) continue;
                double d = c->end - c->start;
                if (d > bt) { bt = d; best = i; }
            }
            if (best < 0) break;
            printf("  %7.2fs  %s\n", bt, cases[best].name);
            cases[best].printed = false; /* taken */
        }
    }
    printf("vytotest: %d passed, %d failed, %d skipped, in %.1fs at -j %d\n", pass, failn, skip,
           now() - t0, jobs);
    if (failn) {
        printf("failed:");
        for (int i = 0; i < ncases; i++)
            if (cases[i].selected && cases[i].verdict == V_FAIL) printf(" %s", cases[i].name);
        printf("\n");
    }
    return failn ? 1 : 0;
}
