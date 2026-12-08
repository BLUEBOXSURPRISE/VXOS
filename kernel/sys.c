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

// TaskBoard's system calls: the Linux x86-64 numbers, arguments and
// structures, so programs built for Linux (static ones) run here too.
// Pointers from a program are never trusted: every byte goes through
// vm_copy_in / vm_copy_out, and a bad one is -EFAULT, not a crash.

#define EPERM   1
#define ENOENT  2
#define EBADF   9
#define ENOMEM  12
#define EFAULT  14
#define EEXIST  17
#define ENOTDIR 20
#define EISDIR  21
#define EINVAL  22
#define EMFILE  24
#define ENOTTY  25
#define ESPIPE  29
#define ERANGE  34
#define ENOSYS  38

#define O_ACCMODE  3
#define O_CREAT    0x40
#define O_TRUNC    0x200
#define O_APPEND   0x400
#define O_DIRECTORY 0x10000
#define AT_FDCWD   (-100)

typedef int64_t (*sysfn)(struct regs *r);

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

static int user_path(uint64_t uva, char *out)
{
    char raw[PATH_MAX];
    if (vm_strcpy_in(cur->cr3, raw, uva, PATH_MAX) < 0)
        return -EFAULT;
    path_resolve(cur->cwd, raw, out);
    return 0;
}

// --- console + files ------------------------------------------------------------

static struct pfile *fdp(int64_t fd)
{
    if (fd < 0 || fd >= PROC_FDS || !cur->fd[fd].used)
        return 0;
    return &cur->fd[fd];
}

static int64_t do_read(int64_t fd, uint64_t buf, uint64_t n, struct regs *r)
{
    struct pfile *f = fdp(fd);
    if (!f)
        return -EBADF;
    if (fd == 0) {                       // the keyboard, a line at a time
        if (!cur->in_n) {
            if (cur->eof) {
                cur->eof = 0;
                return 0;
            }
            proc_block(r, P_READ, 1);    // wait for Enter (comes back here)
        }
        uint64_t k = n < (uint64_t)cur->in_n ? n : (uint64_t)cur->in_n;
        if (vm_copy_out(cur->cr3, buf, cur->in, k))
            return -EFAULT;
        for (int i = (int)k; i < cur->in_n; i++)
            cur->in[i - (int)k] = cur->in[i];
        cur->in_n -= (int)k;
        return (int64_t)k;
    }
    if (fd < 3)
        return 0;
    if (f->is_dir)
        return -EISDIR;
    uint32_t size = 0;
    const char *d;
    if (f->writing) { d = f->wbuf; size = f->wlen; }
    else d = files_read(f->path, &size);
    if (!d || f->off >= size)
        return 0;
    uint64_t k = size - f->off;
    if (k > n) k = n;
    if (vm_copy_out(cur->cr3, buf, d + f->off, k))
        return -EFAULT;
    f->off += (uint32_t)k;
    return (int64_t)k;
}

static int64_t do_write(int64_t fd, uint64_t buf, uint64_t n)
{
    struct pfile *f = fdp(fd);
    if (!f)
        return -EBADF;
    static char chunk[512];
    if (fd == 1 || fd == 2 || fd == 0) {
        uint64_t done = 0;
        while (done < n) {
            uint64_t k = n - done > sizeof chunk ? sizeof chunk : n - done;
            if (vm_copy_in(cur->cr3, chunk, buf + done, k))
                return done ? (int64_t)done : -EFAULT;
            proc_out(cur, chunk, k);
            done += k;
        }
        return (int64_t)n;
    }
    if (!f->writing)
        return -EBADF;
    uint32_t at = f->append ? f->wlen : f->off;
    if ((uint64_t)at + n > 4 * 1024 * 1024)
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
    if (vm_copy_in(cur->cr3, f->wbuf + at, buf, n))
        return -EFAULT;
    if (need > f->wlen) f->wlen = need;
    f->off = need;
    return (int64_t)n;
}

