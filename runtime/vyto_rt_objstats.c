/* ---- objstats: objects created, freed and alive, per type -----------------
   Amalgamated into vyto_rt.c. On in every debug build and in a --release build
   given --objstats (vytoc passes -DVT_OBJSTATS); off, and compiled out, in a
   plain release build and on a freestanding target.

   Every object carries its type, so counting is one increment where it is
   made (vt_alloc, str_alloc) and one where it is freed (vt_release). The
   counts live in a fixed table keyed by the type pointer, so the emitted code
   does not change and a release build that leaves this out is identical.

   An object made permanent (an immortal string, a function's closure
   singleton: vt_pin) is "kept", not alive: it is meant to last the program.
   live = created - freed - kept.

   Ways to see the table:
     - vyto/dev/objstats from the program: obj_stats_print(), obj_live(name)
     - kill -USR1 <pid> (POSIX): print it now, from the signal handler
     - VYTO_OBJSTATS=5: print it every 5 seconds, when something changed
     - VYTO_OBJSTATS=exit: when main returns, list what is still alive; a
       reference cycle shows up here
   The two settings combine: VYTO_OBJSTATS=exit,5.

   Everything that prints goes through os_out with its own number formatting
   and no malloc, so the same dump is safe to run inside the signal handler. */

#ifdef VT_OS_ON

#include <signal.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#endif

typedef struct { const VtType *type; int64_t made, freed, kept; } OsCount;

#define OS_SLOTS 2048 /* distinct types; a program past this shares one row */
static OsCount os_tab[OS_SLOTS];
static OsCount os_other;
/* Strings are most of the objects most programs make, so they skip the hash. */
static OsCount os_str = {&vt_string_type, 0, 0, 0};
#define OS_ROWS (OS_SLOTS + 2) /* the table, os_other, os_str */
static const VtType os_untyped = {"(untyped)", NULL, NULL, NULL};
static const VtType os_more = {"(more types)", NULL, NULL, NULL};

#ifdef VT_ATOMIC_RC
#define OS_INC(x) __atomic_fetch_add(&(x), 1, __ATOMIC_RELAXED)
#define OS_LOAD(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)
#else
#define OS_INC(x) ((x)++)
#define OS_LOAD(x) (x)
#endif

static OsCount *os_slot(const VtType *t) {
    if (t == &vt_string_type) return &os_str;
    if (!t) t = &os_untyped;
    uint64_t h = (uint64_t)(uintptr_t)t;
    h ^= h >> 17;
    h *= 0x9E3779B97F4A7C15ull;
    size_t i = (size_t)(h >> 40) & (OS_SLOTS - 1);
    for (int n = 0; n < OS_SLOTS; n++) {
        const VtType *cur = OS_LOAD(os_tab[i].type);
        if (cur == t) return &os_tab[i];
        if (!cur) {
#ifdef VT_ATOMIC_RC
            const VtType *expect = NULL;
            if (__atomic_compare_exchange_n(&os_tab[i].type, &expect, t, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) ||
                expect == t)
                return &os_tab[i];
            /* another thread took this slot for another type: keep probing */
#else
            os_tab[i].type = t;
            return &os_tab[i];
#endif
        }
        i = (i + 1) & (OS_SLOTS - 1);
    }
    os_other.type = &os_more;
    return &os_other;
}

/* ---- output: no stdio, no malloc, so the signal handler can use it ---- */

static void os_out(const char *s, size_t n) {
#ifdef _WIN32
    fwrite(s, 1, n, stderr);
#else
    while (n > 0) {
        ssize_t w = write(2, s, n);
        if (w <= 0) return;
        s += w;
        n -= (size_t)w;
    }
#endif
}

typedef struct { char b[256]; size_t n; } OsLine;

static void os_put(OsLine *l, const char *s) {
    while (*s && l->n < sizeof l->b) l->b[l->n++] = *s++;
}

/* `s` padded to `w` columns, left-aligned (a long type name is cut). */
static void os_put_left(OsLine *l, const char *s, int w) {
    int k = 0;
    while (s[k] && k < w && l->n < sizeof l->b) l->b[l->n++] = s[k++];
    while (k++ < w && l->n < sizeof l->b) l->b[l->n++] = ' ';
}

/* `v` right-aligned in `w` columns, with thousands separators. */
static void os_put_num(OsLine *l, int64_t v, int w) {
    char d[32];
    int k = 0, groups = 0;
    uint64_t u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    do {
        if (groups == 3) { d[k++] = ','; groups = 0; }
        d[k++] = (char)('0' + u % 10);
        u /= 10;
        groups++;
    } while (u && k < 30);
    if (v < 0) d[k++] = '-';
    for (int pad = w - k; pad > 0 && l->n < sizeof l->b; pad--) l->b[l->n++] = ' ';
    while (k > 0 && l->n < sizeof l->b) l->b[l->n++] = d[--k];
}

