#ifndef VXOS_PROCINT_H
#define VXOS_PROCINT_H

// proc.c + sys.c internals.
//
// A task is one thread. Tasks of a process share its address space (mm)
// and its open files (fdt); fork copies both, clone(CLONE_VM) shares
// them. An open file (ofile) can be shared too (dup, fork), like Linux's
// open file descriptions. Keyboard input belongs to the Shell window
// (tty), so every program in it reads from the same line buffer.

#include "proc.h"
#include "path.h"

#define TASK_MAX     48
#define PROC_FDS     64
#define MAX_VMAS     192
#define TTY_MAX      8
#define TTY_IN       2048
#define TTY_EDIT     256
#define PIPE_BUF_SZ  16384
#define EPOLL_MAX    64
#define STACK_TOP    0x00007FFFFFFFF000ull
#define STACK_SIZE   (8ull * 1024 * 1024)   // reserved
#define STACK_EAGER  (256ull * 1024)        // touched up front
#define MMAP_TOP     0x00007F0000000000ull

#define PROT_R 1
#define PROT_W 2
#define PROT_X 4

struct vma { uint64_t start, end; int prot; };

struct mm {
    int refs;
    uint64_t cr3;
    uint64_t brk_start, brk, mmap_top;
    struct vma v[MAX_VMAS];
    int nv;
};

enum ftype { F_CONSOLE, F_FILE, F_DIR, F_PIPE_R, F_PIPE_W, F_EPOLL, F_SOCKET,
             F_EVENTFD, F_NULL, F_ZERO, F_RANDOM };

struct pipe {
    char buf[PIPE_BUF_SZ];
    uint32_t head, len;
    int readers, writers;
};

struct epitem { int fd; uint32_t events; uint64_t data; };
struct epoll { struct epitem it[EPOLL_MAX]; int n; };

struct ofile {
    int refs;
    enum ftype type;
    int flags;                          // open flags (O_NONBLOCK, O_APPEND)
    char path[PATH_MAX];
    uint32_t off;
    int writing;
    char *wbuf;
    uint32_t wlen, wcap;
    uint32_t dir_pos;
    struct pipe *pipe;
    struct epoll *ep;
    struct sock *sk;
    uint64_t count;                     // eventfd
    int semaphore;
};

struct fdt {
    int refs;
    struct ofile *fd[PROC_FDS];
};

struct tty {
    struct console *con;
    uint8_t termios[36];                // the Linux kernel's struct termios
    char in[TTY_IN];
    int in_n, eof;
    char ed[TTY_EDIT];
    int ed_n;
};

enum blk { B_NONE, B_IO, B_FUTEX };

struct task {
    enum proc_state state;
    int tid, tgid, ppid;
    char name[32];
    struct regs regs;
    uint8_t fpu[512] __attribute__((aligned(16)));
    uint64_t fs_base;
    struct mm *mm;
    struct fdt *files;
    struct console *con;
    char cwd[PATH_MAX];
    uint64_t ticks;
    // blocking
    enum blk why;
    uint64_t wake_ms;                   // 0 = no timeout
    int64_t timeout_ret;                // what the call returns on timeout
    uint64_t deadline;                  // B_IO restarts: absolute end, 0 = none
    uint64_t futex_addr;
    // threads
    uint64_t clear_tid;                 // CLONE_CHILD_CLEARTID
    // the process (kept on the group leader)
    int exit_code, zombie, reaped, top;
    int said_nosys;
};

extern struct task tasks[TASK_MAX];
extern struct task *cur;                // the one running right now

// proc.c
void proc_block(struct regs *r, enum proc_state st, int restart);
void proc_exit_task(int code);          // exit (this thread)
void proc_exit_group(int code);         // exit_group (the whole program)
void proc_out(struct task *t, const char *s, uint64_t n);
void wake_io(void);                     // something changed: recheck waits
int  vma_set(struct mm *m, uint64_t start, uint64_t end, int prot);
void vma_unmap(struct mm *m, uint64_t start, uint64_t end);
struct tty *tty_for(struct console *con, int make);
void tty_defaults(struct tty *y);
int  tty_raw(struct tty *y);            // 1 = no line editing (ICANON off)
int64_t task_clone(struct regs *r, uint64_t flags, uint64_t stack,
                   uint64_t ptid, uint64_t ctid, uint64_t tls);
int64_t task_exec(struct regs *r, const char *path, uint64_t uargv,
                  uint64_t uenvp);
int64_t task_wait(struct regs *r, int64_t pid, uint64_t ustatus, int64_t opts);
int64_t futex_wait(struct regs *r, uint64_t uaddr, uint32_t val, uint64_t uts);
int64_t futex_wake(uint64_t uaddr, int n);
struct ofile *ofile_new(enum ftype t);
void ofile_put(struct ofile *f);
void syscall_dispatch(struct regs *r);

#endif
