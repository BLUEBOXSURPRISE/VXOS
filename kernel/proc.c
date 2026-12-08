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

struct proc procs[PROC_MAX];
struct proc *cur;
static struct kctx desk;                // the desktop loop, waiting for us
static int next_pid = 1;
static int rr;                          // round robin

// --- ELF (the format Linux programs come in) --------------------------------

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

#define AT_NULL 0
#define AT_PHDR 3
#define AT_PHENT 4
#define AT_PHNUM 5
#define AT_PAGESZ 6
#define AT_BASE 7
#define AT_ENTRY 9
#define AT_UID 11
#define AT_EUID 12
#define AT_GID 13
#define AT_EGID 14
#define AT_PLATFORM 15
#define AT_HWCAP 16
#define AT_CLKTCK 17
#define AT_SECURE 23
#define AT_RANDOM 25
#define AT_EXECFN 31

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

static void fail(char *err, int max, const char *why)
{
    if (err)
        cpy(err, why, max);
}

void proc_init(void)
{
    for (int i = 0; i < PROC_MAX; i++)
        procs[i].state = P_FREE;
}

// build what a Linux program expects on its stack at _start:
// argc, argv..., 0, envp..., 0, auxv pairs, AT_NULL -- strings above
static int build_stack(struct proc *p, int argc, const char *const *argv,
                       uint64_t phdr, uint64_t phnum, uint64_t entry,
                       uint64_t *rsp_out)
{
    static const char *const envp[] = {
        "PATH=/bin", "HOME=/", "TERM=vxos", "USER=vxos", "PWD=/", 0,
    };
    int envc = 0;
    while (envp[envc])
        envc++;
    if (argc > 32)
        argc = 32;
    uint64_t sp = STACK_TOP;
    uint64_t argp[33], envpp[8];
    // strings
    for (int i = envc - 1; i >= 0; i--) {
        int n = slen(envp[i]) + 1;
        sp -= (uint64_t)n;
        if (vm_copy_out(p->cr3, sp, envp[i], (uint64_t)n)) return -1;
        envpp[i] = sp;
    }
    for (int i = argc - 1; i >= 0; i--) {
        int n = slen(argv[i]) + 1;
        sp -= (uint64_t)n;
        if (vm_copy_out(p->cr3, sp, argv[i], (uint64_t)n)) return -1;
        argp[i] = sp;
    }
    const char *plat = "x86_64";
    sp -= 7;
    vm_copy_out(p->cr3, sp, plat, 7);
    uint64_t plat_at = sp;
    uint8_t rnd[16];
    rand_bytes(rnd, sizeof rnd);
    sp -= 16;
    vm_copy_out(p->cr3, sp, rnd, 16);
    uint64_t rnd_at = sp;

    uint64_t aux[] = {
        AT_PHDR, phdr, AT_PHENT, sizeof(struct phdr), AT_PHNUM, phnum,
        AT_PAGESZ, 4096, AT_BASE, 0, AT_ENTRY, entry, AT_UID, 0, AT_EUID, 0,
        AT_GID, 0, AT_EGID, 0, AT_PLATFORM, plat_at, AT_HWCAP, 0,
        AT_CLKTCK, 100, AT_SECURE, 0, AT_RANDOM, rnd_at,
        AT_EXECFN, argc ? argp[0] : 0, AT_NULL, 0,
    };
    int naux = (int)(sizeof aux / sizeof aux[0]);
    int words = 1 + argc + 1 + envc + 1 + naux;
    sp &= ~15ull;
    sp -= (uint64_t)words * 8;
    sp &= ~15ull;                        // rsp % 16 == 0 at _start
    uint64_t v[1 + 33 + 1 + 8 + 1 + 40];
    int k = 0;
    v[k++] = (uint64_t)argc;
    for (int i = 0; i < argc; i++) v[k++] = argp[i];
    v[k++] = 0;
    for (int i = 0; i < envc; i++) v[k++] = envpp[i];
    v[k++] = 0;
    for (int i = 0; i < naux; i++) v[k++] = aux[i];
    if (vm_copy_out(p->cr3, sp, v, (uint64_t)k * 8))
        return -1;
    *rsp_out = sp;
    return 0;
}

static void free_proc(struct proc *p)
{
    for (int i = 0; i < PROC_FDS; i++)
        if (p->fd[i].used && p->fd[i].wbuf) {
            kfree(p->fd[i].wbuf);
            p->fd[i].wbuf = 0;
        }
    vm_destroy(p->cr3);
    p->cr3 = 0;
    p->state = P_FREE;
}

