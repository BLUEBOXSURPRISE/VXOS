#include "sock.h"
#include "net.h"
#include "heap.h"
#include "timer.h"

// TCP the simple way, enough for HTTPS clients: an active open (SYN,
// resent until answered), data sent as it's written (kept until it is
// acknowledged, and sent again if not), received data in a ring that sets
// the window we advertise, FIN both ways, RST = reset.

#define SOCK_MAX   32
#define RX_RING    (128 * 1024)
#define TX_RING    (64 * 1024)
#define MSS        1400
#define UDP_Q      16
#define RTO_MS     700
#define SYN_TRIES  6
#define EPHEMERAL  49152

#define FIN 0x01
#define SYN 0x02
#define RST 0x04
#define PSH 0x08
#define ACK 0x10

enum tstate { T_CLOSED, T_SYN_SENT, T_OPEN, T_FIN_WAIT, T_DONE };

struct dgram { uint32_t ip; uint16_t port, len; uint8_t data[1472]; };

struct sock {
    int used, type;
    enum tstate st;
    int err;                            // -errno once it failed
    uint32_t rip;
    uint16_t rport, lport;
    // TCP
    uint32_t iss, snd_una, snd_nxt, rcv_nxt;
    uint32_t peer_win;
    uint8_t *rx;                        // received, not read yet
    uint32_t rx_head, rx_len;
    uint8_t *tx;                        // sent, not acknowledged yet
    uint32_t tx_len;
    int peer_fin, fin_sent;
    uint64_t last_send_ms;
    int tries;
    int win_closed;                     // we advertised a tiny window
    // UDP
    struct dgram *q;
    int qn;
};

static struct sock socks[SOCK_MAX];
static uint16_t next_port = EPHEMERAL;

static uint16_t rd16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint16_t port_new(void)
{
    for (int tries = 0; tries < 16384; tries++) {
        uint16_t p = next_port++;
        if (next_port < EPHEMERAL) next_port = EPHEMERAL;
        int used = 0;
        for (int i = 0; i < SOCK_MAX; i++)
            if (socks[i].used && socks[i].lport == p) used = 1;
        if (!used)
            return p;
    }
    return 0;
}

static uint16_t sum_words(uint32_t sum, const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i + 1 < n; i += 2)
        sum += (uint32_t)p[i] << 8 | p[i + 1];
    if (n & 1)
        sum += (uint32_t)p[n - 1] << 8;
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)sum;
}

static uint16_t l4_csum(uint8_t proto, uint32_t dst, const uint8_t *hdr,
                        uint32_t hl, const uint8_t *data, uint32_t dl)
{
    uint32_t src = net_local_ip();
    uint32_t sum = (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) +
                   proto + hl + dl;
    sum = sum_words(sum, hdr, hl);
    sum = sum_words(sum, data, dl);
    return (uint16_t)~sum;
}

static uint32_t rx_free(struct sock *s) { return RX_RING - s->rx_len; }

static void tcp_out(struct sock *s, uint8_t flags, uint32_t seq,
                    const uint8_t *data, uint32_t len)
{
    uint8_t h[20];
    uint32_t win = rx_free(s);
    if (win > 65535) win = 65535;
    h[0] = (uint8_t)(s->lport >> 8); h[1] = (uint8_t)s->lport;
    h[2] = (uint8_t)(s->rport >> 8); h[3] = (uint8_t)s->rport;
    h[4] = (uint8_t)(seq >> 24); h[5] = (uint8_t)(seq >> 16);
    h[6] = (uint8_t)(seq >> 8); h[7] = (uint8_t)seq;
    uint32_t ack = (flags & ACK) ? s->rcv_nxt : 0;
    h[8] = (uint8_t)(ack >> 24); h[9] = (uint8_t)(ack >> 16);
    h[10] = (uint8_t)(ack >> 8); h[11] = (uint8_t)ack;
    h[12] = 5 << 4;
    h[13] = flags;
    h[14] = (uint8_t)(win >> 8); h[15] = (uint8_t)win;
    h[16] = h[17] = h[18] = h[19] = 0;
    uint16_t c = l4_csum(6, s->rip, h, 20, data, len);
    h[16] = (uint8_t)(c >> 8); h[17] = (uint8_t)c;
    net_ip_send(h, 20, data, len, s->rip, 6);
    s->win_closed = win < MSS;
}

