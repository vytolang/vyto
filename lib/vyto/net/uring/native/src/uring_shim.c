/* vyto/net/uring native backing: io_uring through its three raw system calls.

   No liburing. The ABI below is the kernel's own (include/uapi/linux/io_uring.h),
   restated under vtu_ names. That is deliberate: the build machine's
   <linux/io_uring.h> comes from linux-libc-dev, which can be years older than
   the running kernel (a 22.04 box has 5.15 headers under a 6.8 kernel), and
   every feature used here (multishot recv, provided buffer rings, direct
   descriptors, DEFER_TASKRUN) is newer than 5.15's header. The layouts are
   fixed by the kernel ABI and never change; only new fields are appended.

   The shim owns the rings and nothing else. It prepares submission entries,
   submits, waits, copies completions out in bulk, and keeps provided-buffer
   rings fed. What a completion means, and what to submit next, is decided in
   Vyto. A completion carries the caller's 64-bit tag and nothing more.

   Conventions (the file_shim.c / mmap_shim.c ones): vtu_open is the
   constructor and returns NULL on failure (vtu_last_error says why), vtu_free
   is the single free, and every other call returns >= 0 on success and a
   negative errno on failure.

   vytoc compiles every C file in native/src for every target, so the file has a
   stub arm for everything that is not Linux, and for --freestanding
   (VT_NO_LIBC). The stubs fail as the kernel would without io_uring: ENOSYS. */

/* syscall(), MAP_POPULATE and MAP_ANONYMOUS are not C99: ask for them before
   the first include, since <stdint.h> already fixes the feature set. */
#if defined(__linux__) && !defined(VT_NO_LIBC) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include <stdint.h>

#if defined(VT_NO_LIBC) || !defined(__linux__)

void   *vtu_open(int e, int c, int f, int m) { (void)e; (void)c; (void)f; (void)m; return 0; }
int     vtu_last_error(void) { return -38; }
void    vtu_free(void *r) { (void)r; }
int     vtu_fd(void *r) { (void)r; return -1; }
int     vtu_files(void *r) { (void)r; return 0; }
int64_t vtu_features(void *r) { (void)r; return 0; }
int     vtu_buf_ring(void *r, int g, int n, int s, char *m) { (void)r; (void)g; (void)n; (void)s; (void)m; return -38; }
void    vtu_buf_put(void *r, int g, int b) { (void)r; (void)g; (void)b; }
int     vtu_accept(void *r, int l, int64_t t, int m) { (void)r; (void)l; (void)t; (void)m; return -38; }
int     vtu_recv(void *r, int s, int g, int64_t t) { (void)r; (void)s; (void)g; (void)t; return -38; }
int     vtu_send(void *r, int s, const char *b, int64_t o, int64_t n, int64_t t, int w) { (void)r; (void)s; (void)b; (void)o; (void)n; (void)t; (void)w; return -38; }
int     vtu_shutdown(void *r, int s, int64_t t) { (void)r; (void)s; (void)t; return -38; }
int     vtu_close(void *r, int s, int64_t t) { (void)r; (void)s; (void)t; return -38; }
int     vtu_cancel(void *r, int64_t w, int64_t t) { (void)r; (void)w; (void)t; return -38; }
int     vtu_pending(void *r) { (void)r; return 0; }
int     vtu_submit(void *r) { (void)r; return -38; }
int     vtu_wait(void *r, int n, int64_t u) { (void)r; (void)n; (void)u; return -38; }
int     vtu_reap(void *r, int64_t *o, int m) { (void)r; (void)o; (void)m; return 0; }
int64_t vtu_raise_nofile(void) { return -38; }

#else

#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>

/* The syscall numbers are the same on every architecture since 5.1 (the
   unified table), so these are only a fallback for old libc headers. */
#ifndef __NR_io_uring_setup
#define __NR_io_uring_setup    425
#endif
#ifndef __NR_io_uring_enter
#define __NR_io_uring_enter    426
#endif
#ifndef __NR_io_uring_register
#define __NR_io_uring_register 427
#endif

/* ---- the kernel ABI ---------------------------------------------------- */

