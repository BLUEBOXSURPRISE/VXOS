#include "proc.h"
#include "procint.h"
#include "vm.h"
#include "files.h"
#include "ramfs.h"
#include "heap.h"
#include "timer.h"
#include "kb.h"
#include "shell.h"
#include "rand.h"
#include "store.h"
#include "ansi.h"
#include "sock.h"

struct task tasks[TASK_MAX];
struct task *cur;
static struct kctx desk;                // the desktop loop, waiting for us
static int next_tid = 1;
static int rr;                          // round robin
static struct tty ttys[TTY_MAX];

static void cpy(char *d, const char *s, int max)
{
    int i = 0;
    for (; s[i] && i < max - 1; i++)
        d[i] = s[i];
    d[i] = 0;
}

static int slen(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static void zero(void *p, uint64_t n)
{
    uint8_t *b = p;
    for (uint64_t i = 0; i < n; i++)
        b[i] = 0;
}

// --- memory maps: what a program reserved, and lazy pages ------------------

int vma_set(struct mm *m, uint64_t start, uint64_t end, int prot)
{
    if (end <= start)
        return 0;
    struct vma out[MAX_VMAS];
    int n = 0;
    int placed = 0;
    for (int i = 0; i < m->nv; i++) {
        struct vma v = m->v[i];
        if (v.end <= start || v.start >= end) {      // untouched
            if (!placed && v.start >= end) {
                if (n >= MAX_VMAS) return -1;
                out[n].start = start; out[n].end = end; out[n].prot = prot; n++;
                placed = 1;
            }
            if (n >= MAX_VMAS) return -1;
            out[n++] = v;
            continue;
        }
        if (v.start < start) {                       // the piece before
            if (n >= MAX_VMAS) return -1;
            out[n].start = v.start; out[n].end = start; out[n].prot = v.prot; n++;
        }
        if (!placed) {
            if (n >= MAX_VMAS) return -1;
            out[n].start = start; out[n].end = end; out[n].prot = prot; n++;
            placed = 1;
        }
        if (v.end > end) {                           // the piece after
            if (n >= MAX_VMAS) return -1;
            out[n].start = end; out[n].end = v.end; out[n].prot = v.prot; n++;
        }
    }
    if (!placed) {
        if (n >= MAX_VMAS) return -1;
        out[n].start = start; out[n].end = end; out[n].prot = prot; n++;
    }
    for (int i = 0; i < n; i++) m->v[i] = out[i];
    m->nv = n;
    return 0;
}

void vma_unmap(struct mm *m, uint64_t start, uint64_t end)
{
    vma_set(m, start, end, -1);                      // mark, then drop
    int k = 0;
    for (int i = 0; i < m->nv; i++)
        if (m->v[i].prot != -1)
            m->v[k++] = m->v[i];
    m->nv = k;
    vm_free(m->cr3, start, end - start);
}

static struct vma *vma_at(struct mm *m, uint64_t a)
{
    for (int i = 0; i < m->nv; i++)
        if (a >= m->v[i].start && a < m->v[i].end)
            return &m->v[i];
    return 0;
}

static struct mm *mm_of_cr3(uint64_t cr3)
{
    if (cur && cur->mm && cur->mm->cr3 == cr3)
        return cur->mm;
    for (int i = 0; i < TASK_MAX; i++)
        if (tasks[i].state != P_FREE && tasks[i].mm && tasks[i].mm->cr3 == cr3)
            return tasks[i].mm;
    return 0;
}

// a page the program reserved but hasn't touched yet: give it one
static int lazy_page(uint64_t cr3, uint64_t va)
{
    struct mm *m = mm_of_cr3(cr3);
    if (!m)
        return 0;
    struct vma *v = vma_at(m, va);
    if (!v || v->prot <= 0)
        return 0;
    return vm_map_page(cr3, va) == 0;
}

static struct mm *mm_new(void)
{
    struct mm *m = kmalloc(sizeof *m);
    if (!m)
        return 0;
    zero(m, sizeof *m);
    m->cr3 = vm_create();
    if (!m->cr3) {
        kfree(m);
        return 0;
    }
    m->refs = 1;
    m->mmap_top = MMAP_TOP;
    return m;
}

static void mm_put(struct mm *m)
{
    if (!m || --m->refs > 0)
        return;
    vm_destroy(m->cr3);
    kfree(m);
}

// --- open files --------------------------------------------------------------------

struct ofile *ofile_new(enum ftype t)
{
    struct ofile *f = kmalloc(sizeof *f);
    if (!f)
        return 0;
    zero(f, sizeof *f);
    f->refs = 1;
    f->type = t;
    return f;
}

void ofile_put(struct ofile *f)
{
    if (!f || --f->refs > 0)
        return;
    if (f->writing) {                     // the file's new contents land now
        ramfs_write(f->path, f->wbuf ? f->wbuf : "", f->wlen);
        store_flush();
    }
    if (f->wbuf)
        kfree(f->wbuf);
    if (f->pipe) {
        if (f->type == F_PIPE_R) f->pipe->readers--;
        else f->pipe->writers--;
        if (!f->pipe->readers && !f->pipe->writers)
            kfree(f->pipe);
        wake_io();
    }
    if (f->ep)
        kfree(f->ep);
    if (f->sk)
        sock_close(f->sk);
    kfree(f);
}

static struct fdt *fdt_new(void)
{
    struct fdt *t = kmalloc(sizeof *t);
    if (!t)
        return 0;
    zero(t, sizeof *t);
    t->refs = 1;
    return t;
}

static struct fdt *fdt_copy(struct fdt *src)
{
    struct fdt *t = fdt_new();
    if (!t)
        return 0;
    for (int i = 0; i < PROC_FDS; i++)
        if (src->fd[i]) {
            t->fd[i] = src->fd[i];
            t->fd[i]->refs++;
        }
    return t;
}

static void fdt_put(struct fdt *t)
{
    if (!t || --t->refs > 0)
        return;
    for (int i = 0; i < PROC_FDS; i++)
        if (t->fd[i])
            ofile_put(t->fd[i]);
    kfree(t);
}

// --- the Shell window a program types and prints in --------------------------------

struct tty *tty_for(struct console *con, int make)
{
    if (!con)
        return 0;
    for (int i = 0; i < TTY_MAX; i++)
        if (ttys[i].con == con)
            return &ttys[i];
    if (!make)
        return 0;
    for (int i = 0; i < TTY_MAX; i++)
        if (!ttys[i].con) {
            zero(&ttys[i], sizeof ttys[i]);
            ttys[i].con = con;
            tty_defaults(&ttys[i]);
            return &ttys[i];
        }
    return 0;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

// a cooked terminal, the way a Linux console starts out
void tty_defaults(struct tty *y)
{
    zero(y->termios, sizeof y->termios);
    wr32(y->termios + 0, 0x0500);         // ICRNL | IXON
    wr32(y->termios + 4, 0x0005);         // OPOST | ONLCR
    wr32(y->termios + 8, 0x00BF);         // B38400 | CS8 | CREAD | HUPCL
    wr32(y->termios + 12, 0x8A3B);        // ISIG ICANON ECHO ECHOE ECHOK ...
    uint8_t *cc = y->termios + 17;
    cc[0] = 3; cc[1] = 0x1C; cc[2] = 0x7F; cc[3] = 0x15; cc[4] = 4;
    cc[5] = 0; cc[6] = 1; cc[8] = 0x11; cc[9] = 0x13; cc[10] = 0x1A;
    cc[12] = 0x12; cc[14] = 0x17; cc[15] = 0x16;
}

int tty_raw(struct tty *y)
{
    return !(rd32(y->termios + 12) & 0x2);    // ICANON off
}

static void tty_push(struct tty *y, const char *s, int n)
{
    for (int i = 0; i < n && y->in_n < TTY_IN; i++)
        y->in[y->in_n++] = s[i];
    wake_io();
}

static void tty_reply(struct console *con, const char *s, int n)
{
    struct tty *y = tty_for(con, 1);
    if (y)
        tty_push(y, s, n);
}

// a key for a program that does its own line editing (raw mode): send
// what a real Linux terminal sends
static void raw_key(struct tty *y, char c)
{
    char b = c;
    const char *seq = 0;
    if (c == KEY_UP) seq = "\x1b[A";
    else if (c == KEY_DOWN) seq = "\x1b[B";
    else if (c == KEY_RIGHT) seq = "\x1b[C";
    else if (c == KEY_LEFT) seq = "\x1b[D";
    else if (c == KEY_HOME) seq = "\x1b[H";
    else if (c == KEY_END) seq = "\x1b[F";
    else if (c == KEY_DEL) seq = "\x1b[3~";
    else if (c == KEY_PGUP) seq = "\x1b[5~";
    else if (c == KEY_PGDN) seq = "\x1b[6~";
    if (seq) {
        tty_push(y, seq, slen(seq));
        return;
    }
    if (c == '\n')
        b = (rd32(y->termios) & 0x100) ? '\n' : '\r';      // ICRNL
    else if (c == '\b')
        b = 0x7F;
    else if ((unsigned char)c >= 0x80 && (unsigned char)c < 0x80 + 26)
        b = (char)((unsigned char)c - 0x80 + 1);          // ctrl + letter
    else if (!(c == 27 || c == '\t' || (c >= 32 && c < 127)))
        return;
    tty_push(y, &b, 1);
    if (rd32(y->termios + 12) & 0x8)                       // ECHO
        if (b >= 32 && b < 127)
            term_putc(b);
}

void proc_init(void)
{
    for (int i = 0; i < TASK_MAX; i++)
        tasks[i].state = P_FREE;
    vm_lazy = lazy_page;
    sock_init();
    ansi_reply = tty_reply;
}

// the desktop loop: network arrivals and timers for programs' sockets
void proc_net_poll(void)
{
    if (sock_active()) {
        sock_poll();
        wake_io();                       // waiting readers / connects recheck
    } else
        sock_poll();
}

// --- ELF -------------------------------------------------------------------------------

struct ehdr {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} __attribute__((packed));

struct phdr {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
} __attribute__((packed));

#define PT_LOAD   1
#define PT_INTERP 3
#define PT_PHDR   6
#define ET_EXEC   2
#define ET_DYN    3
#define PIE_BASE  0x0000555555554000ull

static void fail(char *err, int max, const char *why)
{
    if (err)
        cpy(err, why, max);
}

// argc, argv..., 0, envp..., 0, auxv pairs, AT_NULL; strings above
static int build_stack(struct mm *m, int argc, char **argv, int envc,
                       char **envp, uint64_t phdr, uint64_t phnum,
                       uint64_t entry, uint64_t ibase, uint64_t *rsp_out)
{
    if (argc > 64) argc = 64;
    if (envc > 32) envc = 32;
    uint64_t sp = STACK_TOP;
    uint64_t argp[64], envpp[32];
    for (int i = envc - 1; i >= 0; i--) {
        int n = slen(envp[i]) + 1;
        sp -= (uint64_t)n;
        if (vm_copy_out(m->cr3, sp, envp[i], (uint64_t)n)) return -1;
        envpp[i] = sp;
    }
    for (int i = argc - 1; i >= 0; i--) {
        int n = slen(argv[i]) + 1;
        sp -= (uint64_t)n;
        if (vm_copy_out(m->cr3, sp, argv[i], (uint64_t)n)) return -1;
        argp[i] = sp;
    }
    sp -= 7;
    vm_copy_out(m->cr3, sp, "x86_64", 7);
    uint64_t plat_at = sp;
    uint8_t rnd[16];
    rand_bytes(rnd, sizeof rnd);
    sp -= 16;
    vm_copy_out(m->cr3, sp, rnd, 16);
    uint64_t rnd_at = sp;
    uint64_t aux[] = {
        3, phdr, 4, sizeof(struct phdr), 5, phnum, 6, 4096, 7, ibase, 8, 0,
        9, entry, 11, 0, 12, 0, 13, 0, 14, 0, 15, plat_at, 16, 0x178bfbff,
        17, 100, 23, 0, 25, rnd_at, 31, argc ? argp[0] : 0, 0, 0,
    };
    int naux = (int)(sizeof aux / sizeof aux[0]);
    int words = 1 + argc + 1 + envc + 1 + naux;
    sp &= ~15ull;
    sp -= (uint64_t)words * 8;
    sp &= ~15ull;
    static uint64_t v[1 + 64 + 1 + 32 + 1 + 64];
    int k = 0;
    v[k++] = (uint64_t)argc;
    for (int i = 0; i < argc; i++) v[k++] = argp[i];
    v[k++] = 0;
    for (int i = 0; i < envc; i++) v[k++] = envpp[i];
    v[k++] = 0;
    for (int i = 0; i < naux; i++) v[k++] = aux[i];
    if (vm_copy_out(m->cr3, sp, v, (uint64_t)k * 8))
        return -1;
    *rsp_out = sp;
    return 0;
}

#define INTERP_BASE 0x00007FF000000000ull   // where ld.so goes (above mmap)

// read + check an ELF image; 0 = ok
static int elf_open(const char *path, const uint8_t **fo, uint32_t *so,
                    char *err, int errmax)
{
    uint32_t size = 0;
    const uint8_t *f = (const uint8_t *)files_read(path, &size);
    if (!f) { fail(err, errmax, "no such program"); return -2; }
    const struct ehdr *eh = (const struct ehdr *)f;
    if (size < sizeof *eh || f[0] != 0x7F || f[1] != 'E' || f[2] != 'L' ||
        f[3] != 'F') { fail(err, errmax, "not a program (no ELF header)"); return -8; }
    if (f[4] != 2 || eh->machine != 62) { fail(err, errmax, "not a 64-bit x86 program"); return -8; }
    if (eh->type != ET_EXEC && eh->type != ET_DYN) { fail(err, errmax, "not an executable"); return -8; }
    if (eh->phoff + (uint64_t)eh->phnum * sizeof(struct phdr) > size) {
        fail(err, errmax, "broken program headers");
        return -8;
    }
    *fo = f;
    *so = size;
    return 0;
}

// copy every PT_LOAD of image f into m at base; top/phdr_at may be 0
static int elf_map(struct mm *m, const uint8_t *f, uint32_t size, uint64_t base,
                   uint64_t *top, uint64_t *phdr_at, char *err, int errmax)
{
    const struct ehdr *eh = (const struct ehdr *)f;
    const struct phdr *ph = (const struct phdr *)(f + eh->phoff);
    for (int i = 0; i < eh->phnum; i++) {
        const struct phdr *s = &ph[i];
        if (s->type == PT_PHDR && phdr_at)
            *phdr_at = s->vaddr + base;
        if (s->type != PT_LOAD || !s->memsz)
            continue;
        uint64_t va = s->vaddr + base;
        if (va < VM_USER_LO || s->offset + s->filesz > size ||
            vm_alloc(m->cr3, va, s->memsz) != 0 ||
            vm_copy_out(m->cr3, va, f + s->offset, s->filesz) != 0) {
            fail(err, errmax, va < VM_USER_LO ? "wants memory the kernel uses"
                                              : "out of memory loading it");
            return -12;
        }
        vma_set(m, va & ~4095ull, (va + s->memsz + 4095) & ~4095ull,
                PROT_R | PROT_W | PROT_X);
        if (phdr_at && !*phdr_at && eh->phoff >= s->offset &&
            eh->phoff < s->offset + s->filesz)
            *phdr_at = va + (eh->phoff - s->offset);
        if (top && va + s->memsz > *top)
            *top = va + s->memsz;
    }
    return 0;
}

// load path into a fresh address space; fills regs. 0 = ok.
// A program that names an interpreter (PT_INTERP: ld-linux / ld-musl) gets
// it loaded too; the interpreter then maps the shared libraries itself.
static int load_elf(const char *path, int argc, char **argv, int envc,
                    char **envp, struct mm **mm_out, struct regs *rg,
                    char *err, int errmax)
{
    const uint8_t *f;
    uint32_t size;
    int r = elf_open(path, &f, &size, err, errmax);
    if (r) return r;
    const struct ehdr *eh = (const struct ehdr *)f;
    const struct phdr *ph = (const struct phdr *)(f + eh->phoff);
    char interp[PATH_MAX];
    interp[0] = 0;
    for (int i = 0; i < eh->phnum; i++)
        if (ph[i].type == PT_INTERP) {
            uint64_t n = ph[i].filesz;
            if (ph[i].offset + n > size || n == 0 || n >= PATH_MAX) {
                fail(err, errmax, "broken interpreter name");
                return -8;
            }
            for (uint64_t k = 0; k < n; k++) interp[k] = (char)f[ph[i].offset + k];
            interp[n] = 0;
        }
    const uint8_t *fi = 0;
    uint32_t si = 0;
    if (interp[0] && elf_open(interp, &fi, &si, err, errmax)) {
        static char why[160];
        cpy(why, "needs the shared-library loader ", sizeof why);
        int l = slen(why);
        cpy(why + l, interp, (int)sizeof why - l);
        fail(err, errmax, why);
        return -2;
    }
    struct mm *m = mm_new();
    if (!m) { fail(err, errmax, "out of memory"); return -12; }
    uint64_t base = eh->type == ET_DYN ? PIE_BASE : 0;
    uint64_t top = 0, phdr_at = 0;
    if (elf_map(m, f, size, base, &top, &phdr_at, err, errmax)) {
        mm_put(m);
        return -12;
    }
    uint64_t ibase = 0, ientry = 0;
    if (fi) {
        const struct ehdr *ie = (const struct ehdr *)fi;
        ibase = ie->type == ET_DYN ? INTERP_BASE : 0;
        if (elf_map(m, fi, si, ibase, 0, 0, err, errmax)) {
            mm_put(m);
            return -12;
        }
        ientry = ie->entry + ibase;
    }
    vma_set(m, STACK_TOP - STACK_SIZE, STACK_TOP, PROT_R | PROT_W);
    if (vm_alloc(m->cr3, STACK_TOP - STACK_EAGER, STACK_EAGER) != 0) {
        mm_put(m);
        fail(err, errmax, "out of memory for its stack");
        return -12;
    }
    uint64_t entry = eh->entry + base, rsp;
    if (build_stack(m, argc, argv, envc, envp, phdr_at, eh->phnum, entry,
                    ibase, &rsp)) {
        mm_put(m);
        fail(err, errmax, "couldn't set up its stack");
        return -12;
    }
    m->brk_start = m->brk = (top + 4095) & ~4095ull;
    zero(rg, sizeof *rg);
    rg->rip = fi ? ientry : entry;
    rg->cs = SEL_UCODE;
    rg->ss = SEL_UDATA;
    rg->rflags = 0x202;
    rg->rsp = rsp;
    *mm_out = m;
    return 0;
}

static char *default_env[] = {
    "PATH=/bin:/linux:/linux/bin", "HOME=/", "TERM=dumb", "USER=root",
    "PWD=/", "SHELL=/linux/busybox", 0,
};

static struct task *task_alloc(void)
{
    for (int i = 0; i < TASK_MAX; i++)
        if (tasks[i].state == P_FREE) {
            zero(&tasks[i], sizeof tasks[i]);
            return &tasks[i];
        }
    return 0;
}

int proc_spawn(const char *path, int argc, const char *const *argv,
               struct console *con, char *err, int errmax)
{
    struct task *t = task_alloc();
    if (!t) { fail(err, errmax, "too many programs running"); return -1; }
    struct mm *m;
    int envc = 0;
    while (default_env[envc]) envc++;
    t->state = P_BLOCKED;                 // reserve the slot while loading
    if (load_elf(path, argc, (char **)argv, envc, default_env, &m, &t->regs,
                 err, errmax) != 0) {
        t->state = P_FREE;
        return -1;
    }
    t->files = fdt_new();
    struct ofile *c = ofile_new(F_CONSOLE);
    if (!t->files || !c) {
        mm_put(m);
        t->state = P_FREE;
        fail(err, errmax, "out of memory");
        return -1;
    }
    c->refs = 3;                          // stdin, stdout, stderr
    t->files->fd[0] = t->files->fd[1] = t->files->fd[2] = c;
    t->mm = m;
    t->con = con;
    tty_for(con, 1);
    t->tid = t->tgid = next_tid++;
    t->ppid = 0;
    t->top = 1;                           // started by the Shell itself
    cpy(t->name, path_basename(path), sizeof t->name);
    cpy(t->cwd, "/", PATH_MAX);
    cpu_fpu_init(t->fpu);
    t->state = P_READY;
    return t->tid;
}

// --- running ---------------------------------------------------------------------------

static void leave(void)
{
    if (cur)
        cpu_fpu_save(cur->fpu);
    cur = 0;
    kctx_restore(&desk, 1);
}

void wake_io(void)
{
    for (int i = 0; i < TASK_MAX; i++)
        if (tasks[i].state == P_BLOCKED && tasks[i].why == B_IO)
            tasks[i].state = P_READY;
}

int proc_schedule(void)
{
    uint64_t now = timer_uptime_ms();
    for (int i = 0; i < TASK_MAX; i++) {
        struct task *t = &tasks[i];
        if ((t->state == P_SLEEP || t->state == P_BLOCKED) && t->wake_ms &&
            now >= t->wake_ms) {
            t->wake_ms = 0;
            if (t->state == P_BLOCKED && t->why == B_FUTEX)
                t->regs.rax = (uint64_t)t->timeout_ret;
            t->state = P_READY;
        }
    }
    struct task *p = 0;
    for (int k = 1; k <= TASK_MAX; k++) {
        struct task *q = &tasks[(rr + k) % TASK_MAX];
        if (q->state == P_READY) {
            p = q;
            rr = (int)(q - tasks);
            break;
        }
    }
    if (!p)
        return 0;
    __asm__ volatile ("cli");
    cur = p;
    cpu_set_user_cr3(p->mm->cr3);
    cpu_set_fs_base(p->fs_base);
    cpu_fpu_load(p->fpu);
    if (kctx_save(&desk) == 0)
        enter_user(&p->regs);
    cur = 0;
    cpu_set_user_cr3(cpu_kernel_cr3());
    __asm__ volatile ("sti");
    return 1;
}

int proc_busy(void)
{
    for (int i = 0; i < TASK_MAX; i++)
        if (tasks[i].state == P_READY)
            return 1;
    return 0;
}

void proc_preempt(struct regs *r)
{
    if (!cur)
        return;
    cur->regs = *r;
    cur->ticks++;
    leave();
}

void proc_block(struct regs *r, enum proc_state st, int restart)
{
    cur->regs = *r;
    if (restart)
        cur->regs.rip -= 2;              // run the SYSCALL again on wake-up
    cur->state = st;
    leave();
}

void proc_out(struct task *t, const char *s, uint64_t n)
{
    if (!t->con)
        return;
    ansi_feed(t->con, s, n);             // escape codes + UTF-8 -> console
}

// --- ending ------------------------------------------------------------------------------

static struct task *leader(int tgid)
{
    for (int i = 0; i < TASK_MAX; i++)
        if (tasks[i].state != P_FREE && tasks[i].tid == tgid)
            return &tasks[i];
    return 0;
}

static int group_alive(int tgid)
{
    int n = 0;
    for (int i = 0; i < TASK_MAX; i++)
        if (tasks[i].state != P_FREE && tasks[i].state != P_ZOMBIE &&
            tasks[i].tgid == tgid)
            n++;
    return n;
}

static void release(struct task *t)
{
    if (t->clear_tid && t->mm) {          // pthread_join's wake-up call
        uint32_t z = 0;
        vm_copy_out(t->mm->cr3, t->clear_tid, &z, 4);
        futex_wake(t->clear_tid, 1);
    }
    mm_put(t->mm);
    fdt_put(t->files);
    t->mm = 0;
    t->files = 0;
}

// the process is over: tell its parent, or the Shell if it was the top one
static void process_done(struct task *ld, int code, const char *why)
{
    ld->exit_code = code;
    ld->state = P_ZOMBIE;
    // orphans: their parent is gone, nobody will wait for them
    for (int i = 0; i < TASK_MAX; i++)
        if (tasks[i].state != P_FREE && tasks[i].ppid == ld->tgid)
            tasks[i].ppid = 0;
    if (ld->top || !leader(ld->ppid)) {
        struct console *con = ld->top ? ld->con : 0;
        ld->state = P_FREE;               // nobody waits: gone now
        if (con) {
            struct tty *y = tty_for(con, 0);
            if (y) {                      // the Shell gets a plain terminal back
                tty_defaults(y);
                y->in_n = y->ed_n = y->eof = 0;
            }
            ansi_reset(con);
            shell_proc_done(con, code, why);
        }
    }
    wake_io();                            // a waiting parent rechecks
}

static void task_end(struct task *t, int code, const char *why)
{
    int tgid = t->tgid;
    release(t);
    struct task *ld = leader(tgid);
    if (t != ld)
        t->state = P_FREE;
    else
        t->state = P_ZOMBIE;              // the leader stays for its group
    if (!group_alive(tgid) && ld)
        process_done(ld, ld == t ? code : ld->exit_code ? ld->exit_code : code, why);
}

void proc_exit_task(int code)
{
    struct task *t = cur;
    if (t->tid == t->tgid)
        t->exit_code = code;
    task_end(t, code, 0);
    cur = 0;
    kctx_restore(&desk, 1);
}

static void kill_group(int tgid, struct task *except)
{
    for (int i = 0; i < TASK_MAX; i++) {
        struct task *t = &tasks[i];
        if (t == except || t->state == P_FREE || t->state == P_ZOMBIE ||
            t->tgid != tgid)
            continue;
        release(t);
        if (t->tid != tgid)
            t->state = P_FREE;
        else
            t->state = P_ZOMBIE;
    }
}

static void end_group(struct task *t, int code, const char *why)
{
    int tgid = t->tgid;
    kill_group(tgid, t);
    struct task *ld = leader(tgid);
    if (ld)
        ld->exit_code = code;
    task_end(t, code, why);
}

void proc_exit_group(int code)
{
    struct task *t = cur;
    end_group(t, code, 0);
    cur = 0;
    kctx_restore(&desk, 1);
}

// --- crashes + lazy memory ----------------------------------------------------------------

static void hex(char *out, uint64_t v)
{
    out[0] = '0'; out[1] = 'x';
    int k = 2, started = 0;
    for (int s = 60; s >= 0; s -= 4) {
        int d = (int)((v >> s) & 15);
        if (d || started || s == 0) {
            out[k++] = "0123456789abcdef"[d];
            started = 1;
        }
    }
    out[k] = 0;
}

int proc_page_fault(struct regs *r)
{
    if (!cur || (r->err & 1))
        return 0;                         // a real protection fault
    uint64_t a = cpu_cr2();
    return lazy_page(cur->mm->cr3, a);
}

void proc_fault(struct regs *r)
{
    if (!cur)
        return;
    static char why[112];
    char a[20], b[20];
    hex(b, r->rip);
    const char *what = r->vector == 14 ? "Segmentation fault: bad memory at " :
                       r->vector == 13 ? "General protection fault at " :
                       r->vector == 6  ? "Illegal instruction at " :
                       r->vector == 0  ? "Divide by zero at " :
                                         "The program crashed at ";
    int k = 0;
    for (int i = 0; what[i]; i++) why[k++] = what[i];
    if (r->vector == 14) {
        hex(a, cpu_cr2());
        for (int i = 0; a[i]; i++) why[k++] = a[i];
        const char *s = " (code at ";
        for (int i = 0; s[i]; i++) why[k++] = s[i];
        for (int i = 0; b[i]; i++) why[k++] = b[i];
        why[k++] = ')';
    } else
        for (int i = 0; b[i]; i++) why[k++] = b[i];
    why[k] = 0;
    if (cur->con) {                       // say it where it ran
        term_target(cur->con);
        term_putc('\n');
        if (!cur->top || cur->tid != cur->tgid) {
            term_puts(cur->name);
            term_puts(": ");
            term_puts(why);
            term_putc('\n');
        }
    }
    struct task *t = cur;
    end_group(t, 139, t->top ? why : 0);
    cur = 0;
    kctx_restore(&desk, 1);
}

// --- threads + fork ---------------------------------------------------------------------

#define CLONE_VM             0x100
#define CLONE_FILES          0x400
#define CLONE_VFORK          0x4000
#define CLONE_THREAD         0x10000
#define CLONE_SETTLS         0x80000
#define CLONE_PARENT_SETTID  0x100000
#define CLONE_CHILD_CLEARTID 0x200000
#define CLONE_CHILD_SETTID   0x1000000

int64_t task_clone(struct regs *r, uint64_t flags, uint64_t stack,
                   uint64_t ptid, uint64_t ctid, uint64_t tls)
{
    struct task *t = task_alloc();
    if (!t)
        return -11;                       // EAGAIN
    struct task *p = cur;
    cpu_fpu_save(p->fpu);
    for (int i = 0; i < 512; i++) t->fpu[i] = p->fpu[i];
    if ((flags & CLONE_VM) && !(flags & CLONE_VFORK)) {
        t->mm = p->mm;
        p->mm->refs++;
    } else {                              // fork (vfork too: a full copy)
        struct mm *m = kmalloc(sizeof *m);
        if (!m)
            return -12;
        *m = *p->mm;
        m->refs = 1;
        m->cr3 = vm_clone(p->mm->cr3);
        if (!m->cr3) {
            kfree(m);
            return -12;
        }
        t->mm = m;
    }
    if (flags & CLONE_FILES) {
        t->files = p->files;
        p->files->refs++;
    } else
        t->files = fdt_copy(p->files);
    t->regs = *r;
    t->regs.rax = 0;                      // the child sees 0
    if (stack)
        t->regs.rsp = stack;
    t->fs_base = (flags & CLONE_SETTLS) ? tls : p->fs_base;
    t->tid = next_tid++;
    t->tgid = (flags & CLONE_THREAD) ? p->tgid : t->tid;
    t->ppid = (flags & CLONE_THREAD) ? p->ppid : p->tgid;
    t->con = p->con;
    cpy(t->name, p->name, sizeof t->name);
    cpy(t->cwd, p->cwd, PATH_MAX);
    if (flags & CLONE_CHILD_CLEARTID)
        t->clear_tid = ctid;
    uint32_t tid32 = (uint32_t)t->tid;
    if (flags & CLONE_PARENT_SETTID)
        vm_copy_out(p->mm->cr3, ptid, &tid32, 4);
    if (flags & CLONE_CHILD_SETTID)
        vm_copy_out(t->mm->cr3, ctid, &tid32, 4);
    t->state = P_READY;
    return t->tid;
}

int64_t task_exec(struct regs *r, const char *path, uint64_t uargv,
                  uint64_t uenvp)
{
    static char strs[16384];
    static char *argv[64], *envp[32];
    int used = 0, argc = 0, envc = 0;
    for (int pass = 0; pass < 2; pass++) {
        uint64_t list = pass ? uenvp : uargv;
        int max = pass ? 32 : 64;
        for (int i = 0; list && i < max; i++) {
            uint64_t sp;
            if (vm_copy_in(cur->mm->cr3, &sp, list + (uint64_t)i * 8, 8))
                return -14;
            if (!sp)
                break;
            int n = vm_strcpy_in(cur->mm->cr3, strs + used, sp,
                                 (int)sizeof strs - used);
            if (n < 0)
                return -14;
            if (pass) envp[envc++] = strs + used;
            else argv[argc++] = strs + used;
            used += n + 1;
            if (used >= (int)sizeof strs - 1)
                return -7;                // E2BIG
        }
    }
    if (!argc) {
        argv[0] = (char *)path;
        argc = 1;
    }
    struct mm *m;
    struct regs nr;
    char err[96];
    int rc = load_elf(path, argc, argv, envc, envp, &m, &nr, err, sizeof err);
    if (rc != 0) {
        if (rc == -8 && cur->con) {       // say why (dynamic programs!)
            term_target(cur->con);
            term_puts(path);
            term_puts(": ");
            term_puts(err);
            term_putc('\n');
        }
        return rc;
    }
    mm_put(cur->mm);
    cur->mm = m;
    cur->fs_base = 0;
    cpy(cur->name, path_basename(path), sizeof cur->name);
    cpu_fpu_init(cur->fpu);
    cpu_fpu_load(cur->fpu);
    cpu_set_fs_base(0);
    cpu_set_user_cr3(m->cr3);
    *r = nr;
    return 0;
}

int64_t task_wait(struct regs *r, int64_t pid, uint64_t ustatus, int64_t opts)
{
    int any = 0;
    for (int i = 0; i < TASK_MAX; i++) {
        struct task *t = &tasks[i];
        if (t->state == P_FREE || t->tid != t->tgid || t->ppid != cur->tgid)
            continue;
        if (pid > 0 && t->tid != pid)
            continue;
        any = 1;
        if (t->state == P_ZOMBIE && !group_alive(t->tgid)) {
            int status = (t->exit_code & 255) << 8;
            if (t->exit_code >= 128 && t->exit_code < 160)
                status = t->exit_code - 128;          // killed by a signal
            if (ustatus)
                vm_copy_out(cur->mm->cr3, ustatus, &status, 4);
            int got = t->tid;
            t->state = P_FREE;
            return got;
        }
    }
    if (!any)
        return -10;                       // ECHILD
    if (opts & 1)                         // WNOHANG
        return 0;
    cur->why = B_IO;
    cur->wake_ms = 0;
    proc_block(r, P_BLOCKED, 1);
    return 0;
}

// --- futex -----------------------------------------------------------------------------------

int64_t futex_wait(struct regs *r, uint64_t uaddr, uint32_t val, uint64_t uts)
{
    uint32_t now_val;
    if (vm_copy_in(cur->mm->cr3, &now_val, uaddr, 4))
        return -14;
    if (now_val != val)
        return -11;                       // EAGAIN: it changed already
    cur->wake_ms = 0;
    if (uts) {
        int64_t ts[2];
        if (vm_copy_in(cur->mm->cr3, ts, uts, 16))
            return -14;
        uint64_t ms = (uint64_t)ts[0] * 1000 + (uint64_t)ts[1] / 1000000;
        cur->wake_ms = timer_uptime_ms() + (ms ? ms : 1);
    }
    cur->why = B_FUTEX;
    cur->futex_addr = vm_phys(cur->mm->cr3, uaddr);
    cur->timeout_ret = -110;              // ETIMEDOUT
    r->rax = 0;
    proc_block(r, P_BLOCKED, 0);
    return 0;
}

int64_t futex_wake(uint64_t uaddr, int n)
{
    if (!cur || !cur->mm)
        return 0;
    uint64_t key = vm_phys(cur->mm->cr3, uaddr);
    int woke = 0;
    for (int i = 0; i < TASK_MAX && woke < n; i++) {
        struct task *t = &tasks[i];
        if (t->state == P_BLOCKED && t->why == B_FUTEX && t->futex_addr == key) {
            t->state = P_READY;
            t->wake_ms = 0;
            t->regs.rax = 0;
            woke++;
        }
    }
    return woke;
}

// --- the window it belongs to ----------------------------------------------------------------

static struct task *top_for(struct console *con)
{
    for (int i = 0; i < TASK_MAX; i++)
        if (tasks[i].state != P_FREE && tasks[i].top && tasks[i].con == con)
            return &tasks[i];
    return 0;
}

int proc_attached(struct console *con)
{
    return con && top_for(con) != 0;
}

void proc_console_key(struct console *con, char c)
{
    struct tty *y = tty_for(con, 1);
    if (!y)
        return;
    term_target(con);
    int isig = (rd32(y->termios + 12) & 0x1) != 0;
    if (tty_raw(y) && !(c == KEY_CTRL('c') && isig)) {
        raw_key(y, c);
        return;
    }
    if (c == KEY_CTRL('c')) {
        term_puts("^C\n");
        struct task *t = top_for(con);
        // everything in this window ends, the top program last
        for (int i = 0; i < TASK_MAX; i++)
            if (tasks[i].state != P_FREE && tasks[i].con == con && &tasks[i] != t &&
                tasks[i].state != P_ZOMBIE)
                end_group(&tasks[i], 130, 0);
        if (t && t->state != P_ZOMBIE)
            end_group(t, 130, 0);
        else if (t) {
            t->state = P_FREE;
            shell_proc_done(con, 130, 0);
        }
        y->in_n = y->ed_n = 0;
        return;
    }
    if (c == KEY_CTRL('d')) {
        if (y->ed_n && y->in_n + y->ed_n < TTY_IN) {
            for (int i = 0; i < y->ed_n; i++) y->in[y->in_n++] = y->ed[i];
            y->ed_n = 0;
        } else
            y->eof = 1;
        wake_io();
        return;
    }
    if (c == '\n') {
        term_putc('\n');
        if (y->in_n + y->ed_n + 1 <= TTY_IN) {
            for (int i = 0; i < y->ed_n; i++) y->in[y->in_n++] = y->ed[i];
            y->in[y->in_n++] = '\n';
        }
        y->ed_n = 0;
        wake_io();
        return;
    }
    if (c == '\b') {
        if (y->ed_n) {
            y->ed_n--;
            term_puts("\b \b");
        }
        return;
    }
    if (((c >= 32 && c < 127) || c == '\t') && y->ed_n < TTY_EDIT - 1) {
        y->ed[y->ed_n++] = c;
        term_putc(c);
    }
}

void proc_kill_console(struct console *con)
{
    for (int i = 0; i < TASK_MAX; i++)
        if (tasks[i].state != P_FREE && tasks[i].con == con) {
            tasks[i].con = 0;
            tasks[i].top = 0;
        }
    for (int i = 0; i < TASK_MAX; i++)
        if (tasks[i].state != P_FREE && tasks[i].con == 0 &&
            tasks[i].state != P_ZOMBIE && tasks[i].mm)
            end_group(&tasks[i], 137, 0);
    for (int i = 0; i < TASK_MAX; i++)
        if (tasks[i].state == P_ZOMBIE && !tasks[i].con)
            tasks[i].state = P_FREE;
    struct tty *y = tty_for(con, 0);
    if (y)
        y->con = 0;
}

int proc_kill(int pid)
{
    struct task *ld = leader(pid);
    if (!ld || ld->state == P_ZOMBIE)
        return -1;
    if (ld->con) {
        term_target(ld->con);
        term_puts("\n");
    }
    end_group(ld, 137, ld->top ? "Ended by the Task Manager" : 0);
    return 0;
}

int proc_list(struct proc_info *out, int max)
{
    int n = 0;
    for (int i = 0; i < TASK_MAX && n < max; i++) {
        struct task *t = &tasks[i];
        if (t->state == P_FREE || t->state == P_ZOMBIE || t->tid != t->tgid)
            continue;
        out[n].pid = t->tid;
        out[n].state = t->state;
        cpy(out[n].name, t->name, sizeof out[n].name);
        out[n].pages = t->mm ? vm_pages(t->mm->cr3) : 0;
        out[n].ticks = 0;
        out[n].threads = 0;
        for (int j = 0; j < TASK_MAX; j++)
            if (tasks[j].state != P_FREE && tasks[j].state != P_ZOMBIE &&
                tasks[j].tgid == t->tgid) {
                out[n].threads++;
                out[n].ticks += tasks[j].ticks;
                if (tasks[j].state == P_READY)
                    out[n].state = P_READY;
            }
        n++;
    }
    return n;
}