static int64_t do_open(const char *path, int64_t flags)
{
    int fd = -1;
    for (int i = 3; i < PROC_FDS; i++)
        if (!cur->fd[i].used) { fd = i; break; }
    if (fd < 0)
        return -EMFILE;
    struct pfile *f = &cur->fd[fd];
    int is_dir = files_is_dir(path);
    uint32_t size = 0;
    const char *d = files_read(path, &size);
    int acc = (int)(flags & O_ACCMODE);
    if (flags & O_DIRECTORY && !is_dir)
        return d ? -ENOTDIR : -ENOENT;
    if (!d && !is_dir && !(flags & O_CREAT))
        return -ENOENT;
    if (is_dir && acc != 0)
        return -EISDIR;
    for (uint32_t i = 0; i < sizeof *f; i++) ((uint8_t *)f)[i] = 0;
    f->used = 1;
    f->is_dir = (uint8_t)is_dir;
    cpy(f->path, path, PATH_MAX);
    if (acc != 0) {                      // writing: build the new contents
        f->writing = 1;
        f->append = (flags & O_APPEND) != 0;
        if (d && !(flags & O_TRUNC) && size) {
            f->wcap = size + 1024;
            f->wbuf = kmalloc(f->wcap);
            if (!f->wbuf) { f->used = 0; return -ENOMEM; }
            for (uint32_t i = 0; i < size; i++) f->wbuf[i] = d[i];
            f->wlen = size;
        }
        if (!d)
            ramfs_write(path, "", 0);    // it exists from now on
    }
    return fd;
}

static int64_t do_close(int64_t fd)
{
    struct pfile *f = fdp(fd);
    if (!f)
        return -EBADF;
    if (fd < 3)
        return 0;                        // keep the console open
    if (f->writing) {
        ramfs_write(f->path, f->wbuf ? f->wbuf : "", f->wlen);
        store_flush();
    }
    if (f->wbuf)
        kfree(f->wbuf);
    f->wbuf = 0;
    f->used = 0;
    return 0;
}

// struct stat, x86-64 Linux layout (144 bytes)
static int64_t fill_stat(uint64_t ubuf, int is_dir, int is_tty, uint64_t size,
                         uint32_t ino)
{
    uint8_t st[144];
    for (int i = 0; i < 144; i++) st[i] = 0;
    uint64_t nlink = 1, blksize = 4096, blocks = (size + 511) / 512;
    uint32_t mode = is_tty ? 0020620 : is_dir ? 0040755 : 0100644;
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
    return vm_copy_out(cur->cr3, ubuf, st, 144) ? -EFAULT : 0;
}

static uint32_t path_ino(const char *p)
{
    uint32_t h = 2166136261u;
    for (int i = 0; p[i]; i++) h = (h ^ (uint8_t)p[i]) * 16777619u;
    return h | 1;
}

static int64_t stat_path(const char *path, uint64_t ubuf)
{
    uint32_t size = 0;
    if (files_read(path, &size))
        return fill_stat(ubuf, 0, 0, size, path_ino(path));
    if (files_is_dir(path))
        return fill_stat(ubuf, 1, 0, 0, path_ino(path));
    return -ENOENT;
}

static int64_t do_fstat(int64_t fd, uint64_t ubuf)
{
    struct pfile *f = fdp(fd);
    if (!f)
        return -EBADF;
    if (fd < 3)
        return fill_stat(ubuf, 0, 1, 0, (uint32_t)fd + 1);
    if (f->writing)
        return fill_stat(ubuf, 0, 0, f->wlen, path_ino(f->path));
    return stat_path(f->path, ubuf);
}

static int64_t do_getdents(int64_t fd, uint64_t ubuf, uint64_t n)
{
    struct pfile *f = fdp(fd);
    if (!f)
        return -EBADF;
    if (!f->is_dir)
        return -ENOTDIR;
    static struct fileinfo fi[128];
    int cnt = files_list_dir(f->path, fi, 128);
    static uint8_t out[4096];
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
        e[18] = dir ? 4 : 8;             // DT_DIR / DT_REG
        for (int k = 0; k < nl; k++) e[19 + k] = (uint8_t)nm[k];
        used += rec;
        f->dir_pos++;
    }
    if (!used && (int)f->dir_pos < cnt + 2)
        return -EINVAL;                  // buffer too small for one entry
    return vm_copy_out(cur->cr3, ubuf, out, used) ? -EFAULT : (int64_t)used;
}