struct vtu_sqring_offsets { uint32_t head, tail, ring_mask, ring_entries, flags, dropped, array, resv1; uint64_t user_addr; };
struct vtu_cqring_offsets { uint32_t head, tail, ring_mask, ring_entries, overflow, cqes, flags, resv1; uint64_t user_addr; };
struct vtu_params {
    uint32_t sq_entries, cq_entries, flags, sq_thread_cpu, sq_thread_idle, features, wq_fd, resv[3];
    struct vtu_sqring_offsets sq_off;
    struct vtu_cqring_offsets cq_off;
};

/* 64 bytes. Field offsets: opcode 0, flags 1, ioprio 2, fd 4, off 8, addr 16,
   len 24, op_flags 28, user_data 32, buf_index 40, personality 42,
   file_index 44, addr3 48. */
struct vtu_sqe {
    uint8_t  opcode;
    uint8_t  flags;
    uint16_t ioprio;
    int32_t  fd;
    uint64_t off;
    uint64_t addr;
    uint32_t len;
    uint32_t op_flags;
    uint64_t user_data;
    uint16_t buf_index;
    uint16_t personality;
    uint32_t file_index;
    uint64_t addr3;
    uint64_t pad2;
};
struct vtu_cqe { uint64_t user_data; int32_t res; uint32_t flags; };

struct vtu_getevents_arg { uint64_t sigmask; uint32_t sigmask_sz; uint32_t pad; uint64_t ts; };
struct vtu_timespec { int64_t tv_sec; int64_t tv_nsec; };
struct vtu_rsrc_register { uint32_t nr; uint32_t flags; uint64_t resv2; uint64_t data; uint64_t tags; };
struct vtu_buf_reg { uint64_t ring_addr; uint32_t ring_entries; uint16_t bgid; uint16_t flags; uint64_t resv[3]; };
struct vtu_buf { uint64_t addr; uint32_t len; uint16_t bid; uint16_t resv; };

typedef char vtu_sqe_is_64[sizeof(struct vtu_sqe) == 64 ? 1 : -1];
typedef char vtu_params_is_120[sizeof(struct vtu_params) == 120 ? 1 : -1];

enum {
    OP_ACCEPT = 13, OP_ASYNC_CANCEL = 14, OP_CLOSE = 19, OP_SEND = 26,
    OP_RECV = 27, OP_SHUTDOWN = 34
};
#define SQE_FIXED_FILE     (1u << 0)
#define SQE_BUFFER_SELECT  (1u << 5)

#define SETUP_CQSIZE        (1u << 3)
#define SETUP_SUBMIT_ALL    (1u << 7)
#define SETUP_COOP_TASKRUN  (1u << 8)
#define SETUP_SINGLE_ISSUER (1u << 12)
#define SETUP_DEFER_TASKRUN (1u << 13)

#define FEAT_SINGLE_MMAP    (1u << 0)
#define FEAT_EXT_ARG        (1u << 8)

#define ENTER_GETEVENTS     (1u << 0)
#define ENTER_EXT_ARG       (1u << 3)

#define REG_FILES2          13
#define REG_PBUF_RING       22
#define RSRC_SPARSE         (1u << 0)

#define ACCEPT_MULTISHOT    (1u << 0)
#define RECV_MULTISHOT      (1u << 1)
#define FILE_INDEX_ALLOC    (~0u)

#define OFF_SQ_RING 0ULL
#define OFF_CQ_RING 0x8000000ULL
#define OFF_SQES    0x10000000ULL

/* ---- a ring ------------------------------------------------------------ */

#define VTU_GROUPS 8

typedef struct {
    struct vtu_buf *ring;     /* page-aligned, `entries` slots; the tail lives in slot 0's resv */
    char *mem;                /* the caller's buffer memory, count * size bytes */
    uint32_t entries, mask, size;
    uint16_t tail;            /* local tail, published at the next submit */
    uint16_t published;
    size_t map_len;
} vtu_group;

typedef struct {
    int fd;
    uint32_t features;
    int files;
    /* SQ */
    void *sq_map; size_t sq_map_len;
    uint32_t *sq_head, *sq_tail, *sq_array;
    uint32_t sq_mask, sq_entries;
    struct vtu_sqe *sqes; size_t sqes_len;
    uint32_t sq_local_tail;   /* entries written, not yet published */
    /* CQ */
    void *cq_map; size_t cq_map_len;
    uint32_t *cq_head, *cq_tail;
    uint32_t cq_mask;
    struct vtu_cqe *cqes;
    vtu_group groups[VTU_GROUPS];
} vtu_ring;

