#include "procint.h"
#include "vm.h"
#include "files.h"
#include "ramfs.h"
#include "heap.h"
#include "timer.h"
#include "rtc.h"
#include "rand.h"
#include "store.h"
#include "version.h"
#include "sock.h"
#include "net.h"
#include "http.h"
#include "mm.h"

// TaskBoard's system calls: the Linux x86-64 numbers, arguments and
// structures, so programs built for Linux (static ones) run here too.
// Pointers from a program are never trusted: every byte goes through
// vm_copy_in / vm_copy_out, and a bad one is -EFAULT, not a crash.

#define EPERM   1
#define ENOENT  2
#define EINTR   4
#define EBADF   9
#define EAGAIN  11
#define ENOMEM  12
#define EFAULT  14
#define EEXIST  17
#define ENOTDIR 20
#define EISDIR  21
#define EINVAL  22
#define EMFILE  24
#define ENOTTY  25
#define ESPIPE  29
#define EPIPE   32
#define ERANGE  34
#define ENOSYS  38
#define ENOTSOCK 88
#define EAFNOSUPPORT 97

#define O_ACCMODE   3
#define O_CREAT     0x40
#define O_TRUNC     0x200
#define O_APPEND    0x400
#define O_NONBLOCK  0x800
#define O_DIRECTORY 0x10000

#define EPOLLIN  1
#define EPOLLOUT 4
#define EPOLLHUP 0x10

#define NOT_MINE (-100000)