// --- memory -------------------------------------------------------------------------

static int64_t do_brk(uint64_t addr)
{
    if (!addr || addr < cur->brk_start)
        return (int64_t)cur->brk;
    if (addr > cur->brk_start + 512ull * 1024 * 1024)
        return (int64_t)cur->brk;        // a sane ceiling
    uint64_t old_top = (cur->brk + 4095) & ~4095ull;
    uint64_t new_top = (addr + 4095) & ~4095ull;
    if (new_top > old_top && vm_alloc(cur->cr3, old_top, new_top - old_top))
        return (int64_t)cur->brk;
    if (new_top < old_top)
        vm_free(cur->cr3, new_top, old_top - new_top);
    cur->brk = addr;
    return (int64_t)addr;
}

static int64_t do_mmap(uint64_t addr, uint64_t len, int64_t flags, int64_t fd,
                       uint64_t off)
{
    if (!len)
        return -EINVAL;
    len = (len + 4095) & ~4095ull;
    uint64_t at;
    if (flags & 0x10) {                  // MAP_FIXED
        at = addr & ~4095ull;
        vm_free(cur->cr3, at, len);
    } else {
        if (cur->mmap_top - len < cur->brk + 64ull * 1024 * 1024)
            return -ENOMEM;
        cur->mmap_top -= len;
        at = cur->mmap_top;
    }
    if (vm_alloc(cur->cr3, at, len))
        return -ENOMEM;
    if (!(flags & 0x20) && fd >= 3) {    // a file: copy it in (private)
        struct pfile *f = fdp(fd);
        if (!f)
            return -EBADF;
        uint32_t size = 0;
        const char *d = files_read(f->path, &size);
        if (d && off < size) {
            uint64_t k = size - off;
            if (k > len) k = len;
            vm_copy_out(cur->cr3, at, d + off, k);
        }
    }
    return (int64_t)at;
}

// --- time ---------------------------------------------------------------------------