static void os_flush(OsLine *l) {
    if (l->n < sizeof l->b) l->b[l->n++] = '\n';
    os_out(l->b, l->n);
    l->n = 0;
}

static int64_t os_live_of(const OsCount *c) {
    int64_t live = OS_LOAD(c->made) - OS_LOAD(c->freed) - OS_LOAD(c->kept);
    return live < 0 ? 0 : live;   /* a count read mid-update on another thread */
}

static const OsCount *os_row(int i) {
    return i < OS_SLOTS ? &os_tab[i] : i == OS_SLOTS ? &os_other : &os_str;
}

/* The table, most alive first. `only_live` keeps the rows with live > 0 (the
   exit report); otherwise every type seen so far, up to `limit` rows. Picks
   the next-largest row by scanning, so it needs no sort buffer. */
static void os_dump(const char *title, bool only_live, int limit) {
    unsigned char picked[OS_ROWS] = {0};
    int64_t tl = 0, tm = 0, tf = 0, tk = 0;
    int ntypes = 0;
    for (int i = 0; i < OS_ROWS; i++) {
        const OsCount *c = os_row(i);
        if (!OS_LOAD(c->type)) continue;
        ntypes++;
        tl += os_live_of(c);
        tm += OS_LOAD(c->made);
        tf += OS_LOAD(c->freed);
        tk += OS_LOAD(c->kept);
    }
    OsLine l = {{0}, 0};
    os_put(&l, title);
    os_flush(&l);
    os_put(&l, "  ");
    os_put_left(&l, "type", 34);
    os_put(&l, "        live     created       freed");
    os_flush(&l);
    int shown = 0, hidden = 0;
    for (;;) {
        int best = -1;
        int64_t bl = -1, bm = -1;
        for (int i = 0; i < OS_ROWS; i++) {
            const OsCount *c = os_row(i);
            if (picked[i] || !OS_LOAD(c->type)) continue;
            int64_t lv = os_live_of(c), mv = OS_LOAD(c->made);
            if (only_live && lv == 0) continue;
            if (lv > bl || (lv == bl && mv > bm)) { best = i; bl = lv; bm = mv; }
        }
        if (best < 0) break;
        picked[best] = 1;
        if (shown >= limit) { hidden++; continue; }
        const OsCount *c = os_row(best);
        os_put(&l, "  ");
        os_put_left(&l, c->type->name ? c->type->name : "?", 34);
        os_put_num(&l, bl, 12);
        os_put_num(&l, OS_LOAD(c->made), 12);
        os_put_num(&l, OS_LOAD(c->freed), 12);
        os_flush(&l);
        shown++;
    }
    if (hidden) {
        os_put(&l, "  (");
        os_put_num(&l, hidden, 0);
        os_put(&l, " more types not shown)");
        os_flush(&l);
    }
    os_put(&l, "  ");
    os_put_left(&l, "total", 34);
    os_put_num(&l, tl, 12);
    os_put_num(&l, tm, 12);
    os_put_num(&l, tf, 12);
    os_flush(&l);
    if (tk) {
        os_put(&l, "  plus ");
        os_put_num(&l, tk, 0);
        os_put(&l, " kept for the whole program (constants, function values)");
        os_flush(&l);
    }
    (void)ntypes;
}

/* ---- the periodic print (VYTO_OBJSTATS=<seconds>) ---- */

static int64_t os_every_s;           /* 0: off */
static int64_t os_next_s;
static int64_t os_last_made = -1, os_last_freed = -1;
static bool os_at_exit;
static unsigned os_tick;

/* Checked every 4096 allocations, so a busy program pays one clock read per
   4096 objects; an idle one allocates nothing, and has nothing new to show. */
static void os_maybe_print(void) {
    /* time(), not a monotonic clock: plain C99, and a clock step only moves
       one print earlier or later */
    int64_t now = (int64_t)time(NULL);
    if (now >= os_next_s - os_every_s && now < os_next_s) return;
    os_next_s = now + os_every_s;
    int64_t m = 0, f = 0;
    for (int i = 0; i < OS_ROWS; i++) {
        const OsCount *c = os_row(i);
        m += OS_LOAD(c->made);
        f += OS_LOAD(c->freed);
    }
    if (m == os_last_made && f == os_last_freed) return;
    os_last_made = m;
    os_last_freed = f;
    os_dump("vyto objects:", false, 25);
}