static int slen(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static void cpy(char *d, const char *s, int max)
{
    int i = 0;
    for (; s[i] && i < max - 1; i++)
        d[i] = s[i];
    d[i] = 0;
}

static uint64_t CR3(void) { return cur->mm->cr3; }

static int user_path(uint64_t uva, char *out)
{
    char raw[PATH_MAX];
    if (vm_strcpy_in(CR3(), raw, uva, PATH_MAX) < 0)
        return -EFAULT;
    path_resolve(cur->cwd, raw, out);
    return 0;
}

static struct ofile *fdp(int64_t fd)
{
    if (fd < 0 || fd >= PROC_FDS)
        return 0;
    return cur->files->fd[fd];
}

static int fd_install(struct ofile *f, int from)
{
    for (int i = from; i < PROC_FDS; i++)
        if (!cur->files->fd[i]) {
            cur->files->fd[i] = f;
            return i;
        }
    return -EMFILE;
}

// a blocking call that must wait: sleep until something changes (or the
// deadline passes), then run the same system call again from the top
static int64_t wait_io(struct regs *r, uint64_t deadline)
{
    cur->why = B_IO;
    cur->wake_ms = deadline;
    cur->deadline = deadline;
    proc_block(r, P_BLOCKED, 1);
    return 0;
}

static int deadline_passed(void)
{
    return cur->deadline && timer_uptime_ms() >= cur->deadline;
}

// --- console, files, pipes ----------------------------------------------------------

static int readable(struct ofile *f)
{
    if (f->type == F_EVENTFD)
        return f->count > 0;
    if (f->type == F_SOCKET)
        return sock_readable(f->sk);
    if (f->type == F_CONSOLE) {
        struct tty *y = tty_for(cur->con, 0);
        return y && (y->in_n || y->eof);
    }
    if (f->type == F_PIPE_R)
        return f->pipe->len || !f->pipe->writers;
    return 1;
}

static int writable(struct ofile *f)
{
    if (f->type == F_SOCKET)
        return sock_writable(f->sk);
    if (f->type == F_PIPE_W)
        return f->pipe->len < PIPE_BUF_SZ || !f->pipe->readers;
    return f->type != F_PIPE_R;
}

static int64_t do_read(int64_t fd, uint64_t buf, uint64_t n, struct regs *r)
{
    struct ofile *f = fdp(fd);
    if (!f)
        return -EBADF;
    if (!n)
        return 0;
    if (f->type == F_NULL)
        return 0;
    if (f->type == F_ZERO || f->type == F_RANDOM) {
        uint8_t b[256];
        uint64_t done = 0;
        while (done < n) {
            uint64_t k = n - done > sizeof b ? sizeof b : n - done;
            if (f->type == F_RANDOM) rand_bytes(b, (uint32_t)k);
            else for (uint64_t i = 0; i < k; i++) b[i] = 0;
            if (vm_copy_out(CR3(), buf + done, b, k)) return done ? (int64_t)done : -EFAULT;
            done += k;
        }
        return (int64_t)n;
    }
    if (f->type == F_EVENTFD) {           // the counter, then back to zero
        if (n < 8) return -EINVAL;
        if (!f->count) {
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            return wait_io(r, 0);
        }
        uint64_t v = f->semaphore ? 1 : f->count;
        f->count -= v;
        return vm_copy_out(CR3(), buf, &v, 8) ? -EFAULT : 8;
    }
    if (f->type == F_SOCKET) {
        static uint8_t sb[8192];
        uint64_t want = n > sizeof sb ? sizeof sb : n;
        int k = sock_recv(f->sk, sb, (uint32_t)want);
        if (k == -EAGAIN) {
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            return wait_io(r, 0);
        }
        if (k > 0 && vm_copy_out(CR3(), buf, sb, (uint64_t)k))
            return -EFAULT;
        return k;
    }
    if (f->type == F_CONSOLE) {
        struct tty *y = tty_for(cur->con, 1);
        if (!y)
            return 0;
        if (!y->in_n) {
            if (y->eof) { y->eof = 0; return 0; }
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            return wait_io(r, 0);
        }
        uint64_t k = n < (uint64_t)y->in_n ? n : (uint64_t)y->in_n;
        if (vm_copy_out(CR3(), buf, y->in, k))
            return -EFAULT;
        for (int i = (int)k; i < y->in_n; i++) y->in[i - (int)k] = y->in[i];
        y->in_n -= (int)k;
        return (int64_t)k;
    }
    if (f->type == F_PIPE_R) {
        struct pipe *p = f->pipe;
        if (!p->len) {
            if (!p->writers) return 0;
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            return wait_io(r, 0);
        }
        uint64_t k = n < p->len ? n : p->len;
        for (uint64_t i = 0; i < k; i++) {
            char c = p->buf[(p->head + i) % PIPE_BUF_SZ];
            if (vm_copy_out(CR3(), buf + i, &c, 1)) return -EFAULT;
        }
        p->head = (p->head + (uint32_t)k) % PIPE_BUF_SZ;
        p->len -= (uint32_t)k;
        wake_io();
        return (int64_t)k;
    }
    if (f->type == F_DIR)
        return -EISDIR;
    if (f->type != F_FILE)
        return -EINVAL;
    uint32_t size = 0;
    const char *d;
    if (f->writing) { d = f->wbuf; size = f->wlen; }
    else d = files_read(f->path, &size);
    if (!d || f->off >= size)
        return 0;
    uint64_t k = size - f->off;
    if (k > n) k = n;
    if (vm_copy_out(CR3(), buf, d + f->off, k))
        return -EFAULT;
    f->off += (uint32_t)k;
    return (int64_t)k;
}

static int64_t do_write(int64_t fd, uint64_t buf, uint64_t n, struct regs *r)
{
    struct ofile *f = fdp(fd);
    if (!f)
        return -EBADF;
    static char chunk[1024];
    if (f->type == F_NULL || f->type == F_ZERO || f->type == F_RANDOM)
        return (int64_t)n;                // swallowed
    if (f->type == F_EVENTFD) {           // add to the counter, wake waiters
        uint64_t v;
        if (n < 8) return -EINVAL;
        if (vm_copy_in(CR3(), &v, buf, 8)) return -EFAULT;
        f->count += v;
        wake_io();
        return 8;
    }
    if (f->type == F_SOCKET) {
        static uint8_t sb[8192];
        uint64_t want = n > sizeof sb ? sizeof sb : n;
        if (vm_copy_in(CR3(), sb, buf, want))
            return -EFAULT;
        int k = sock_send(f->sk, sb, (uint32_t)want);
        if (k == 0 && want) {            // no room yet (or still connecting)
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            return wait_io(r, 0);
        }
        return k;
    }
    if (f->type == F_CONSOLE) {
        uint64_t done = 0;
        while (done < n) {
            uint64_t k = n - done > sizeof chunk ? sizeof chunk : n - done;
            if (vm_copy_in(CR3(), chunk, buf + done, k))
                return done ? (int64_t)done : -EFAULT;
            proc_out(cur, chunk, k);
            done += k;
        }
        return (int64_t)n;
    }
    if (f->type == F_PIPE_W) {
        struct pipe *p = f->pipe;
        if (!p->readers)
            return -EPIPE;
        if (p->len == PIPE_BUF_SZ) {
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            return wait_io(r, 0);
        }
        uint64_t room = PIPE_BUF_SZ - p->len, k = n < room ? n : room;
        for (uint64_t i = 0; i < k; i++) {
            char c;
            if (vm_copy_in(CR3(), &c, buf + i, 1)) return -EFAULT;
            p->buf[(p->head + p->len + i) % PIPE_BUF_SZ] = c;
        }
        p->len += (uint32_t)k;
        wake_io();
        return (int64_t)k;
    }
    if (f->type != F_FILE || !f->writing)
        return -EBADF;
    uint32_t at = (f->flags & O_APPEND) ? f->wlen : f->off;
    if ((uint64_t)at + n > 16 * 1024 * 1024)
        return -ENOMEM;
    uint32_t need = at + (uint32_t)n;
    if (need > f->wcap) {
        uint32_t cap = f->wcap ? f->wcap : 1024;
        while (cap < need) cap *= 2;
        char *nb = kmalloc(cap);
        if (!nb)
            return -ENOMEM;
        for (uint32_t i = 0; i < f->wlen; i++) nb[i] = f->wbuf[i];
        if (f->wbuf) kfree(f->wbuf);
        f->wbuf = nb;
        f->wcap = cap;
    }
    for (uint32_t i = f->wlen; i < at; i++) f->wbuf[i] = 0;
    if (vm_copy_in(CR3(), f->wbuf + at, buf, n))
        return -EFAULT;
    if (need > f->wlen) f->wlen = need;
    f->off = need;
    return (int64_t)n;
}

static int64_t do_open(const char *path, int64_t flags)
{
    int is_dir = files_is_dir(path);
    uint32_t size = 0;
    const char *d = files_read(path, &size);
    int acc = (int)(flags & O_ACCMODE);
    if (path[0] == '/' && path[1] == 'd' && path[2] == 'e' && path[3] == 'v' &&
        path[4] == '/') {                // /dev/tty, /dev/null, /dev/urandom...
        const char *dv = path + 5;
        enum ftype t = F_CONSOLE;
        if (dv[0] == 'n' && dv[1] == 'u') t = F_NULL;            // null
        else if (dv[0] == 'z') t = F_ZERO;                       // zero
        else if (dv[0] == 'r' || dv[0] == 'u') t = F_RANDOM;     // (u)random
        struct ofile *f = ofile_new(t);
        if (!f) return -ENOMEM;
        f->flags = (int)flags;
        int fd = fd_install(f, 0);
        if (fd < 0) ofile_put(f);
        return fd;
    }
    if ((flags & O_DIRECTORY) && !is_dir)
        return d ? -ENOTDIR : -ENOENT;
    if (!d && !is_dir && !(flags & O_CREAT))
        return -ENOENT;
    if (is_dir && acc != 0)
        return -EISDIR;
    struct ofile *f = ofile_new(is_dir ? F_DIR : F_FILE);
    if (!f)
        return -ENOMEM;
    f->flags = (int)flags;
    cpy(f->path, path, PATH_MAX);
    if (acc != 0) {
        f->writing = 1;
        if (d && !(flags & O_TRUNC) && size) {
            f->wcap = size + 1024;
            f->wbuf = kmalloc(f->wcap);
            if (!f->wbuf) { ofile_put(f); return -ENOMEM; }
            for (uint32_t i = 0; i < size; i++) f->wbuf[i] = d[i];
            f->wlen = size;
        }
        if (!d)
            ramfs_write(path, "", 0);
    }
    int fd = fd_install(f, 0);
    if (fd < 0)
        ofile_put(f);
    return fd;
}

static int64_t do_close(int64_t fd)
{
    struct ofile *f = fdp(fd);
    if (!f)
        return -EBADF;
    cur->files->fd[fd] = 0;
    ofile_put(f);
    return 0;
}

static int64_t do_dup(int64_t old, int64_t want, int exact)
{
    struct ofile *f = fdp(old);
    if (!f)
        return -EBADF;
    if (exact) {
        if (want < 0 || want >= PROC_FDS) return -EBADF;
        if (want == old) return want;
        if (cur->files->fd[want]) ofile_put(cur->files->fd[want]);
        cur->files->fd[want] = f;
        f->refs++;
        return want;
    }
    int fd = fd_install(f, (int)want);
    if (fd >= 0) f->refs++;
    return fd;
}

static int64_t do_pipe(uint64_t ufds, int64_t flags)
{
    struct pipe *p = kmalloc(sizeof *p);
    struct ofile *r = ofile_new(F_PIPE_R), *w = ofile_new(F_PIPE_W);
    if (!p || !r || !w) {
        if (p) kfree(p);
        if (r) kfree(r);
        if (w) kfree(w);
        return -ENOMEM;
    }
    p->head = p->len = 0;
    p->readers = p->writers = 1;
    r->pipe = w->pipe = p;
    r->flags = w->flags = (int)(flags & O_NONBLOCK);
    int a = fd_install(r, 0);
    int b = a >= 0 ? fd_install(w, 0) : -EMFILE;
    if (a < 0 || b < 0) {
        if (a >= 0) cur->files->fd[a] = 0;
        ofile_put(r);
        ofile_put(w);
        return -EMFILE;
    }
    int32_t fds[2] = { a, b };
    return vm_copy_out(CR3(), ufds, fds, 8) ? -EFAULT : 0;
}

static int64_t unix_of(uint32_t t);
static uint32_t stat_stamp;          // ramfs date for the next fill_stat (0 = none)

// struct stat, x86-64 Linux layout (144 bytes)
static int64_t fill_stat(uint64_t ubuf, uint32_t mode, uint64_t size, uint32_t ino)
{
    uint8_t st[144];
    for (int i = 0; i < 144; i++) st[i] = 0;
    uint64_t nlink = 1, blksize = 4096, blocks = (size + 511) / 512;
    uint64_t dev = 1, inode = ino;
    for (int i = 0; i < 8; i++) {
        st[i] = (uint8_t)(dev >> (8 * i));
        st[8 + i] = (uint8_t)(inode >> (8 * i));
        st[16 + i] = (uint8_t)(nlink >> (8 * i));
        st[48 + i] = (uint8_t)(size >> (8 * i));
        st[56 + i] = (uint8_t)(blksize >> (8 * i));
        st[64 + i] = (uint8_t)(blocks >> (8 * i));
    }
    for (int i = 0; i < 4; i++)
        st[24 + i] = (uint8_t)(mode >> (8 * i));
    if (stat_stamp) {                // atime, mtime, ctime
        uint64_t sec = (uint64_t)unix_of(stat_stamp);
        for (int i = 0; i < 8; i++)
            st[72 + i] = st[88 + i] = st[104 + i] = (uint8_t)(sec >> (8 * i));
        stat_stamp = 0;
    }
    return vm_copy_out(CR3(), ubuf, st, 144) ? -EFAULT : 0;
}

static uint32_t path_ino(const char *p)
{
    uint32_t h = 2166136261u;
    for (int i = 0; p[i]; i++) h = (h ^ (uint8_t)p[i]) * 16777619u;
    return h | 1;
}

static int64_t stat_path(const char *path, uint64_t ubuf)
{
    uint32_t size = 0, rs = 0, mt = 0;
    int isdir = 0;
    ramfs_stat(path, &rs, &isdir, &mt);
    stat_stamp = mt;                 // 0 when it isn't in ramfs
    const char *d = files_read(path, &size);
    if (d) {
        int exe = size >= 4 && d[0] == 0x7F && d[1] == 'E';
        return fill_stat(ubuf, exe ? 0100755 : 0100644, size, path_ino(path));
    }
    if (files_is_dir(path))
        return fill_stat(ubuf, 0040755, 0, path_ino(path));
    if (path[0] == '/' && path[1] == 'd' && path[2] == 'e' && path[3] == 'v')
        return fill_stat(ubuf, 0020620, 0, path_ino(path));
    return -ENOENT;
}

static int64_t do_fstat(int64_t fd, uint64_t ubuf)
{
    struct ofile *f = fdp(fd);
    if (!f)
        return -EBADF;
    if (f->type == F_CONSOLE || f->type == F_NULL || f->type == F_ZERO ||
        f->type == F_RANDOM)
        return fill_stat(ubuf, 0020666, 0, (uint32_t)fd + 1);
    if (f->type == F_PIPE_R || f->type == F_PIPE_W || f->type == F_EPOLL)
        return fill_stat(ubuf, 0010600, 0, (uint32_t)(uint64_t)f);
    if (f->writing)
        return fill_stat(ubuf, 0100644, f->wlen, path_ino(f->path));
    return stat_path(f->path, ubuf);
}

static int64_t do_getdents(int64_t fd, uint64_t ubuf, uint64_t n)
{
    struct ofile *f = fdp(fd);
    if (!f)
        return -EBADF;
    if (f->type != F_DIR)
        return -ENOTDIR;
    static struct fileinfo fi[256];
    int cnt = files_list_dir(f->path, fi, 256);
    static uint8_t out[8192];
    uint64_t used = 0;
    while ((int)f->dir_pos < cnt + 2) {
        const char *nm;
        int dir;
        int i = (int)f->dir_pos;
        if (i == 0) { nm = "."; dir = 1; }
        else if (i == 1) { nm = ".."; dir = 1; }
        else { nm = fi[i - 2].name; dir = fi[i - 2].is_dir; }
        int nl = slen(nm);
        uint64_t rec = (19 + (uint64_t)nl + 1 + 7) & ~7ull;
        if (used + rec > n || used + rec > sizeof out)
            break;
        uint8_t *e = out + used;
        for (uint64_t k = 0; k < rec; k++) e[k] = 0;
        uint64_t ino = (uint64_t)i + 2, off = (uint64_t)i + 1;
        for (int k = 0; k < 8; k++) {
            e[k] = (uint8_t)(ino >> (8 * k));
            e[8 + k] = (uint8_t)(off >> (8 * k));
        }
        e[16] = (uint8_t)rec;
        e[17] = (uint8_t)(rec >> 8);
        e[18] = dir ? 4 : 8;
        for (int k = 0; k < nl; k++) e[19 + k] = (uint8_t)nm[k];
        used += rec;
        f->dir_pos++;
    }
    if (!used && (int)f->dir_pos < cnt + 2)
        return -EINVAL;
    return vm_copy_out(CR3(), ubuf, out, used) ? -EFAULT : (int64_t)used;
}

// --- epoll -------------------------------------------------------------------------------

static int64_t do_epoll_ctl(int64_t epfd, int64_t op, int64_t fd, uint64_t uev)
{
    struct ofile *e = fdp(epfd);
    if (!e || e->type != F_EPOLL)
        return -EBADF;
    struct epoll *ep = e->ep;
    uint8_t ev[12] = { 0 };
    if (op != 2 && vm_copy_in(CR3(), ev, uev, 12))
        return -EFAULT;
    uint32_t events = (uint32_t)ev[0] | ((uint32_t)ev[1] << 8) |
                      ((uint32_t)ev[2] << 16) | ((uint32_t)ev[3] << 24);
    uint64_t data = 0;
    for (int i = 0; i < 8; i++) data |= (uint64_t)ev[4 + i] << (8 * i);
    int at = -1;
    for (int i = 0; i < ep->n; i++)
        if (ep->it[i].fd == (int)fd) at = i;
    if (op == 1) {                       // ADD
        if (at >= 0) return -EEXIST;
        if (ep->n >= EPOLL_MAX) return -ENOMEM;
        at = ep->n++;
    } else if (at < 0)
        return -ENOENT;
    if (op == 2) {                       // DEL
        ep->it[at] = ep->it[--ep->n];
        return 0;
    }
    ep->it[at].fd = (int)fd;
    ep->it[at].events = events;
    ep->it[at].data = data;
    return 0;
}

static int64_t do_epoll_wait(struct regs *r, int64_t epfd, uint64_t uevs,
                             int64_t max, int64_t timeout)
{
    struct ofile *e = fdp(epfd);
    if (!e || e->type != F_EPOLL)
        return -EBADF;
    struct epoll *ep = e->ep;
    int got = 0;
    for (int i = 0; i < ep->n && got < max; i++) {
        struct ofile *f = fdp(ep->it[i].fd);
        uint32_t want = ep->it[i].events, have = 0;
        if (!f) continue;
        if ((want & EPOLLIN) && readable(f)) have |= EPOLLIN;
        if ((want & EPOLLOUT) && writable(f)) have |= EPOLLOUT;
        if (f->type == F_PIPE_R && !f->pipe->writers) have |= EPOLLHUP;
        if (f->type == F_SOCKET && sock_error(f->sk, 0))
            have |= 0x8 | EPOLLHUP;                               // EPOLLERR
        if (!have) continue;
        uint8_t ev[12];
        for (int k = 0; k < 4; k++) ev[k] = (uint8_t)(have >> (8 * k));
        for (int k = 0; k < 8; k++) ev[4 + k] = (uint8_t)(ep->it[i].data >> (8 * k));
        if (vm_copy_out(CR3(), uevs + (uint64_t)got * 12, ev, 12)) return -EFAULT;
        got++;
    }
    if (got || timeout == 0 || deadline_passed()) {
        cur->deadline = 0;
        return got;
    }
    uint64_t dl = cur->deadline ? cur->deadline :
                  timeout > 0 ? timer_uptime_ms() + (uint64_t)timeout : 0;
    return wait_io(r, dl);
}

// --- memory -------------------------------------------------------------------------------

static int64_t do_brk(uint64_t addr)
{
    struct mm *m = cur->mm;
    if (!addr || addr < m->brk_start)
        return (int64_t)m->brk;
    if (addr > m->brk_start + 1024ull * 1024 * 1024)
        return (int64_t)m->brk;
    uint64_t old_top = (m->brk + 4095) & ~4095ull;
    uint64_t new_top = (addr + 4095) & ~4095ull;
    if (new_top > old_top) {
        if (vma_set(m, old_top, new_top, PROT_R | PROT_W))
            return (int64_t)m->brk;
    } else if (new_top < old_top)
        vma_unmap(m, new_top, old_top);
    m->brk = addr;
    return (int64_t)addr;
}

static int64_t do_mmap(uint64_t addr, uint64_t len, int64_t prot, int64_t flags,
                       int64_t fd, uint64_t off)
{
    struct mm *m = cur->mm;
    if (!len)
        return -EINVAL;
    len = (len + 4095) & ~4095ull;
    uint64_t at = addr & ~4095ull;
    int fixed = (flags & 0x10) != 0;
    if (!fixed) {
        // honour a hint when that space is free (Go asks for 0xc000000000)
        int free_hint = at >= VM_USER_LO && at + len <= MMAP_TOP && at;
        for (int i = 0; free_hint && i < m->nv; i++)
            if (m->v[i].start < at + len && m->v[i].end > at)
                free_hint = 0;
        if (!free_hint) {
            if (m->mmap_top - len < m->brk + 256ull * 1024 * 1024)
                return -ENOMEM;
            m->mmap_top -= len;
            at = m->mmap_top;
        }
    } else
        vm_free(m->cr3, at, len);        // MAP_FIXED replaces what was there
    if (vma_set(m, at, at + len, (int)(prot & 7)))
        return -ENOMEM;
    if (!(flags & 0x20) && fd >= 0) {    // a file: copy it in (private)
        struct ofile *f = fdp(fd);
        if (!f || f->type != F_FILE)
            return -EBADF;
        uint32_t size = 0;
        const char *d = files_read(f->path, &size);
        if (d && off < size) {
            uint64_t k = size - off;
            if (k > len) k = len;
            if (vm_alloc(m->cr3, at, len) || vm_copy_out(m->cr3, at, d + off, k))
                return -ENOMEM;
        }
    }
    return (int64_t)at;
}

// --- time -----------------------------------------------------------------------------------

static int64_t days_from_civil(int64_t y, int64_t m, int64_t d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static int64_t unix_of(uint32_t t)
{
    int64_t days = days_from_civil(2000 + RTC_YEAR(t), RTC_MON(t), RTC_DAY(t));
    return days * 86400 + RTC_HOUR(t) * 3600 + RTC_MIN(t) * 60 + (int64_t)(t & 63);
}

static int64_t unix_now(void) { return unix_of(rtc_stamp()); }

static int64_t put_time(uint64_t uts, int64_t sec, int64_t nsec)
{
    int64_t ts[2] = { sec, nsec };
    return vm_copy_out(CR3(), uts, ts, 16) ? -EFAULT : 0;
}

static int64_t zero_out(uint64_t ua, uint64_t n)
{
    uint8_t z[256];
    for (int i = 0; i < 256; i++) z[i] = 0;
    while (n) {
        uint64_t k = n > 256 ? 256 : n;
        if (vm_copy_out(CR3(), ua, z, k)) return -EFAULT;
        ua += k;
        n -= k;
    }
    return 0;
}

// --- sockets ----------------------------------------------------------------------------------

#define AF_INET 2
#define EOPNOTSUPP 95
#define EISCONN 106
#define EALREADY 114
#define EINPROGRESS 115

#define A1 ((int64_t)r->rdi)
#define A2 ((int64_t)r->rsi)
#define A3 ((int64_t)r->rdx)
#define A4 ((int64_t)r->r10)
#define A5 ((int64_t)r->r8)
#define A6 ((int64_t)r->r9)

// Linux programs find their DNS server here; VXOS writes it from DHCP
static void write_resolv_conf(void)
{
    uint32_t dns = net_dns_server();
    if (!dns)
        dns = IP(10, 0, 2, 3);
    char line[48] = "nameserver ";
    int k = slen(line);
    net_ip_str(dns, line + k);
    k = slen(line);
    line[k++] = '\n';
    line[k] = 0;
    uint32_t n = 0;
    const char *old = files_read("/etc/resolv.conf", &n);
    int same = old && n == (uint32_t)k;
    for (int i = 0; same && i < k; i++)
        if (old[i] != line[i]) same = 0;
    if (!same) {
        ramfs_mkdir("/etc");
        ramfs_write("/etc/resolv.conf", line, (uint32_t)k);
    }
}

static int64_t put_addr(uint64_t uaddr, uint64_t ulen, uint32_t ip, uint16_t port)
{
    if (!uaddr)
        return 0;
    uint8_t sa[16] = { AF_INET, 0, (uint8_t)(port >> 8), (uint8_t)port,
                       (uint8_t)(ip >> 24), (uint8_t)(ip >> 16),
                       (uint8_t)(ip >> 8), (uint8_t)ip };
    uint32_t len = 16;
    if (ulen) {
        uint32_t have = 0;
        if (vm_copy_in(CR3(), &have, ulen, 4)) return -EFAULT;
        if (have < len) len = have;
        uint32_t full = 16;
        vm_copy_out(CR3(), ulen, &full, 4);
    }
    return vm_copy_out(CR3(), uaddr, sa, len) ? -EFAULT : 0;
}

static int64_t get_addr(uint64_t uaddr, uint64_t len, uint32_t *ip, uint16_t *port)
{
    uint8_t sa[16];
    if (len < 8 || vm_copy_in(CR3(), sa, uaddr, 8))
        return -EFAULT;
    if ((sa[0] | (sa[1] << 8)) != AF_INET)
        return -EAFNOSUPPORT;
    *port = (uint16_t)((sa[2] << 8) | sa[3]);
    *ip = ((uint32_t)sa[4] << 24) | ((uint32_t)sa[5] << 16) |
          ((uint32_t)sa[6] << 8) | sa[7];
    return 0;
}

static int64_t sys_socket(struct regs *r, uint64_t nr)
{
    if (nr == 41) {                                  // socket
        if (A1 != AF_INET)
            return -EAFNOSUPPORT;        // (IPv6 / unix: programs fall back)
        int type = (int)(A2 & 15);
        if (type != 1 && type != 2)
            return -EINVAL;
        // the network comes up on first use. DHCP waits on timer ticks,
        // and system calls run with interrupts off: let them in meanwhile
        // (an interrupt in kernel mode never switches programs)
        __asm__ volatile ("sti");
        http_ensure_net();
        __asm__ volatile ("cli");
        write_resolv_conf();
        struct sock *s = sock_new(type == 1 ? SK_TCP : SK_UDP);
        if (!s) return -ENOMEM;
        struct ofile *f = ofile_new(F_SOCKET);
        if (!f) { sock_close(s); return -ENOMEM; }
        f->sk = s;
        f->flags = (int)(A2 & O_NONBLOCK);
        int fd = fd_install(f, 0);
        if (fd < 0) ofile_put(f);
        return fd;
    }
    if (nr == 53) return -EOPNOTSUPP;                // socketpair
    struct ofile *f = fdp(A1);
    if (!f) return -EBADF;
    if (f->type != F_SOCKET) return -ENOTSOCK;
    struct sock *s = f->sk;
    uint32_t ip, lip;
    uint16_t port, lport;
    switch (nr) {
    case 42: {                                       // connect
        int st = sock_state(s);
        sock_names(s, &lip, &lport, &ip, &port);
        if (port) {                                  // already started
            if (st < 0) return st;
            if (st == 1) return f->flags & O_NONBLOCK ? -EISCONN : 0;
            if (f->flags & O_NONBLOCK) return -EALREADY;
            return wait_io(r, 0);
        }
        int64_t e = get_addr((uint64_t)A2, (uint64_t)A3, &ip, &port);
        if (e) return e;
        int rc = sock_connect(s, ip, port);
        if (rc) return rc;
        if (sock_state(s) == 1) return 0;            // UDP: done
        if (f->flags & O_NONBLOCK) return -EINPROGRESS;
        return wait_io(r, 0);
    }
    case 43: case 288: case 50: return -EOPNOTSUPP;  // accept, listen
    case 49: {                                       // bind
        int64_t e = get_addr((uint64_t)A2, (uint64_t)A3, &ip, &port);
        if (e) return e;
        return sock_bind(s, port);
    }
    case 48: sock_shutdown(s); return 0;
    case 51: case 52:                                // getsockname / getpeername
        sock_names(s, &lip, &lport, &ip, &port);
        return nr == 51 ? put_addr((uint64_t)A2, (uint64_t)A3, lip, lport)
                        : put_addr((uint64_t)A2, (uint64_t)A3, ip, port);
    case 54: return 0;                               // setsockopt
    case 55: {                                       // getsockopt
        int32_t v = 0;
        if (A2 == 1 && A3 == 4) v = -sock_error(s, 1);   // SO_ERROR
        else if (A2 == 1 && A3 == 3) v = 1;              // SO_TYPE
        else if (A2 == 1 && (A3 == 7 || A3 == 8)) v = 65536;   // buffers
        if (vm_copy_out(CR3(), (uint64_t)A4, &v, 4)) return -EFAULT;
        uint32_t four = 4;
        if (A5) vm_copy_out(CR3(), (uint64_t)A5, &four, 4);
        return 0;
    }
    case 44: {                                       // sendto
        static uint8_t sb[8192];
        uint64_t n = (uint64_t)A3 > sizeof sb ? sizeof sb : (uint64_t)A3;
        if (vm_copy_in(CR3(), sb, (uint64_t)A2, n)) return -EFAULT;
        if (A5) {
            int64_t e = get_addr((uint64_t)A5, (uint64_t)A6, &ip, &port);
            if (e) return e;
            return sock_sendto(s, sb, (uint32_t)n, ip, port);
        }
        int k = sock_send(s, sb, (uint32_t)n);
        if (k == 0 && n) {
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            return wait_io(r, 0);
        }
        return k;
    }
    case 45: {                                       // recvfrom
        static uint8_t sb[8192];
        uint64_t n = (uint64_t)A3 > sizeof sb ? sizeof sb : (uint64_t)A3;
        int k = sock_recvfrom(s, sb, (uint32_t)n, &ip, &port);
        if (k == -EAGAIN) {
            if ((f->flags & O_NONBLOCK) || (A4 & 0x40)) return -EAGAIN;  // MSG_DONTWAIT
            return wait_io(r, 0);
        }
        if (k < 0) return k;
        if (vm_copy_out(CR3(), (uint64_t)A2, sb, (uint64_t)k)) return -EFAULT;
        put_addr((uint64_t)A5, (uint64_t)A6, ip, port);
        return k;
    }
    case 46: case 47: {                              // sendmsg / recvmsg
        uint64_t mh[7];                  // name, namelen, iov, iovlen, ...
        if (vm_copy_in(CR3(), mh, (uint64_t)A2, 56)) return -EFAULT;
        uint64_t iov[2];
        if (!mh[3] || vm_copy_in(CR3(), iov, mh[2], 16)) return -EINVAL;
        static uint8_t sb[8192];
        uint64_t n = iov[1] > sizeof sb ? sizeof sb : iov[1];
        if (nr == 46) {
            if (vm_copy_in(CR3(), sb, iov[0], n)) return -EFAULT;
            if (mh[0]) {
                int64_t e = get_addr(mh[0], mh[1] & 0xFFFFFFFF, &ip, &port);
                if (e) return e;
                return sock_sendto(s, sb, (uint32_t)n, ip, port);
            }
            int k = sock_send(s, sb, (uint32_t)n);
            if (k == 0 && n) {
                if (f->flags & O_NONBLOCK) return -EAGAIN;
                return wait_io(r, 0);
            }
            return k;
        }
        int k = sock_recvfrom(s, sb, (uint32_t)n, &ip, &port);
        if (k == -EAGAIN) {
            if ((f->flags & O_NONBLOCK) || (A3 & 0x40)) return -EAGAIN;
            return wait_io(r, 0);
        }
        if (k < 0) return k;
        if (vm_copy_out(CR3(), iov[0], sb, (uint64_t)k)) return -EFAULT;
        if (mh[0]) {
            uint8_t sa[16] = { AF_INET, 0, (uint8_t)(port >> 8), (uint8_t)port,
                               (uint8_t)(ip >> 24), (uint8_t)(ip >> 16),
                               (uint8_t)(ip >> 8), (uint8_t)ip };
            vm_copy_out(CR3(), mh[0], sa, 16);
            uint32_t sixteen = 16;
            vm_copy_out(CR3(), (uint64_t)A2 + 8, &sixteen, 4);
        }
        return k;
    }
    }
    return -EINVAL;
}

// --- the table ------------------------------------------------------------------------------

#define A1 ((int64_t)r->rdi)
#define A2 ((int64_t)r->rsi)
#define A3 ((int64_t)r->rdx)
#define A4 ((int64_t)r->r10)
#define A5 ((int64_t)r->r8)
#define A6 ((int64_t)r->r9)

static int64_t sys(struct regs *r, uint64_t nr)
{
    char path[PATH_MAX];
    switch (nr) {
    case 0:  return do_read(A1, (uint64_t)A2, (uint64_t)A3, r);
    case 1:  return do_write(A1, (uint64_t)A2, (uint64_t)A3, r);
    case 2:
        if (user_path((uint64_t)A1, path)) return -EFAULT;
        return do_open(path, A2);
    case 257:
        if (user_path((uint64_t)A2, path)) return -EFAULT;
        return do_open(path, A3);
    case 3:  return do_close(A1);
    case 4: case 6:
        if (user_path((uint64_t)A1, path)) return -EFAULT;
        return stat_path(path, (uint64_t)A2);
    case 5:  return do_fstat(A1, (uint64_t)A2);
    case 262:                                        // newfstatat
        if (A4 & 0x1000) {
            char c = 0;
            vm_copy_in(CR3(), &c, (uint64_t)A2, 1);
            if (!c) return do_fstat(A1, (uint64_t)A3);
        }
        if (user_path((uint64_t)A2, path)) return -EFAULT;
        return stat_path(path, (uint64_t)A3);
    case 8: {                                        // lseek
        struct ofile *f = fdp(A1);
        if (!f) return -EBADF;
        if (f->type != F_FILE && f->type != F_DIR) return -ESPIPE;
        uint32_t size = 0;
        if (f->writing) size = f->wlen; else files_read(f->path, &size);
        int64_t to = A3 == 0 ? A2 : A3 == 1 ? (int64_t)f->off + A2 : (int64_t)size + A2;
        if (to < 0) return -EINVAL;
        f->off = (uint32_t)to;
        if (f->type == F_DIR && to == 0) f->dir_pos = 0;
        return to;
    }
    case 191: case 192: case 193:                     // getxattr: none here
        return -61;                                  // ENODATA
    case 194: case 195: case 196:                    // listxattr: empty list
        return 0;
    case 9:  return do_mmap((uint64_t)A1, (uint64_t)A2, A3, A4, A5, (uint64_t)A6);
    case 10:                                         // mprotect
        if (vma_set(cur->mm, (uint64_t)A1 & ~4095ull,
                    ((uint64_t)A1 + (uint64_t)A2 + 4095) & ~4095ull, (int)(A3 & 7)))
            return -ENOMEM;
        return 0;
    case 11:                                         // munmap
        vma_unmap(cur->mm, (uint64_t)A1 & ~4095ull,
                  ((uint64_t)A1 + (uint64_t)A2 + 4095) & ~4095ull);
        return 0;
    case 12: return do_brk((uint64_t)A1);
    case 13:                                         // rt_sigaction
        if (A3) zero_out((uint64_t)A3, 32);
        return 0;
    case 14:                                         // rt_sigprocmask
        if (A3) zero_out((uint64_t)A3, 8);
        return 0;
    case 131:                                        // sigaltstack
        if (A2) zero_out((uint64_t)A2, 24);
        return 0;
    case 15: return 0;                               // rt_sigreturn (never delivered)
    case 16:                                         // ioctl
        if (fdp(A1) && fdp(A1)->type == F_CONSOLE) {
            if (A2 == 0x5413) {                      // TIOCGWINSZ
                uint16_t ws[4] = { 30, 100, 0, 0 };
                if (cur->con) {
                    ws[0] = term_visible_rows(cur->con);
                    ws[1] = term_cols(cur->con);
                }
                return vm_copy_out(CR3(), (uint64_t)A3, ws, 8) ? -EFAULT : 0;
            }
            struct tty *y = tty_for(cur->con, 1);
            if (A2 == 0x5401)                                      // TCGETS
                return !y || vm_copy_out(CR3(), (uint64_t)A3, y->termios, 36)
                       ? -EFAULT : 0;
            if (A2 >= 0x5402 && A2 <= 0x5404) {                    // TCSETS(W/F)
                if (!y || vm_copy_in(CR3(), y->termios, (uint64_t)A3, 36))
                    return -EFAULT;
                return 0;
            }
            if (A2 == 0x540F) {                                    // TIOCGPGRP
                int32_t pg = cur->tgid;              // you own this terminal
                return vm_copy_out(CR3(), (uint64_t)A3, &pg, 4) ? -EFAULT : 0;
            }
            if (A2 == 0x5410) return 0;                            // TIOCSPGRP
            return 0;
        }
        return fdp(A1) ? -ENOTTY : -EBADF;
    case 17: {                                       // pread64
        struct ofile *f = fdp(A1);
        if (!f || f->type != F_FILE) return -EBADF;
        uint32_t save = f->off;
        f->off = (uint32_t)A4;
        int64_t k = do_read(A1, (uint64_t)A2, (uint64_t)A3, r);
        f->off = save;
        return k;
    }
    case 19: case 20: {                              // readv, writev
        int64_t total = 0;
        for (int64_t i = 0; i < A3 && i < 1024; i++) {
            uint64_t iov[2];
            if (vm_copy_in(CR3(), iov, (uint64_t)A2 + (uint64_t)i * 16, 16))
                return -EFAULT;
            if (!iov[1]) continue;
            int64_t k = nr == 20 ? do_write(A1, iov[0], iov[1], r)
                                 : do_read(A1, iov[0], iov[1], r);
            if (k < 0) return total ? total : k;
            total += k;
            if ((uint64_t)k < iov[1]) break;
        }
        return total;
    }
    case 21: case 269:                               // access, faccessat
        if (user_path((uint64_t)(nr == 21 ? A1 : A2), path)) return -EFAULT;
        return files_read(path, 0) || files_is_dir(path) ? 0 : -ENOENT;
    case 22: return do_pipe((uint64_t)A1, 0);
    case 293: return do_pipe((uint64_t)A1, A2);
    case 24:                                         // sched_yield
        r->rax = 0;
        cur->why = B_NONE;
        proc_block(r, P_READY, 0);
        return 0;
    case 28: return 0;                               // madvise
    case 32: return do_dup(A1, 0, 0);
    case 33: return do_dup(A1, A2, 1);
    case 292: return do_dup(A1, A2, 1);
    case 35: case 230: {                             // nanosleep, clock_nanosleep
        int64_t ts[2];
        if (vm_copy_in(CR3(), ts, (uint64_t)(nr == 35 ? A1 : A3), 16))
            return -EFAULT;
        uint64_t ms = (uint64_t)ts[0] * 1000 + (uint64_t)ts[1] / 1000000;
        if (nr == 230 && (A2 & 1)) {             // TIMER_ABSTIME (monotonic)
            uint64_t now = timer_uptime_ms();
            ms = ms > now ? ms - now : 0;
        }
        cur->wake_ms = timer_uptime_ms() + ms;
        r->rax = 0;
        proc_block(r, P_SLEEP, 0);
        return 0;
    }
    case 39: return cur->tgid;                       // getpid
    case 186: return cur->tid;                       // gettid
    case 110: return cur->ppid ? cur->ppid : 1;      // getppid
    case 218: cur->clear_tid = (uint64_t)A1; return cur->tid;   // set_tid_address
    case 56: return task_clone(r, (uint64_t)A1, (uint64_t)A2, (uint64_t)A3,
                               (uint64_t)A4, (uint64_t)A5);      // clone
    case 57: case 58: return task_clone(r, 0, 0, 0, 0, 0);       // fork, vfork
    case 59:                                         // execve
        if (user_path((uint64_t)A1, path)) return -EFAULT;
        return task_exec(r, path, (uint64_t)A2, (uint64_t)A3);
    case 61: return task_wait(r, A1, (uint64_t)A2, A3);          // wait4
    case 60: proc_exit_task((int)A1); return 0;
    case 231: proc_exit_group((int)A1); return 0;
    case 62: case 200: case 234: {                   // kill, tkill, tgkill
        int64_t sig = nr == 234 ? A3 : A2;
        if (sig == 0 || sig == 23 || sig == 17 || sig == 28 ||
            (sig >= 19 && sig <= 22))
            return 0;                    // check / URG / CHLD / WINCH / job control
        int64_t pid = A1;
        if (nr == 62 && pid != cur->tgid && pid > 0) {
            if (proc_kill((int)pid) == 0) return 0;
            return -3;                   // ESRCH
        }
        proc_exit_group(128 + (int)sig);
        return 0;
    }
    case 63: {                                       // uname
        char u[390];
        for (int i = 0; i < 390; i++) u[i] = 0;
        cpy(u, "Linux", 65);
        cpy(u + 65, "vxos", 65);
        cpy(u + 130, "6.1.0-" OS_NAME "-" OS_VERSION, 65);
        cpy(u + 195, "#1 " KERNEL_NAME, 65);
        cpy(u + 260, "x86_64", 65);
        cpy(u + 325, "(none)", 65);
        return vm_copy_out(CR3(), (uint64_t)A1, u, 390) ? -EFAULT : 0;
    }
    case 72: {                                       // fcntl
        struct ofile *f = fdp(A1);
        if (!f) return -EBADF;
        if (A2 == 0 || A2 == 1030) return do_dup(A1, A3, 0);   // F_DUPFD(_CLOEXEC)
        if (A2 == 3) return f->flags | (f->type == F_CONSOLE ? 2 : 0);   // F_GETFL
        if (A2 == 4) { f->flags = (f->flags & ~O_NONBLOCK) | (int)(A3 & O_NONBLOCK); return 0; }
        if (A2 == 5 || A2 == 36) {                   // F_GETLK / F_OFD_GETLK
            int16_t unlck = 2;           // one program at a time: never locked
            return vm_copy_out(CR3(), (uint64_t)A3, &unlck, 2) ? -EFAULT : 0;
        }
        return 0;
    }
    case 79: {                                       // getcwd
        int n = slen(cur->cwd) + 1;
        if ((uint64_t)n > (uint64_t)A2) return -ERANGE;
        return vm_copy_out(CR3(), (uint64_t)A1, cur->cwd, (uint64_t)n) ? -EFAULT : A1;
    }
    case 80:                                         // chdir
        if (user_path((uint64_t)A1, path)) return -EFAULT;
        if (!files_is_dir(path)) return -ENOENT;
        cpy(cur->cwd, path, PATH_MAX);
        return 0;
    case 81: {                                       // fchdir
        struct ofile *f = fdp(A1);
        if (!f || f->type != F_DIR) return -ENOTDIR;
        cpy(cur->cwd, f->path, PATH_MAX);
        return 0;
    }
    case 82: case 264: case 316: {                   // rename(at/at2)
        char to[PATH_MAX];
        if (nr == 82) {
            if (user_path((uint64_t)A1, path) || user_path((uint64_t)A2, to)) return -EFAULT;
        } else if (user_path((uint64_t)A2, path) || user_path((uint64_t)A4, to))
            return -EFAULT;
        ramfs_delete_tree(to);
        if (ramfs_rename(path, to)) return -ENOENT;
        store_flush();
        return 0;
    }
    case 83: case 258:                               // mkdir(at)
        if (user_path((uint64_t)(nr == 83 ? A1 : A2), path)) return -EFAULT;
        if (ramfs_exists(path) || files_is_dir(path)) return -EEXIST;
        if (ramfs_mkdir(path) != 0) return -ENOENT;
        store_flush();
        return 0;
    case 84: case 87: case 263:                      // rmdir, unlink(at)
        if (user_path((uint64_t)(nr == 263 ? A2 : A1), path)) return -EFAULT;
        if (ramfs_delete_tree(path) != 0) return -ENOENT;
        store_flush();
        return 0;
    case 89: case 267: return -EINVAL;               // readlink(at): no links
    case 90: case 91: case 92: case 93: case 94: case 260: case 268:
        return 0;                                    // chmod/chown & co
    case 95: return 022;                             // umask
    case 96: {                                       // gettimeofday
        int64_t tv[2] = { unix_now(), (int64_t)(timer_uptime_ms() % 1000) * 1000 };
        return A1 && vm_copy_out(CR3(), (uint64_t)A1, tv, 16) ? -EFAULT : 0;
    }
    case 97: {                                       // getrlimit
        uint64_t lim[2] = { ~0ull, ~0ull };
        if (A1 == 7) { lim[0] = lim[1] = 1024; }     // RLIMIT_NOFILE
        if (A1 == 3) { lim[0] = STACK_SIZE; }
        return vm_copy_out(CR3(), (uint64_t)A2, lim, 16) ? -EFAULT : 0;
    }
    case 160: return 0;                              // setrlimit
    case 99: {                                       // sysinfo
        uint64_t si[14];
        for (int i = 0; i < 14; i++) si[i] = 0;
        si[0] = timer_uptime_ms() / 1000;
        si[4] = 256ull * 1024 * 1024;                // totalram
        si[5] = 128ull * 1024 * 1024;                // freeram
        return vm_copy_out(CR3(), (uint64_t)A1, si, 112) ? -EFAULT : 0;
    }
    case 102: case 104: case 107: case 108: return 0;   // uid/gid: root
    case 105: case 106: case 113: case 114: case 117: case 119: return 0;
    case 109: case 112: return cur->tgid;            // setpgid, setsid
    case 111: case 121: case 124: return cur->tgid;  // getpgrp, getpgid, getsid
    case 118: case 120:                              // getresuid, getresgid
        zero_out((uint64_t)A1, 4); zero_out((uint64_t)A2, 4); zero_out((uint64_t)A3, 4);
        return 0;
    case 115: return 0;                              // getgroups: none
    case 158:                                        // arch_prctl
        if (A1 == 0x1002) {
            cur->fs_base = (uint64_t)A2;
            cpu_set_fs_base(cur->fs_base);
            return 0;
        }
        if (A1 == 0x1003)
            return vm_copy_out(CR3(), (uint64_t)A2, &cur->fs_base, 8) ? -EFAULT : 0;
        return -EINVAL;
    case 7: case 23: case 270: case 271: return 1;   // poll/select: say ready
    case 202: {                                      // futex
        int op = (int)(A2 & 127);
        if (op == 0 || op == 9)
            return futex_wait(r, (uint64_t)A1, (uint32_t)A3, (uint64_t)A4);
        if (op == 1 || op == 10)
            return futex_wake((uint64_t)A1, (int)A3);
        return -ENOSYS;
    }
    case 204: {                                      // sched_getaffinity: 1 CPU
        uint64_t mask = 1;
        if (vm_copy_out(CR3(), (uint64_t)A3, &mask, 8)) return -EFAULT;
        return 8;
    }
    case 213: case 291: {                            // epoll_create(1)
        struct ofile *f = ofile_new(F_EPOLL);
        if (!f) return -ENOMEM;
        f->ep = kmalloc(sizeof *f->ep);
        if (!f->ep) { kfree(f); return -ENOMEM; }
        f->ep->n = 0;
        int fd = fd_install(f, 0);
        if (fd < 0) ofile_put(f);
        return fd;
    }
    case 233: return do_epoll_ctl(A1, A2, A3, (uint64_t)A4);
    case 232: case 281: return do_epoll_wait(r, A1, (uint64_t)A2, A3, A4);
    case 217: return do_getdents(A1, (uint64_t)A2, (uint64_t)A3);
    case 228: {                                      // clock_gettime
        uint64_t ms = timer_uptime_ms();
        if (A1 == 0 || A1 == 8)
            return put_time((uint64_t)A2, unix_now(), (int64_t)(ms % 1000) * 1000000);
        return put_time((uint64_t)A2, (int64_t)(ms / 1000), (int64_t)(ms % 1000) * 1000000);
    }
    case 229:                                        // clock_getres
        return A2 ? put_time((uint64_t)A2, 0, 1000000) : 0;
    case 273: return 0;                              // set_robust_list
    case 302:                                        // prlimit64
        if (A4) {
            uint64_t lim[2] = { ~0ull, ~0ull };
            if (A2 == 3) { lim[0] = STACK_SIZE; }
            if (A2 == 7) { lim[0] = lim[1] = 1024; }
            vm_copy_out(CR3(), (uint64_t)A4, lim, 16);
        }
        return 0;
    case 318: {                                      // getrandom
        uint8_t b[256];
        uint64_t n = (uint64_t)A2 > sizeof b ? sizeof b : (uint64_t)A2;
        rand_bytes(b, (uint32_t)n);
        return vm_copy_out(CR3(), (uint64_t)A1, b, n) ? -EFAULT : (int64_t)n;
    }
    case 334: return -ENOSYS;                        // rseq: glibc copes
    case 157: return 0;                              // prctl (names, etc.)
    case 18: {                                       // pwrite64
        struct ofile *f = fdp(A1);
        if (!f || f->type != F_FILE) return -EBADF;
        uint32_t save = f->off;
        int fl = f->flags;
        f->off = (uint32_t)A4;
        f->flags &= ~O_APPEND;
        int64_t k = do_write(A1, (uint64_t)A2, (uint64_t)A3, r);
        f->off = save;
        f->flags = fl;
        return k;
    }
    case 74: case 75: {                              // fsync, fdatasync
        struct ofile *f = fdp(A1);
        if (!f) return -EBADF;
        if (f->type == F_FILE && f->writing)
            ramfs_write(f->path, f->wbuf ? f->wbuf : "", f->wlen);
        return 0;
    }
    case 77: {                                       // ftruncate
        struct ofile *f = fdp(A1);
        if (!f || f->type != F_FILE || !f->writing) return -EBADF;
        uint64_t len = (uint64_t)A2;
        if (len > f->wcap) {
            char *nb = kmalloc((uint32_t)len + 1);
            if (!nb) return -ENOMEM;
            for (uint32_t i = 0; i < f->wlen; i++) nb[i] = f->wbuf[i];
            if (f->wbuf) kfree(f->wbuf);
            f->wbuf = nb;
            f->wcap = (uint32_t)len + 1;
        }
        for (uint64_t i = f->wlen; i < len; i++) f->wbuf[i] = 0;
        f->wlen = (uint32_t)len;
        return 0;
    }
    case 73: return 0;                               // flock
    case 280: case 235: case 132: {                  // utimensat, utimes, utime
        uint64_t up = (uint64_t)(nr == 280 ? A2 : A1);
        if (!up) return 0;                           // (an fd: fine)
        if (user_path(up, path)) return -EFAULT;
        if (files_read(path, 0) || files_is_dir(path)) return 0;
        ramfs_write(path, "", 0);                    // touch makes it
        return 0;
    }
    case 137: case 138: {                            // statfs, fstatfs
        uint64_t st[15];
        for (int i = 0; i < 15; i++) st[i] = 0;
        st[0] = 0xEF53;                              // "ext2/3/4"
        st[1] = 4096;
        st[2] = store_capacity() / 4096;
        st[3] = st[4] = (store_capacity() - store_used()) / 4096;
        st[5] = 512; st[6] = 256;
        st[8] = 96;                                  // name length
        st[9] = 4096;
        return vm_copy_out(CR3(), (uint64_t)A2, st, 120) ? -EFAULT : 0;
    }
    case 332: return -ENOSYS;                        // statx: use fstatat
    case 439: {                                      // faccessat2
        if (user_path((uint64_t)A2, path)) return -EFAULT;
        return files_read(path, 0) || files_is_dir(path) ? 0 : -ENOENT;
    }
    case 284: case 290: {                            // eventfd, eventfd2
        struct ofile *f = ofile_new(F_EVENTFD);
        if (!f) return -ENOMEM;
        f->count = (uint64_t)(uint32_t)A1;
        f->flags = nr == 290 ? (int)(A2 & O_NONBLOCK) : 0;
        f->semaphore = nr == 290 && (A2 & 1);
        int fd = fd_install(f, 0);
        if (fd < 0) ofile_put(f);
        return fd;
    }
    case 40: {                                       // sendfile(out, in, off, n)
        struct ofile *in = fdp(A2);
        if (!in || in->type != F_FILE) return -EINVAL;
        uint32_t size = 0;
        const char *d = in->writing ? in->wbuf : files_read(in->path, &size);
        if (in->writing) size = in->wlen;
        uint64_t off = in->off;
        if (A3 && vm_copy_in(CR3(), &off, (uint64_t)A3, 8)) return -EFAULT;
        if (!d || off >= size) return 0;
        uint64_t k = size - off;
        if (k > (uint64_t)A4) k = (uint64_t)A4;
        // borrow the program's own stack page? no: go through a kernel bounce
        static char bounce[4096];
        uint64_t done = 0;
        while (done < k) {
            uint64_t c = k - done > sizeof bounce ? sizeof bounce : k - done;
            for (uint64_t i = 0; i < c; i++) bounce[i] = d[off + done + i];
            struct ofile *out = fdp(A1);
            if (!out) return -EBADF;
            if (out->type == F_CONSOLE) proc_out(cur, bounce, c);
            else return done ? (int64_t)done : -EINVAL;
            done += c;
        }
        if (A3) { off += done; vm_copy_out(CR3(), (uint64_t)A3, &off, 8); }
        else in->off = (uint32_t)(off + done);
        return (int64_t)done;
    }
    case 201: {                                      // time
        int64_t t = unix_now();
        if (A1 && vm_copy_out(CR3(), (uint64_t)A1, &t, 8)) return -EFAULT;
        return t;
    }
    case 41: case 42: case 43: case 44: case 45: case 46: case 47: case 48:
    case 49: case 50: case 51: case 52: case 53: case 54: case 55: case 288:
        return sys_socket(r, nr);
    }
    return NOT_MINE;
}

// strace: every system call + its result, to the serial port only
static int trace_on;
void sys_trace(int on) { trace_on = on; }

static void trace_num(char *b, int *k, uint64_t v, int hex)
{
    char d[24];
    int dn = 0;
    do { d[dn++] = "0123456789abcdef"[v % (hex ? 16 : 10)]; v /= hex ? 16 : 10; } while (v);
    while (dn) b[(*k)++] = d[--dn];
}

static void trace(uint64_t nr, struct regs *r, int64_t v, int entering)
{
    char b[120];
    int k = 0;
    b[k++] = '[';
    trace_num(b, &k, (uint64_t)cur->tid, 0);
    b[k++] = ']';
    b[k++] = ' ';
    trace_num(b, &k, nr, 0);
    b[k++] = '(';
    trace_num(b, &k, r->rdi, 1);
    b[k++] = ',';
    trace_num(b, &k, r->rsi, 1);
    b[k++] = ',';
    trace_num(b, &k, r->rdx, 1);
    b[k++] = ')';
    if (entering) {
        const char *s = " ...";
        for (int i = 0; s[i]; i++) b[k++] = s[i];
    } else {
        b[k++] = ' '; b[k++] = '='; b[k++] = ' ';
        if (v < 0) { b[k++] = '-'; trace_num(b, &k, (uint64_t)-v, 0); }
        else trace_num(b, &k, (uint64_t)v, 1);
    }
    b[k++] = '\n';
    b[k] = 0;
    serial_puts(b);
}

void syscall_dispatch(struct regs *r)
{
    if (trace_on && cur)                 // (a call that blocks shows "..." only)
        trace(r->rax, r, 0, 1);
    if (!cur) {
        r->rax = (uint64_t)-ENOSYS;
        return;
    }
    uint64_t nr = r->rax;
    int64_t v = sys(r, nr);
    if (v == NOT_MINE) {
        v = -ENOSYS;
        if (cur->said_nosys < 4) {
            cur->said_nosys++;
            char msg[64] = "[VXOS: system call ";
            int k = slen(msg);
            char d[12];
            int dn = 0;
            uint64_t x = nr;
            do { d[dn++] = (char)('0' + x % 10); x /= 10; } while (x);
            while (dn) msg[k++] = d[--dn];
            const char *t = " isn't supported yet]\n";
            for (int i = 0; t[i]; i++) msg[k++] = t[i];
            msg[k] = 0;
            proc_out(cur, msg, (uint64_t)k);
        }
    }
    if (trace_on)
        trace(nr, r, v, 0);
    if (nr != 59 || v != 0)              // execve: *r is already the new program
        r->rax = (uint64_t)v;
    cur->deadline = 0;
}