static int64_t days_from_civil(int64_t y, int64_t m, int64_t d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static int64_t unix_now(void)
{
    uint32_t t = rtc_stamp();
    int64_t days = days_from_civil(2000 + RTC_YEAR(t), RTC_MON(t), RTC_DAY(t));
    return days * 86400 + RTC_HOUR(t) * 3600 + RTC_MIN(t) * 60 + (int64_t)(t & 63);
}

static int64_t put_time(uint64_t uts, int64_t sec, int64_t nsec)
{
    int64_t ts[2] = { sec, nsec };
    return vm_copy_out(cur->cr3, uts, ts, 16) ? -EFAULT : 0;
}

// --- the table ------------------------------------------------------------------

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
    case 1:  return do_write(A1, (uint64_t)A2, (uint64_t)A3);
    case 2:                                          // open
        if (user_path((uint64_t)A1, path)) return -EFAULT;
        return do_open(path, A2);
    case 257:                                        // openat
        if (user_path((uint64_t)A2, path)) return -EFAULT;
        return do_open(path, A3);
    case 3:  return do_close(A1);
    case 4: case 6:                                  // stat, lstat
        if (user_path((uint64_t)A1, path)) return -EFAULT;
        return stat_path(path, (uint64_t)A2);
    case 5:  return do_fstat(A1, (uint64_t)A2);
    case 262:                                        // newfstatat
        if ((A4 & 0x1000) && A1 >= 0)                // AT_EMPTY_PATH
            return do_fstat(A1, (uint64_t)A3);
        if (user_path((uint64_t)A2, path)) return -EFAULT;
        return stat_path(path, (uint64_t)A3);
    case 8: {                                        // lseek
        struct pfile *f = fdp(A1);
        if (!f) return -EBADF;
        if (A1 < 3) return -ESPIPE;
        uint32_t size = 0;
        if (f->writing) size = f->wlen; else files_read(f->path, &size);
        int64_t to = A3 == 0 ? A2 : A3 == 1 ? (int64_t)f->off + A2 : (int64_t)size + A2;
        if (to < 0) return -EINVAL;
        f->off = (uint32_t)to;
        return to;
    }
    case 9:  return do_mmap((uint64_t)A1, (uint64_t)A2, A4, A5, (uint64_t)A6);
    case 10: return 0;                               // mprotect
    case 11: vm_free(cur->cr3, (uint64_t)A1, (uint64_t)A2); return 0;
    case 12: return do_brk((uint64_t)A1);
    case 13: case 14: case 131: return 0;            // signals: nothing to set up
    case 16:                                         // ioctl
        if (A1 >= 0 && A1 < 3) {
            if (A2 == 0x5413) {                      // TIOCGWINSZ
                uint16_t ws[4] = { 30, 100, 0, 0 };
                if (cur->con) {
                    ws[0] = term_visible_rows(cur->con);
                    ws[1] = term_cols(cur->con);
                }
                return vm_copy_out(cur->cr3, (uint64_t)A3, ws, 8) ? -EFAULT : 0;
            }
            if (A2 == 0x5401) {                      // TCGETS: yes, a terminal
                uint8_t t[60];
                for (int i = 0; i < 60; i++) t[i] = 0;
                return vm_copy_out(cur->cr3, (uint64_t)A3, t, 60) ? -EFAULT : 0;
            }
            return 0;
        }
        return -ENOTTY;
    case 19: case 20: {                              // readv, writev
        int64_t total = 0;
        for (int64_t i = 0; i < A3 && i < 64; i++) {
            uint64_t iov[2];
            if (vm_copy_in(cur->cr3, iov, (uint64_t)A2 + (uint64_t)i * 16, 16))
                return -EFAULT;
            if (!iov[1]) continue;
            int64_t k = nr == 20 ? do_write(A1, iov[0], iov[1])
                                 : do_read(A1, iov[0], iov[1], r);
            if (k < 0) return total ? total : k;
            total += k;
            if ((uint64_t)k < iov[1]) break;
        }
        return total;
    }
    case 21:                                         // access
        if (user_path((uint64_t)A1, path)) return -EFAULT;
        return files_read(path, 0) || files_is_dir(path) ? 0 : -ENOENT;
    case 24: r->rax = 0; proc_block(r, P_READY, 0); return 0;   // sched_yield
    case 28: return 0;                               // madvise
    case 32: case 33: case 292: return A2;           // dup / dup2 / dup3 (console)
    case 35: case 230: {                             // nanosleep, clock_nanosleep
        int64_t ts[2];
        if (vm_copy_in(cur->cr3, ts, (uint64_t)(nr == 35 ? A1 : A3), 16))
            return -EFAULT;
        uint64_t ms = (uint64_t)ts[0] * 1000 + (uint64_t)ts[1] / 1000000;
        cur->wake_ms = timer_uptime_ms() + ms;
        r->rax = 0;
        proc_block(r, P_SLEEP, 0);
        return 0;
    }
    case 39: case 186: case 218: return cur->pid;    // getpid, gettid, set_tid_address
    case 110: return 1;                              // getppid
    case 60: case 231: proc_exit((int)A1); return 0; // exit, exit_group
    case 62: case 200: case 234:                     // kill, tkill, tgkill (itself)
        proc_exit(128 + (int)(nr == 234 ? A3 : A2));
        return 0;
    case 63: {                                       // uname
        char u[390];
        for (int i = 0; i < 390; i++) u[i] = 0;
        cpy(u, "Linux", 65);                         // what programs check for
        cpy(u + 65, "vxos", 65);
        cpy(u + 130, "6.1.0-" OS_NAME "-" OS_VERSION, 65);
        cpy(u + 195, "#1 " KERNEL_NAME, 65);
        cpy(u + 260, "x86_64", 65);
        cpy(u + 325, "(none)", 65);
        return vm_copy_out(cur->cr3, (uint64_t)A1, u, 390) ? -EFAULT : 0;
    }
    case 72: return 0;                               // fcntl
    case 79: {                                       // getcwd
        int n = slen(cur->cwd) + 1;
        if ((uint64_t)n > (uint64_t)A2) return -ERANGE;
        return vm_copy_out(cur->cr3, (uint64_t)A1, cur->cwd, (uint64_t)n) ? -EFAULT : A1;
    }
    case 80:                                         // chdir
        if (user_path((uint64_t)A1, path)) return -EFAULT;
        if (!files_is_dir(path)) return -ENOENT;
        cpy(cur->cwd, path, PATH_MAX);
        return 0;
    case 82: {                                       // rename
        char to[PATH_MAX];
        if (user_path((uint64_t)A1, path) || user_path((uint64_t)A2, to)) return -EFAULT;
        if (ramfs_rename(path, to)) return -ENOENT;
        store_flush();
        return 0;
    }
    case 83: case 258:                               // mkdir, mkdirat
        if (user_path((uint64_t)(nr == 83 ? A1 : A2), path)) return -EFAULT;
        if (ramfs_mkdir(path) != 0) return -EEXIST;
        store_flush();
        return 0;
    case 87: case 263:                               // unlink, unlinkat
        if (user_path((uint64_t)(nr == 87 ? A1 : A2), path)) return -EFAULT;
        if (ramfs_delete_tree(path) != 0) return -ENOENT;
        store_flush();
        return 0;
    case 89: case 267: return -ENOENT;               // readlink(at)
    case 95: return 022;                             // umask
    case 96: {                                       // gettimeofday
        int64_t tv[2] = { unix_now(), (int64_t)(timer_uptime_ms() % 1000) * 1000 };
        return A1 && vm_copy_out(cur->cr3, (uint64_t)A1, tv, 16) ? -EFAULT : 0;
    }
    case 102: case 104: case 107: case 108: return 0;   // uid/gid: root
    case 158:                                        // arch_prctl
        if (A1 == 0x1002) {                          // ARCH_SET_FS (TLS)
            cur->fs_base = (uint64_t)A2;
            cpu_set_fs_base(cur->fs_base);
            return 0;
        }
        if (A1 == 0x1003)
            return vm_copy_out(cur->cr3, (uint64_t)A2, &cur->fs_base, 8) ? -EFAULT : 0;
        return -EINVAL;
    case 7: case 23: case 270: case 271: return 1;   // poll/select: ready
    case 202: return 0;                              // futex: one thread
    case 217: return do_getdents(A1, (uint64_t)A2, (uint64_t)A3);
    case 228: {                                      // clock_gettime
        uint64_t ms = timer_uptime_ms();
        if (A1 == 0)                                 // CLOCK_REALTIME
            return put_time((uint64_t)A2, unix_now(), (int64_t)(ms % 1000) * 1000000);
        return put_time((uint64_t)A2, (int64_t)(ms / 1000), (int64_t)(ms % 1000) * 1000000);
    }
    case 273: return 0;                              // set_robust_list
    case 302:                                        // prlimit64
        if (A4) {
            uint64_t lim[2] = { ~0ull, ~0ull };
            if (A2 == 3) { lim[0] = STACK_SIZE; lim[1] = STACK_SIZE; }
            vm_copy_out(cur->cr3, (uint64_t)A4, lim, 16);
        }
        return 0;
    case 318: {                                      // getrandom
        uint8_t b[256];
        uint64_t n = (uint64_t)A2 > sizeof b ? sizeof b : (uint64_t)A2;
        rand_bytes(b, (uint32_t)n);
        return vm_copy_out(cur->cr3, (uint64_t)A1, b, n) ? -EFAULT : (int64_t)n;
    }
    }
    return -ENOSYS - 1000;               // marker: not handled
}

void syscall_dispatch(struct regs *r)
{
    if (!cur) {                          // can't happen: SYSCALL from nowhere
        r->rax = (uint64_t)-ENOSYS;
        return;
    }
    uint64_t nr = r->rax;
    int64_t v = sys(r, nr);
    if (v == -ENOSYS - 1000) {
        v = -ENOSYS;
        if (cur->said_nosys < 3) {       // say so (helps porting programs)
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
    r->rax = (uint64_t)v;
}