static int g_last_error;

int vtu_last_error(void) { return g_last_error; }

static int sys_setup(unsigned entries, struct vtu_params *p) {
    return (int)syscall(__NR_io_uring_setup, entries, p);
}
static int sys_enter(int fd, unsigned submit, unsigned wait, unsigned flags, void *arg, size_t argsz) {
    return (int)syscall(__NR_io_uring_enter, fd, submit, wait, flags, arg, argsz);
}
static int sys_register(int fd, unsigned op, void *arg, unsigned nr) {
    return (int)syscall(__NR_io_uring_register, fd, op, arg, nr);
}

void vtu_free(void *h) {
    vtu_ring *r = h;
    if (!r) return;
    for (int g = 0; g < VTU_GROUPS; g++)
        if (r->groups[g].ring) munmap(r->groups[g].ring, r->groups[g].map_len);
    if (r->sqes) munmap(r->sqes, r->sqes_len);
    if (r->cq_map && r->cq_map != r->sq_map) munmap(r->cq_map, r->cq_map_len);
    if (r->sq_map) munmap(r->sq_map, r->sq_map_len);
    if (r->fd >= 0) close(r->fd);
    free(r);
}

/* entries: submission queue size; cq: completion queue size (0 = 2x entries);
   files: direct-descriptor table size (0 = none); mode bit 0: single issuer
   with deferred task work (the loop thread is the only one to touch the ring,
   and completion work runs only when it enters the kernel). */
void *vtu_open(int entries, int cq, int files, int mode) {
    vtu_ring *r = calloc(1, sizeof *r);
    if (!r) { g_last_error = -ENOMEM; return 0; }
    r->fd = -1;
    struct vtu_params p;
    memset(&p, 0, sizeof p);
    p.flags = SETUP_SUBMIT_ALL;
    if (cq > 0) { p.flags |= SETUP_CQSIZE; p.cq_entries = (uint32_t)cq; }
    if (mode & 1) p.flags |= SETUP_SINGLE_ISSUER | SETUP_DEFER_TASKRUN;
    else p.flags |= SETUP_COOP_TASKRUN;
    int fd = sys_setup((unsigned)entries, &p);
    if (fd < 0) { g_last_error = -errno; free(r); return 0; }
    r->fd = fd;
    r->features = p.features;
    if (!(p.features & FEAT_SINGLE_MMAP) || !(p.features & FEAT_EXT_ARG)) {
        g_last_error = -ENOSYS; vtu_free(r); return 0;     /* older than 5.11 */
    }
    size_t sq_len = p.sq_off.array + p.sq_entries * sizeof(uint32_t);
    size_t cq_len = p.cq_off.cqes + p.cq_entries * sizeof(struct vtu_cqe);
    size_t len = sq_len > cq_len ? sq_len : cq_len;
    void *m = mmap(0, len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd, OFF_SQ_RING);
    if (m == MAP_FAILED) { g_last_error = -errno; vtu_free(r); return 0; }
    r->sq_map = r->cq_map = m;
    r->sq_map_len = r->cq_map_len = len;
    char *b = m;
    r->sq_head = (uint32_t *)(b + p.sq_off.head);
    r->sq_tail = (uint32_t *)(b + p.sq_off.tail);
    r->sq_mask = *(uint32_t *)(b + p.sq_off.ring_mask);
    r->sq_entries = *(uint32_t *)(b + p.sq_off.ring_entries);
    r->sq_array = (uint32_t *)(b + p.sq_off.array);
    r->cq_head = (uint32_t *)(b + p.cq_off.head);
    r->cq_tail = (uint32_t *)(b + p.cq_off.tail);
    r->cq_mask = *(uint32_t *)(b + p.cq_off.ring_mask);
    r->cqes = (struct vtu_cqe *)(b + p.cq_off.cqes);
    r->sqes_len = p.sq_entries * sizeof(struct vtu_sqe);
    void *s = mmap(0, r->sqes_len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd, OFF_SQES);
    if (s == MAP_FAILED) { g_last_error = -errno; r->sqes = 0; vtu_free(r); return 0; }
    r->sqes = s;
    /* The index array never changes: entry i of the ring is sqes[i]. */
    for (uint32_t i = 0; i < r->sq_entries; i++) r->sq_array[i] = i;
    r->sq_local_tail = *r->sq_tail;
    if (files > 0) {
        struct vtu_rsrc_register reg;
        memset(&reg, 0, sizeof reg);
        reg.nr = (uint32_t)files;
        reg.flags = RSRC_SPARSE;
        if (sys_register(fd, REG_FILES2, &reg, sizeof reg) < 0) {
            g_last_error = -errno; vtu_free(r); return 0;
        }
        r->files = files;
    }
    return r;
}