int proc_spawn(const char *path, int argc, const char *const *argv,
               struct console *con, char *err, int errmax)
{
    uint32_t size = 0;
    const uint8_t *f = (const uint8_t *)files_read(path, &size);
    if (!f) { fail(err, errmax, "no such program"); return -1; }
    const struct ehdr *eh = (const struct ehdr *)f;
    if (size < sizeof *eh || f[0] != 0x7F || f[1] != 'E' || f[2] != 'L' ||
        f[3] != 'F') {
        fail(err, errmax, "not a program (no ELF header)");
        return -1;
    }
    if (f[4] != 2 || eh->machine != 62) {
        fail(err, errmax, "not a 64-bit x86 program");
        return -1;
    }
    if (eh->type != ET_EXEC && eh->type != ET_DYN) {
        fail(err, errmax, "not an executable");
        return -1;
    }
    if (eh->phoff + (uint64_t)eh->phnum * sizeof(struct phdr) > size) {
        fail(err, errmax, "broken program headers");
        return -1;
    }
    const struct phdr *ph = (const struct phdr *)(f + eh->phoff);
    for (int i = 0; i < eh->phnum; i++)
        if (ph[i].type == PT_INTERP) {
            fail(err, errmax, "needs shared libraries (dynamic linking): "
                              "build it with -static");
            return -1;
        }

    struct proc *p = 0;
    for (int i = 0; i < PROC_MAX; i++)
        if (procs[i].state == P_FREE) { p = &procs[i]; break; }
    if (!p) { fail(err, errmax, "too many programs running"); return -1; }
    for (uint32_t i = 0; i < sizeof *p; i++)
        ((uint8_t *)p)[i] = 0;
    p->cr3 = vm_create();
    if (!p->cr3) { fail(err, errmax, "out of memory"); return -1; }

    uint64_t base = eh->type == ET_DYN ? PIE_BASE : 0;
    uint64_t top = 0, phdr_at = 0;
    for (int i = 0; i < eh->phnum; i++) {
        const struct phdr *s = &ph[i];
        if (s->type == PT_PHDR)
            phdr_at = s->vaddr + base;
        if (s->type != PT_LOAD || !s->memsz)
            continue;
        uint64_t va = s->vaddr + base;
        if (va < VM_USER_LO || s->offset + s->filesz > size ||
            vm_alloc(p->cr3, va, s->memsz) != 0 ||
            vm_copy_out(p->cr3, va, f + s->offset, s->filesz) != 0) {
            free_proc(p);
            fail(err, errmax, va < VM_USER_LO ? "wants memory the kernel uses"
                                              : "out of memory loading it");
            return -1;
        }
        if (!phdr_at && eh->phoff >= s->offset &&
            eh->phoff < s->offset + s->filesz)
            phdr_at = va + (eh->phoff - s->offset);
        if (va + s->memsz > top)
            top = va + s->memsz;
    }
    if (vm_alloc(p->cr3, STACK_TOP - STACK_SIZE, STACK_SIZE) != 0) {
        free_proc(p);
        fail(err, errmax, "out of memory for its stack");
        return -1;
    }
    uint64_t entry = eh->entry + base, rsp;
    if (build_stack(p, argc, argv, phdr_at, eh->phnum, entry, &rsp) != 0) {
        free_proc(p);
        fail(err, errmax, "couldn't set up its stack");
        return -1;
    }
    p->brk_start = p->brk = (top + 4095) & ~4095ull;
    p->mmap_top = MMAP_TOP;
    p->regs.rip = entry;
    p->regs.cs = SEL_UCODE;
    p->regs.ss = SEL_UDATA;
    p->regs.rflags = 0x202;              // interrupts on
    p->regs.rsp = rsp;
    p->con = con;
    p->pid = next_pid++;
    cpy(p->name, path_basename(path), sizeof p->name);
    cpy(p->cwd, "/", PATH_MAX);
    for (int i = 0; i < 3; i++)          // stdin / stdout / stderr
        p->fd[i].used = 1;
    p->state = P_READY;
    return p->pid;
}

// --- running -------------------------------------------------------------------

static void leave(void)
{
    cur = 0;
    kctx_restore(&desk, 1);
}

