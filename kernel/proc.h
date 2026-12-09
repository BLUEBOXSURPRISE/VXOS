#ifndef VXOS_PROC_H
#define VXOS_PROC_H

#include <stdint.h>
#include "term.h"
#include "cpu.h"

// Programs: ELF executables running in ring 3, each in its own address
// space, talking to TaskBoard through the Linux system-call interface
// (same numbers, same registers) -- so the same binary runs on Linux and
// on VXOS. A program belongs to the Shell window that started it: its
// output prints there, its keyboard input comes from there.
//
// Scheduling is simple and keeps the desktop smooth: the desktop loop
// gives each ready program a slice, and the timer takes the CPU back at
// the next tick (10 ms) -- a program stuck in a loop can't freeze VXOS.

enum proc_state { P_FREE, P_READY, P_BLOCKED, P_SLEEP, P_ZOMBIE };

struct proc_info {                       // for the Task Manager
    int pid;
    int threads;
    enum proc_state state;
    char name[32];
    uint64_t pages;                     // memory in 4 KiB pages
    uint64_t ticks;                     // CPU time, 10 ms each
};

void proc_init(void);
int  proc_spawn(const char *path, int argc, const char *const *argv,
                struct console *con, char *err, int errmax);   // pid, -1 = no
int  proc_schedule(void);               // desktop loop: run ready programs
int  proc_busy(void);                   // something wants the CPU right now
void proc_net_poll(void);               // programs' sockets: take in packets
int  proc_attached(struct console *con);// a program owns this window
void proc_console_key(struct console *con, char c);
void proc_kill_console(struct console *con);
int  proc_kill(int pid);
int  proc_list(struct proc_info *out, int max);

// from the interrupt / system-call paths (ring 3 was running)
void proc_preempt(struct regs *r);
void proc_fault(struct regs *r);
int  proc_page_fault(struct regs *r);
void sys_trace(int on);                 // strace (debug): calls to the serial port    // 1 = a lazy page was filled in

#endif