int vtu_fd(void *h) { return ((vtu_ring *)h)->fd; }
int vtu_files(void *h) { return ((vtu_ring *)h)->files; }
int64_t vtu_features(void *h) { return ((vtu_ring *)h)->features; }

/* ---- provided buffer rings --------------------------------------------- */

static void group_publish(vtu_ring *r) {
    for (int g = 0; g < VTU_GROUPS; g++) {
        vtu_group *gp = &r->groups[g];
        if (gp->ring && gp->tail != gp->published) {
            uint16_t *tailp = &gp->ring[0].resv;
            __atomic_store_n(tailp, gp->tail, __ATOMIC_RELEASE);
            gp->published = gp->tail;
        }
    }
}

/* Hands the kernel `count` buffers of `size` bytes, laid end to end in `mem`
   (the caller's memory, which must outlive the ring), as buffer group
   `group`. count must be a power of two, at most 32768. Buffer i is
   mem + i * size; a receive that picks it reports i in its completion. */
int vtu_buf_ring(void *h, int group, int count, int size, char *mem) {
    vtu_ring *r = h;
    if (group < 0 || group >= VTU_GROUPS || count <= 0 || count > 32768 || (count & (count - 1)))
        return -EINVAL;
    vtu_group *gp = &r->groups[group];
    if (gp->ring) return -EEXIST;
    size_t len = (size_t)count * sizeof(struct vtu_buf);
    long page = sysconf(_SC_PAGESIZE);
    len = (len + (size_t)page - 1) & ~((size_t)page - 1);
    void *m = mmap(0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (m == MAP_FAILED) return -errno;
    struct vtu_buf_reg reg;
    memset(&reg, 0, sizeof reg);
    reg.ring_addr = (uint64_t)(uintptr_t)m;
    reg.ring_entries = (uint32_t)count;
    reg.bgid = (uint16_t)group;
    if (sys_register(r->fd, REG_PBUF_RING, &reg, 1) < 0) {
        int e = errno;
        /* Ubuntu's 6.8.0-136 and later reject a registration whose reserved
           words are all zero (Launchpad #2162843). A correct kernel never
           sees this second try. */
        reg.resv[0] = 1;
        if (e != EINVAL || sys_register(r->fd, REG_PBUF_RING, &reg, 1) < 0) {
            int e2 = errno;
            munmap(m, len);
            return -(e == EINVAL ? e2 : e);
        }
    }
    gp->ring = m;
    gp->map_len = len;
    gp->mem = mem;
    gp->entries = (uint32_t)count;
    gp->mask = (uint32_t)count - 1;
    gp->size = (uint32_t)size;
    gp->tail = 0;
    gp->published = 0;
    for (int i = 0; i < count; i++) {
        struct vtu_buf *b = &gp->ring[i];
        b->addr = (uint64_t)(uintptr_t)(mem + (size_t)i * (size_t)size);
        b->len = (uint32_t)size;
        b->bid = (uint16_t)i;
    }
    gp->tail = (uint16_t)count;
    group_publish(r);
    return 0;
}

/* Gives buffer `bid` back to the kernel. It is published at the next submit
   or wait, so a batch of puts costs one store. */
void vtu_buf_put(void *h, int group, int bid) {
    vtu_ring *r = h;
    vtu_group *gp = &r->groups[group];
    struct vtu_buf *b = &gp->ring[gp->tail & gp->mask];
    /* Slot 0's resv is the ring's tail: write only the descriptor fields. */
    b->addr = (uint64_t)(uintptr_t)(gp->mem + (size_t)bid * gp->size);
    b->len = gp->size;
    b->bid = (uint16_t)bid;
    gp->tail++;
}

/* ---- submission -------------------------------------------------------- */

static int enter_submit(vtu_ring *r) {
    uint32_t n = r->sq_local_tail - *r->sq_tail;
    group_publish(r);
    __atomic_store_n(r->sq_tail, r->sq_local_tail, __ATOMIC_RELEASE);
    if (n == 0) return 0;
    for (;;) {
        int rc = sys_enter(r->fd, n, 0, 0, 0, 0);
        if (rc >= 0) return rc;
        if (errno == EINTR) continue;
        return -errno;
    }
}

/* The next free entry, zeroed, or NULL when the queue is full even after
   submitting what it holds. */
static struct vtu_sqe *next_sqe(vtu_ring *r) {
    uint32_t head = __atomic_load_n(r->sq_head, __ATOMIC_ACQUIRE);
    if (r->sq_local_tail - head >= r->sq_entries) {
        enter_submit(r);
        head = __atomic_load_n(r->sq_head, __ATOMIC_ACQUIRE);
        if (r->sq_local_tail - head >= r->sq_entries) return 0;
    }
    struct vtu_sqe *e = &r->sqes[r->sq_local_tail & r->sq_mask];
    memset(e, 0, sizeof *e);
    r->sq_local_tail++;
    return e;
}

/* Accepts one connection on the ordinary socket `lfd` into a free slot of the
   ring's direct-descriptor table; the completion's result is the slot. With
   `multishot`, it keeps accepting until it fails. */
int vtu_accept(void *h, int lfd, int64_t tag, int multishot) {
    vtu_ring *r = h;
    struct vtu_sqe *e = next_sqe(r);
    if (!e) return -EBUSY;
    e->opcode = OP_ACCEPT;
    e->fd = lfd;
    e->ioprio = multishot ? ACCEPT_MULTISHOT : 0;
    e->file_index = FILE_INDEX_ALLOC;
    e->user_data = (uint64_t)tag;
    return 0;
}

/* A multishot receive on direct descriptor `slot`, into buffers picked from
   group `group`. Each completion's flags carry the buffer id in their top 16
   bits; while it stays armed, they also carry F_MORE. */
int vtu_recv(void *h, int slot, int group, int64_t tag) {
    vtu_ring *r = h;
    struct vtu_sqe *e = next_sqe(r);
    if (!e) return -EBUSY;
    e->opcode = OP_RECV;
    e->flags = SQE_FIXED_FILE | SQE_BUFFER_SELECT;
    e->ioprio = RECV_MULTISHOT;
    e->fd = slot;
    e->buf_index = (uint16_t)group;
    e->user_data = (uint64_t)tag;
    return 0;
}

/* Sends `n` bytes at buf + off on direct descriptor `slot`. The bytes must
   stay where they are, unchanged, until the completion arrives. With
   `nowait`, a socket whose send buffer is full completes at once with EAGAIN
   (or a short count) instead of waiting for the peer to read. */
int vtu_send(void *h, int slot, const char *buf, int64_t off, int64_t n, int64_t tag, int nowait) {
    vtu_ring *r = h;
    struct vtu_sqe *e = next_sqe(r);
    if (!e) return -EBUSY;
    e->opcode = OP_SEND;
    e->flags = SQE_FIXED_FILE;
    e->fd = slot;
    e->addr = (uint64_t)(uintptr_t)(buf + off);
    e->len = (uint32_t)n;
    e->op_flags = MSG_NOSIGNAL | (nowait ? MSG_DONTWAIT : 0);
    e->user_data = (uint64_t)tag;
    return 0;
}

int vtu_shutdown(void *h, int slot, int64_t tag) {
    vtu_ring *r = h;
    struct vtu_sqe *e = next_sqe(r);
    if (!e) return -EBUSY;
    e->opcode = OP_SHUTDOWN;
    e->flags = SQE_FIXED_FILE;
    e->fd = slot;
    e->len = 1;               /* SHUT_WR */
    e->user_data = (uint64_t)tag;
    return 0;
}

/* Closes direct descriptor `slot`, freeing it for the next accept. An
   operation still pending on it keeps the socket alive until it ends, so
   cancel a connection's armed receive first. */
int vtu_close(void *h, int slot, int64_t tag) {
    vtu_ring *r = h;
    struct vtu_sqe *e = next_sqe(r);
    if (!e) return -EBUSY;
    e->opcode = OP_CLOSE;
    e->file_index = (uint32_t)slot + 1;
    e->user_data = (uint64_t)tag;
    return 0;
}

/* Cancels the pending operation whose tag is `which`. The kernel finds it by
   tag in a hash table, so this costs the same with 100,000 receives armed. */
int vtu_cancel(void *h, int64_t which, int64_t tag) {
    vtu_ring *r = h;
    struct vtu_sqe *e = next_sqe(r);
    if (!e) return -EBUSY;
    e->opcode = OP_ASYNC_CANCEL;
    e->fd = -1;
    e->addr = (uint64_t)which;
    e->user_data = (uint64_t)tag;
    return 0;
}

int vtu_pending(void *h) {
    vtu_ring *r = h;
    return (int)(r->sq_local_tail - *r->sq_tail);
}

/* Submits what is queued and runs completion work, without waiting. */
int vtu_submit(void *h) {
    vtu_ring *r = h;
    uint32_t n = r->sq_local_tail - *r->sq_tail;
    group_publish(r);
    __atomic_store_n(r->sq_tail, r->sq_local_tail, __ATOMIC_RELEASE);
    for (;;) {
        int rc = sys_enter(r->fd, n, 0, ENTER_GETEVENTS, 0, 0);
        if (rc >= 0) return rc;
        if (errno == EINTR) return 0;
        return -errno;
    }
}

/* Submits what is queued, then waits until `want` completions are ready or
   `timeout_us` passes (< 0: no limit). Returns >= 0 either way; a timeout is
   not an error. */
int vtu_wait(void *h, int want, int64_t timeout_us) {
    vtu_ring *r = h;
    uint32_t n = r->sq_local_tail - *r->sq_tail;
    group_publish(r);
    __atomic_store_n(r->sq_tail, r->sq_local_tail, __ATOMIC_RELEASE);
    struct vtu_timespec ts;
    struct vtu_getevents_arg arg;
    memset(&arg, 0, sizeof arg);
    unsigned flags = ENTER_GETEVENTS;
    void *argp = 0;
    size_t argsz = 0;
    if (timeout_us >= 0) {
        ts.tv_sec = timeout_us / 1000000;
        ts.tv_nsec = (timeout_us % 1000000) * 1000;
        arg.ts = (uint64_t)(uintptr_t)&ts;
        flags |= ENTER_EXT_ARG;
        argp = &arg;
        argsz = sizeof arg;
    }
    if (want < 0) want = 0;
    int rc = sys_enter(r->fd, n, (unsigned)want, flags, argp, argsz);
    if (rc >= 0) return rc;
    if (errno == ETIME || errno == EINTR || errno == EAGAIN || errno == EBUSY) return 0;
    return -errno;
}

/* Copies up to `max` ready completions into out[3i] = tag, out[3i+1] =
   result, out[3i+2] = flags, and consumes them. Returns how many. */
int vtu_reap(void *h, int64_t *out, int max) {
    vtu_ring *r = h;
    uint32_t head = *r->cq_head;
    uint32_t tail = __atomic_load_n(r->cq_tail, __ATOMIC_ACQUIRE);
    int n = 0;
    while (head != tail && n < max) {
        struct vtu_cqe *c = &r->cqes[head & r->cq_mask];
        out[3 * n] = (int64_t)c->user_data;
        out[3 * n + 1] = c->res;
        out[3 * n + 2] = c->flags;
        head++;
        n++;
    }
    __atomic_store_n(r->cq_head, head, __ATOMIC_RELEASE);
    return n;
}

/* Raises this process's soft file limit to its hard limit and returns the new
   soft limit. A direct-descriptor table may be as large as that limit. */
int64_t vtu_raise_nofile(void) {
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) != 0) return -errno;
    if (rl.rlim_cur < rl.rlim_max) {
        rl.rlim_cur = rl.rlim_max;
        if (setrlimit(RLIMIT_NOFILE, &rl) != 0) return -errno;
    }
    return rl.rlim_cur == RLIM_INFINITY ? (int64_t)1 << 20 : (int64_t)rl.rlim_cur;
}

#endif