int proc_schedule(void)
{
    uint64_t now = timer_uptime_ms();
    for (int i = 0; i < PROC_MAX; i++)
        if (procs[i].state == P_SLEEP && now >= procs[i].wake_ms)
            procs[i].state = P_READY;
    struct proc *p = 0;
    for (int k = 1; k <= PROC_MAX; k++) {
        struct proc *q = &procs[(rr + k) % PROC_MAX];
        if (q->state == P_READY) {
            p = q;
            rr = (int)(q - procs);
            break;
        }
    }
    if (!p)
        return 0;
    __asm__ volatile ("cli");
    cur = p;
    cpu_set_user_cr3(p->cr3);
    cpu_set_fs_base(p->fs_base);
    if (kctx_save(&desk) == 0)
        enter_user(&p->regs);
    // back from the program (its slice ended, it blocked, or it finished)
    cur = 0;
    cpu_set_user_cr3(cpu_kernel_cr3());
    __asm__ volatile ("sti");
    return 1;
}

int proc_busy(void)
{
    for (int i = 0; i < PROC_MAX; i++)
        if (procs[i].state == P_READY)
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

void proc_out(struct proc *p, const char *s, uint64_t n)
{
    if (!p->con)
        return;                          // its window is gone: drop it
    term_target(p->con);
    for (uint64_t i = 0; i < n; i++)
        term_putc(s[i]);
}

static void finish(struct proc *p, int code, const char *why)
{
    struct console *con = p->con;
    // files a program wrote are saved as it ends, closed or not
    for (int i = 3; i < PROC_FDS; i++)
        if (p->fd[i].used && p->fd[i].writing && p->fd[i].wbuf) {
            ramfs_write(p->fd[i].path, p->fd[i].wbuf, p->fd[i].wlen);
            store_flush();
        }
    free_proc(p);
    if (con)
        shell_proc_done(con, code, why);
}

void proc_exit(int code)
{
    struct proc *p = cur;
    finish(p, code, 0);
    leave();
}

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

void proc_fault(struct regs *r)
{
    if (!cur)
        return;
    static char why[96];
    char a[20], b[20];
    hex(b, r->rip);
    why[0] = 0;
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
    struct proc *p = cur;
    finish(p, 139, why);
    leave();
}

// --- the window it belongs to ----------------------------------------------------

static struct proc *for_con(struct console *con)
{
    for (int i = 0; i < PROC_MAX; i++)
        if (procs[i].state != P_FREE && procs[i].con == con)
            return &procs[i];
    return 0;
}

int proc_attached(struct console *con)
{
    return con && for_con(con) != 0;
}

static void wake_reader(struct proc *p)
{
    if (p->state == P_READ)
        p->state = P_READY;
}

void proc_console_key(struct console *con, char c)
{
    struct proc *p = for_con(con);
    if (!p)
        return;
    term_target(con);
    if (c == KEY_CTRL('c')) {
        term_puts("^C\n");
        finish(p, 130, 0);
        return;
    }
    if (c == KEY_CTRL('d')) {            // end of input
        if (p->ed_n && p->in_n + p->ed_n < PROC_IN) {
            for (int i = 0; i < p->ed_n; i++) p->in[p->in_n++] = p->ed[i];
            p->ed_n = 0;
        } else
            p->eof = 1;
        wake_reader(p);
        return;
    }
    if (c == '\n') {
        term_putc('\n');
        if (p->in_n + p->ed_n + 1 <= PROC_IN) {
            for (int i = 0; i < p->ed_n; i++) p->in[p->in_n++] = p->ed[i];
            p->in[p->in_n++] = '\n';
        }
        p->ed_n = 0;
        wake_reader(p);
        return;
    }
    if (c == '\b') {
        if (p->ed_n) {
            p->ed_n--;
            term_puts("\b \b");
        }
        return;
    }
    if (c >= 32 && c < 127 && p->ed_n < PROC_EDIT - 1) {
        p->ed[p->ed_n++] = c;
        term_putc(c);
    }
}

void proc_kill_console(struct console *con)
{
    struct proc *p;
    while ((p = for_con(con)) != 0) {
        p->con = 0;                      // the window is closing: no prompt
        free_proc(p);
    }
}

int proc_kill(int pid)
{
    for (int i = 0; i < PROC_MAX; i++)
        if (procs[i].state != P_FREE && procs[i].pid == pid) {
            if (procs[i].con) {
                term_target(procs[i].con);
                term_puts("\n");
            }
            finish(&procs[i], 137, "Ended by the Task Manager");
            return 0;
        }
    return -1;
}

int proc_list(struct proc_info *out, int max)
{
    int n = 0;
    for (int i = 0; i < PROC_MAX && n < max; i++)
        if (procs[i].state != P_FREE) {
            out[n].pid = procs[i].pid;
            out[n].state = procs[i].state;
            cpy(out[n].name, procs[i].name, sizeof out[n].name);
            out[n].pages = vm_pages(procs[i].cr3);
            out[n].ticks = procs[i].ticks;
            n++;
        }
    return n;
}