static void vt_os_made(const VtType *t) {
    OS_INC(os_slot(t)->made);
    if (os_every_s && (++os_tick & 4095u) == 0) os_maybe_print();
}
static void vt_os_freed(const VtType *t) { OS_INC(os_slot(t)->freed); }
static void vt_os_kept(const VtType *t) { OS_INC(os_slot(t)->kept); }

#ifdef SIGUSR1
static void os_on_usr1(int sig) {
    (void)sig;
    os_dump("vyto objects (SIGUSR1):", false, 40);
}
#endif

/* Called once from vt_set_args, before main. */
static void vt_objstats_init(void) {
    const char *e = getenv("VYTO_OBJSTATS");
    while (e && *e) {
        if (strncmp(e, "exit", 4) == 0 && (e[4] == 0 || e[4] == ',')) os_at_exit = true;
        else if (*e >= '0' && *e <= '9') {
            int64_t s = 0;
            while (*e >= '0' && *e <= '9') s = s * 10 + (*e++ - '0');
            if (s > 0) {
                os_every_s = s;
                os_next_s = (int64_t)time(NULL) + s;
            }
            continue;
        }
        while (*e && *e != ',') e++;
        if (*e == ',') e++;
    }
    /* POSIX only (Windows has no SIGUSR1). Only where nothing claimed it
       before main: a host process (Android's runtime uses SIGUSR1) keeps its
       own, and an app that installs one later (vyto/os/reactor) replaces
       this. sigaction looks without touching; signal() is the fallback where
       the headers only give C99, and swaps back at once if it was taken. */
#if defined(SIGUSR1) && defined(SA_RESTART)
    struct sigaction old;
    if (sigaction(SIGUSR1, NULL, &old) == 0 && old.sa_handler == SIG_DFL &&
        !(old.sa_flags & SA_SIGINFO)) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = os_on_usr1;
        sa.sa_flags = SA_RESTART;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGUSR1, &sa, NULL);
    }
#elif defined(SIGUSR1)
    void (*old)(int) = signal(SIGUSR1, os_on_usr1);
    if (old != SIG_DFL && old != SIG_ERR) signal(SIGUSR1, old);
#endif
}

/* ---- called by emitted code and by vyto/dev/objstats ---- */

void vt_objstats_exit(void) {
    if (!os_at_exit) return;
    int64_t live = 0;
    for (int i = 0; i < OS_ROWS; i++) live += os_live_of(os_row(i));
    if (live == 0) {
        static const char none[] = "vyto: no objects alive when main returned\n";
        os_out(none, sizeof none - 1);
        return;
    }
    os_dump("vyto: objects still alive when main returned (a reference cycle, or "
            "something never released):", true, 100);
}

void vt_objstats_print(void) { os_dump("vyto objects:", false, 40); }

int32_t vt_objstats_enabled(void) { return 1; }

/* `name` matches a type of that name, and the more specific names that
   start with it and a space: "env" counts every "env app.vt:12" (one per
   closure that captures), "bound" every "bound Class.method". */
int64_t vt_objstats_live(const char *name) {
    int64_t n = 0;
    size_t k = strlen(name);
    for (int i = 0; i < OS_ROWS; i++) {
        const OsCount *c = os_row(i);
        const VtType *t = OS_LOAD(c->type);
        if (t && t->name && strncmp(t->name, name, k) == 0 &&
            (t->name[k] == 0 || t->name[k] == ' '))
            n += os_live_of(c);
    }
    return n;
}

int64_t vt_objstats_live_total(void) {
    int64_t n = 0;
    for (int i = 0; i < OS_ROWS; i++) n += os_live_of(os_row(i));
    return n;
}

#else /* counting is off: a plain release build, or freestanding */

void vt_objstats_exit(void) {}

void vt_objstats_print(void) {
#ifndef VT_NO_LIBC
    static const char msg[] = "vyto: object counts are off in this build "
                              "(build without --release, or add --objstats)\n";
    fwrite(msg, 1, sizeof msg - 1, stderr);
#endif
}

int32_t vt_objstats_enabled(void) { return 0; }
int64_t vt_objstats_live(const char *name) { (void)name; return -1; }
int64_t vt_objstats_live_total(void) { return -1; }

#endif /* VT_OS_ON */

/* Make an object last the program: references to it stop counting, and it
   is never freed. For singletons that are meant to live forever, so they do
   not show up as alive in the exit report. */
void *vt_pin(void *p) {
    if (p) {
        VtObj *o = (VtObj *)p;
        if (o->rc >= 0) {
            o->rc = -1;
            VT_OS_KEPT(o->type);
        }
    }
    return p;
}