static void send_ack(struct sock *s)
{
    tcp_out(s, ACK, s->snd_nxt, 0, 0);
}

// send what the peer has room for, from what's waiting in tx
static void tcp_push(struct sock *s)
{
    if (s->st != T_OPEN && s->st != T_FIN_WAIT)
        return;
    uint32_t inflight = s->snd_nxt - s->snd_una;
    while (inflight < s->tx_len && inflight < s->peer_win) {
        uint32_t n = s->tx_len - inflight;
        if (n > MSS) n = MSS;
        if (n > s->peer_win - inflight) n = s->peer_win - inflight;
        if (!n) break;
        tcp_out(s, ACK | PSH, s->snd_una + inflight, s->tx + inflight, n);
        inflight += n;
        s->snd_nxt = s->snd_una + inflight;
        s->last_send_ms = timer_uptime_ms();
    }
}

void sock_init(void)
{
    for (int i = 0; i < SOCK_MAX; i++)
        socks[i].used = 0;
}

struct sock *sock_new(int type)
{
    for (int i = 0; i < SOCK_MAX; i++)
        if (!socks[i].used) {
            struct sock *s = &socks[i];
            for (uint32_t k = 0; k < sizeof *s; k++) ((uint8_t *)s)[k] = 0;
            s->used = 1;
            s->type = type;
            if (type == SK_TCP) {
                s->rx = kmalloc(RX_RING);
                s->tx = kmalloc(TX_RING);
                if (!s->rx || !s->tx) {
                    if (s->rx) kfree(s->rx);
                    if (s->tx) kfree(s->tx);
                    s->used = 0;
                    return 0;
                }
            } else {
                s->q = kmalloc(sizeof(struct dgram) * UDP_Q);
                if (!s->q) { s->used = 0; return 0; }
            }
            return s;
        }
    return 0;
}

static void sock_free(struct sock *s)
{
    if (s->rx) kfree(s->rx);
    if (s->tx) kfree(s->tx);
    if (s->q) kfree(s->q);
    s->rx = s->tx = 0;
    s->q = 0;
    s->lport = 0;
    s->used = 0;
}

void sock_close(struct sock *s)
{
    if (s->type == SK_TCP && (s->st == T_OPEN || s->st == T_SYN_SENT)) {
        if (s->st == T_OPEN && !s->fin_sent) {
            tcp_push(s);
            tcp_out(s, FIN | ACK, s->snd_nxt, 0, 0);
            s->snd_nxt++;
            s->fin_sent = 1;
        }
        // the slot lingers briefly so the peer's FIN/ACKs aren't answered
        // with resets; sock_poll frees it
        s->st = T_DONE;
        s->last_send_ms = timer_uptime_ms();
        s->used = 2;                     // closing: no owner any more
        return;
    }
    sock_free(s);
}

int sock_connect(struct sock *s, uint32_t ip, uint16_t port)
{
    s->rip = ip;
    s->rport = port;
    if (!s->lport)
        s->lport = port_new();
    if (s->type == SK_UDP)
        return 0;
    if (!net_up())
        return -101;                     // ENETUNREACH
    s->iss = (uint32_t)timer_uptime_ms() * 2654435761u;
    s->snd_una = s->iss;
    s->snd_nxt = s->iss + 1;
    s->st = T_SYN_SENT;
    s->tries = 1;
    s->peer_win = MSS;
    tcp_out(s, SYN, s->iss, 0, 0);
    s->last_send_ms = timer_uptime_ms();
    return 0;
}

int sock_bind(struct sock *s, uint16_t port)
{
    s->lport = port ? port : port_new();
    return 0;
}

int sock_state(struct sock *s)
{
    if (s->err) return s->err;
    if (s->type == SK_UDP) return 1;
    return s->st == T_SYN_SENT ? 0 : 1;
}

