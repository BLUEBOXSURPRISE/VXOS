#include "vx.h"
#include <stdarg.h>

int main(int argc, char **argv);

long vx_syscall(long n, long a, long b, long c, long d, long e, long f)
{
    long ret;
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    __asm__ volatile ("syscall"
                      : "=a"(ret)
                      : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                      : "rcx", "r11", "memory");
    return ret;
}

void __vx_start(long *sp)
{
    int argc = (int)sp[0];
    char **argv = (char **)(sp + 1);
    exit(main(argc, argv));
}

ssize_t read(int fd, void *buf, size_t n) { return vx_syscall(0, fd, (long)buf, (long)n, 0, 0, 0); }
ssize_t write(int fd, const void *buf, size_t n) { return vx_syscall(1, fd, (long)buf, (long)n, 0, 0, 0); }
int open(const char *p, int fl, int mode) { return (int)vx_syscall(2, (long)p, fl, mode, 0, 0, 0); }
int close(int fd) { return (int)vx_syscall(3, fd, 0, 0, 0, 0, 0); }
int getpid(void) { return (int)vx_syscall(39, 0, 0, 0, 0, 0, 0); }
long getdents64(int fd, void *buf, size_t n) { return vx_syscall(217, fd, (long)buf, (long)n, 0, 0, 0); }

void exit(int code)
{
    vx_syscall(231, code, 0, 0, 0, 0, 0);
    for (;;)
        ;
}

static char *heap_end;

void *sbrk(long n)
{
    if (!heap_end)
        heap_end = (char *)vx_syscall(12, 0, 0, 0, 0, 0, 0);
    char *old = heap_end;
    char *want = heap_end + n;
    char *got = (char *)vx_syscall(12, (long)want, 0, 0, 0, 0, 0);
    if (got < want)
        return (void *)-1;
    heap_end = want;
    return old;
}

void *malloc(size_t n)
{
    void *p = sbrk((long)((n + 15) & ~15ul));
    return p == (void *)-1 ? 0 : p;
}

void sleep_ms(long ms)
{
    long ts[2] = { ms / 1000, (ms % 1000) * 1000000 };
    vx_syscall(35, (long)ts, 0, 0, 0, 0, 0);
}

long now_ms(void)
{
    long ts[2];
    vx_syscall(228, 1, (long)ts, 0, 0, 0, 0);
    return ts[0] * 1000 + ts[1] / 1000000;
}

size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

void *memcpy(void *d, const void *s, size_t n)
{
    char *dd = d;
    const char *ss = s;
    while (n--) *dd++ = *ss++;
    return d;
}

void *memset(void *d, int c, size_t n)
{
    char *dd = d;
    while (n--) *dd++ = (char)c;
    return d;
}

int atoi(const char *s)
{
    int v = 0, neg = 0;
    while (*s == ' ') s++;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return neg ? -v : v;
}

// --- printf (enough for programs: %d %i %u %x %s %c %p %ld %lu %lx %%) ----

static char obuf[512];
static int on;

static void flush(void)
{
    if (on) write(1, obuf, (size_t)on);
    on = 0;
}

static void outc(char c)
{
    obuf[on++] = c;
    if (on == (int)sizeof obuf || c == '\n')
        flush();
}

static void outs(const char *s, int pad)
{
    int n = (int)strlen(s);
    for (int i = n; i < pad; i++) outc(' ');
    while (*s) outc(*s++);
}

static void outnum(unsigned long v, int base, int neg, int pad, char padc)
{
    char t[24];
    int n = 0;
    do { t[n++] = "0123456789abcdef"[v % (unsigned)base]; v /= (unsigned)base; } while (v);
    if (neg) t[n++] = '-';
    for (int i = n; i < pad; i++) outc(padc);
    while (n) outc(t[--n]);
}

int printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') { outc(*p); continue; }
        p++;
        char padc = ' ';
        int pad = 0, lng = 0;
        if (*p == '0') { padc = '0'; p++; }
        while (*p >= '0' && *p <= '9') pad = pad * 10 + (*p++ - '0');
        while (*p == 'l') { lng = 1; p++; }
        switch (*p) {
        case 'd': case 'i': {
            long v = lng ? va_arg(ap, long) : va_arg(ap, int);
            outnum(v < 0 ? (unsigned long)-v : (unsigned long)v, 10, v < 0, pad, padc);
            break;
        }
        case 'u': outnum(lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned), 10, 0, pad, padc); break;
        case 'x': outnum(lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned), 16, 0, pad, padc); break;
        case 'p': outs("0x", 0); outnum((unsigned long)va_arg(ap, void *), 16, 0, pad, padc); break;
        case 's': { const char *s = va_arg(ap, const char *); outs(s ? s : "(null)", pad); break; }
        case 'c': outc((char)va_arg(ap, int)); break;
        case '%': outc('%'); break;
        default: outc('%'); outc(*p); break;
        }
    }
    va_end(ap);
    flush();
    return 0;
}

int puts(const char *s)
{
    while (*s) outc(*s++);
    outc('\n');
    return 0;
}

int getline_vx(char *buf, int max)
{
    int n = 0;
    while (n < max - 1) {
        char c;
        if (read(0, &c, 1) <= 0)
            break;
        if (c == '\n')
            break;
        buf[n++] = c;
    }
    buf[n] = 0;
    return n;
}
