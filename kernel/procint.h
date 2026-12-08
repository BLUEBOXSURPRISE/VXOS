#ifndef VXOS_PROCINT_H
#define VXOS_PROCINT_H

// proc.c + sys.c internals: one process

#include "proc.h"
#include "path.h"

#define PROC_FDS     16
#define PROC_IN      1024
#define PROC_EDIT    256
#define STACK_TOP    0x00007FFFFFFFF000ull
#define STACK_SIZE   (1024 * 1024)
#define MMAP_TOP     0x00007F0000000000ull

struct pfile {
    uint8_t used, writing, append, is_dir;
    char path[PATH_MAX];
    uint32_t off;
    char *wbuf;                         // writing: the new contents
    uint32_t wlen, wcap;
    uint32_t dir_pos;                   // getdents: next entry
};

struct proc {
    enum proc_state state;
    int pid;
    char name[32];
    struct regs regs;                   // where it was when it last stopped
    uint64_t cr3, fs_base;
    uint64_t brk_start, brk, mmap_top;
    struct console *con;
    char in[PROC_IN];                   // typed lines waiting for read()
    int in_n, eof;
    char ed[PROC_EDIT];                 // the line being typed (echoed)
    int ed_n;
    struct pfile fd[PROC_FDS];
    uint64_t wake_ms;
    uint64_t ticks;
    char cwd[PATH_MAX];
    int said_nosys;
};

extern struct proc procs[PROC_MAX];
extern struct proc *cur;                // the one running right now

void proc_block(struct regs *r, enum proc_state st, int restart);
void proc_exit(int code);
void proc_out(struct proc *p, const char *s, uint64_t n);
void syscall_dispatch(struct regs *r);

#endif