int sock_send(struct sock *s, const uint8_t *d, uint32_t n)
{
    if (s->err) return s->err;
    if (s->type == SK_UDP)
        return sock_sendto(s, d, n, s->rip, s->rport);
    if (s->st == T_SYN_SENT) return 0;
    if (s->st != T_OPEN || s->fin_sent) return -32;         // EPIPE
    uint32_t room = TX_RING - s->tx_len;
    if (n > room) n = room;
    for (uint32_t i = 0; i < n; i++) s->tx[s->tx_len + i] = d[i];
    s->tx_len += n;
    tcp_push(s);
    return (int)n;
}

int sock_recv(struct sock *s, uint8_t *d, uint32_t n)
{
    if (s->type == SK_UDP) {
        uint32_t ip;
        uint16_t port;
        return sock_recvfrom(s, d, n, &ip, &port);
    }
    if (!s->rx_len) {
        if (s->err) return s->err;
        if (s->peer_fin || s->st == T_DONE) return 0;
        return -11;
    }
    uint32_t k = n < s->rx_len ? n : s->rx_len;
    for (uint32_t i = 0; i < k; i++)
        d[i] = s->rx[(s->rx_head + i) % RX_RING];
    s->rx_head = (s->rx_head + k) % RX_RING;
    s->rx_len -= k;
    if (s->win_closed && rx_free(s) >= 4 * MSS && s->st == T_OPEN)
        send_ack(s);                     // tell the peer it can send again
    return (int)k;
}

int sock_sendto(struct sock *s, const uint8_t *d, uint32_t n, uint32_t ip,
                uint16_t port)
{
    if (s->type != SK_UDP) return sock_send(s, d, n);
    if (!s->lport) s->lport = port_new();
    if (n > 1472) return -90;            // EMSGSIZE
    if (!net_up()) return -101;
    int r = net_udp_send(d, n, ip, port, s->lport);
    return r < 0 ? -101 : (int)n;
}

int sock_recvfrom(struct sock *s, uint8_t *d, uint32_t n, uint32_t *ip,
                  uint16_t *port)
{
    if (s->type != SK_UDP) {
        *ip = s->rip;
        *port = s->rport;
        return sock_recv(s, d, n);
    }
    if (!s->qn) return -11;
    struct dgram *g = &s->q[0];
    uint32_t k = n < g->len ? n : g->len;
    for (uint32_t i = 0; i < k; i++) d[i] = g->data[i];
    *ip = g->ip;
    *port = g->port;
    for (int i = 1; i < s->qn; i++) s->q[i - 1] = s->q[i];
    s->qn--;
    return (int)k;
}

int sock_readable(struct sock *s)
{
    if (s->type == SK_UDP) return s->qn > 0;
    return s->rx_len || s->peer_fin || s->err || s->st == T_DONE;
}

int sock_writable(struct sock *s)
{
    if (s->type == SK_UDP) return 1;
    if (s->err) return 1;
    return s->st == T_OPEN && s->tx_len < TX_RING;
}

int sock_error(struct sock *s, int clear)
{
    (void)clear;
    return s->err;
}

void sock_names(struct sock *s, uint32_t *lip, uint16_t *lport, uint32_t *rip,
                uint16_t *rport)
{
    *lip = net_local_ip();
    *lport = s->lport;
    *rip = s->rip;
    *rport = s->rport;
}

void sock_shutdown(struct sock *s)
{
    if (s->type == SK_TCP && s->st == T_OPEN && !s->fin_sent) {
        tcp_push(s);
        tcp_out(s, FIN | ACK, s->snd_nxt, 0, 0);
        s->snd_nxt++;
        s->fin_sent = 1;
    }
}

int sock_active(void)
{
    for (int i = 0; i < SOCK_MAX; i++)
        if (socks[i].used)
            return 1;
    return 0;
}

// --- arrivals ----------------------------------------------------------------------

