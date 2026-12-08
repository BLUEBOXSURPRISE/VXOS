#ifndef VX_H
#define VX_H

// vx: the tiny C library for VXOS programs. Every function talks to the
// kernel with the Linux x86-64 system calls, so a program built with it
// is a normal static Linux executable too -- it runs on both.

typedef unsigned long size_t;
typedef long ssize_t;

long   vx_syscall(long n, long a, long b, long c, long d, long e, long f);
ssize_t read(int fd, void *buf, size_t n);
ssize_t write(int fd, const void *buf, size_t n);
int    open(const char *path, int flags, int mode);
int    close(int fd);
void   exit(int code) __attribute__((noreturn));
int    getpid(void);
long   getdents64(int fd, void *buf, size_t n);
void  *sbrk(long n);
void  *malloc(size_t n);
void   sleep_ms(long ms);
long   now_ms(void);                    // since boot (CLOCK_MONOTONIC)

size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
void  *memcpy(void *d, const void *s, size_t n);
void  *memset(void *d, int c, size_t n);
int    atoi(const char *s);

int    printf(const char *fmt, ...);
int    puts(const char *s);
int    getline_vx(char *buf, int max);  // a typed line, without the newline

#define O_RDONLY    0
#define O_WRONLY    1
#define O_CREAT     0x40
#define O_TRUNC     0x200
#define O_DIRECTORY 0x10000

#endif
