#ifndef VXOS_SOCK_H
#define VXOS_SOCK_H

#include <stdint.h>

// Sockets for programs: TCP connections and UDP, many at once, on top of
// the VXOS network stack (net.c). Everything is non-blocking inside; the
// system calls (sys.c) wait by sleeping the program until something
// changes. IPv4 only for now.

#define SK_TCP 1
#define SK_UDP 2

struct sock;

void sock_init(void);
struct sock *sock_new(int type);
void sock_close(struct sock *s);         // last reference gone
int  sock_connect(struct sock *s, uint32_t ip, uint16_t port);   // 0 / -errno
int  sock_bind(struct sock *s, uint16_t port);
int  sock_state(struct sock *s);         // 0 connecting, 1 open, -errno failed
int  sock_send(struct sock *s, const uint8_t *d, uint32_t n);    // bytes / -errno / 0 = full
int  sock_recv(struct sock *s, uint8_t *d, uint32_t n);          // bytes, 0 = end, -11 = none yet
int  sock_sendto(struct sock *s, const uint8_t *d, uint32_t n, uint32_t ip,
                 uint16_t port);
int  sock_recvfrom(struct sock *s, uint8_t *d, uint32_t n, uint32_t *ip,
                   uint16_t *port);
int  sock_readable(struct sock *s);
int  sock_writable(struct sock *s);
int  sock_error(struct sock *s, int clear);
void sock_names(struct sock *s, uint32_t *lip, uint16_t *lport,
                uint32_t *rip, uint16_t *rport);
void sock_shutdown(struct sock *s);
void sock_poll(void);                    // desktop loop: timers, arrivals
int  sock_active(void);                  // any open sockets?

#endif