static void tcp_in(struct sock *s, const uint8_t *seg, uint32_t len)
{
    uint32_t off = (uint32_t)(seg[12] >> 4) * 4;
    if (off < 20 || off > len) return;
    uint8_t fl = seg[13];
    uint32_t seq = rd32(seg + 4), ack = rd32(seg + 8);
    uint32_t win = rd16(seg + 14);
    const uint8_t *data = seg + off;
    uint32_t dlen = len - off;

    if (fl & RST) {
        if (s->st == T_SYN_SENT && !((fl & ACK) && ack == s->snd_nxt))
            return;                      // not about us
        s->err = s->st == T_SYN_SENT ? -111 : -104;   // ECONNREFUSED / ECONNRESET
        s->st = T_CLOSED;
        return;
    }
    if (s->st == T_SYN_SENT) {
        if ((fl & (SYN | ACK)) == (SYN | ACK) && ack == s->iss + 1) {
            s->rcv_nxt = seq + 1;
            s->snd_una = ack;
            s->peer_win = win;
            s->st = T_OPEN;
            send_ack(s);
        }
        return;
    }
    if (fl & ACK) {                      // the peer has these bytes now
        uint32_t acked = ack - s->snd_una;
        uint32_t outstanding = s->snd_nxt - s->snd_una;
        if (acked && acked <= outstanding) {
            uint32_t data_acked = acked > s->tx_len ? s->tx_len : acked;
            for (uint32_t i = data_acked; i < s->tx_len; i++)
                s->tx[i - data_acked] = s->tx[i];
            s->tx_len -= data_acked;
            s->snd_una = ack;
            s->tries = 0;
        }
        s->peer_win = win;
    }
    if (dlen) {
        if (seq == s->rcv_nxt) {         // in order: keep what fits
            uint32_t k = dlen < rx_free(s) ? dlen : rx_free(s);
            for (uint32_t i = 0; i < k; i++)
                s->rx[(s->rx_head + s->rx_len + i) % RX_RING] = data[i];
            s->rx_len += k;
            s->rcv_nxt += k;
        }
        send_ack(s);                     // (out of order: repeat our ACK)
    }
    if ((fl & FIN) && seq + dlen == s->rcv_nxt) {
        s->rcv_nxt++;
        s->peer_fin = 1;
        send_ack(s);
    }
    tcp_push(s);
}

static int hook(uint8_t proto, uint32_t src_ip, const uint8_t *seg, uint32_t len)
{
    if (len < 8)
        return 0;
    uint16_t sport = rd16(seg), dport = rd16(seg + 2);
    for (int i = 0; i < SOCK_MAX; i++) {
        struct sock *s = &socks[i];
        if (!s->used || s->lport != dport)
            continue;
        if (proto == 6 && s->type == SK_TCP && len >= 20 &&
            s->rip == src_ip && s->rport == sport) {
            tcp_in(s, seg, len);
            return 1;
        }
        if (proto == 17 && s->type == SK_UDP) {
            uint32_t n = rd16(seg + 4);
            if (n < 8 || n > len) return 1;
            n -= 8;
            if (s->qn < UDP_Q && n <= 1472) {
                struct dgram *g = &s->q[s->qn++];
                g->ip = src_ip;
                g->port = sport;
                g->len = (uint16_t)n;
                for (uint32_t k = 0; k < n; k++) g->data[k] = seg[8 + k];
            }
            return 1;
        }
    }
    return 0;
}

void sock_poll(void)
{
    if (!net_sock_hook)
        net_sock_hook = hook;
    if (!sock_active())
        return;
    net_pump();
    uint64_t now = timer_uptime_ms();
    for (int i = 0; i < SOCK_MAX; i++) {
        struct sock *s = &socks[i];
        if (!s->used || s->type != SK_TCP)
            continue;
        if (s->st == T_SYN_SENT && now - s->last_send_ms > RTO_MS) {
            if (s->tries++ >= SYN_TRIES) {
                s->err = -110;           // ETIMEDOUT
                s->st = T_CLOSED;
            } else {
                tcp_out(s, SYN, s->iss, 0, 0);
                s->last_send_ms = now;
            }
        } else if (s->st == T_OPEN && s->snd_nxt != s->snd_una &&
                   now - s->last_send_ms > RTO_MS) {
            // nothing acknowledged for a while: send it all again
            s->snd_nxt = s->snd_una;
            s->last_send_ms = now;
            if (s->tries++ > 12) {
                s->err = -110;
                s->st = T_CLOSED;
            } else
                tcp_push(s);
        } else if (s->st == T_DONE && now - s->last_send_ms > 3000) {
            sock_free(s);                // closed a while ago: really gone
        }
    }
}
