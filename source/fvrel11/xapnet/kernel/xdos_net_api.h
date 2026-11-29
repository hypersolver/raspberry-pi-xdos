/* XDOS network API for apps and Arduino sketches (C14 draft, R21).  Plain C, AAPCS32.
 *
 * Callable from ANY core, including a borrowed core: no call blocks and none runs
 * Circle code on the caller's core.  Each handle is served on core 0 by its own
 * Circle task (blocking CSocket calls happen there); the caller only touches the
 * handle's lock-free TX/RX rings and state word.  Polling model, like Arduino's
 * Client/Server/UDP classes, which the RPiDuino SDK builds on top of this.
 *
 * Handles: small integers >= 0; negative values are errors (XDOS_NET_E*).
 * Limits (first version): 8 handles, 4 KiB RX + 4 KiB TX ring per TCP handle,
 * 4 queued datagrams (<= 1472 bytes) per UDP handle each way.
 */
#ifndef XDOS_NET_API_H
#define XDOS_NET_API_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define XDOS_NET_EBUSY     -1   /* no free handle */
#define XDOS_NET_EDOWN     -2   /* network not up yet */
#define XDOS_NET_EBADF     -3   /* bad or closed handle */
#define XDOS_NET_EFAIL     -4   /* connect / bind / DNS failed */
#define XDOS_NET_ECLOSED   -5   /* peer closed and RX ring empty */

/* Link and address. */
int  xdos_net_ready(void);                        /* 1 when an IP address is configured */
void xdos_net_local_ip(uint8_t ip[4]);

/* DNS: start, then poll.  0 pending, 1 done (*ip set), <0 error. */
int xdos_dns_start(const char *host);             /* returns a query handle */
int xdos_dns_poll(int query, uint8_t ip[4]);

/* TCP client.  open() returns at once; the connect runs on core 0. */
int xdos_tcp_open(const uint8_t ip[4], uint16_t port);
/* 0 connecting, 1 connected, XDOS_NET_ECLOSED / XDOS_NET_EFAIL afterwards. */
int xdos_tcp_state(int h);
int xdos_tcp_send(int h, const void *data, unsigned len);   /* bytes queued (0..len) */
int xdos_tcp_available(int h);                               /* bytes waiting in RX */
int xdos_tcp_recv(int h, void *buffer, unsigned len);        /* bytes copied, 0 none, <0 closed */
void xdos_tcp_close(int h);                                  /* flush TX, then close */

/* TCP server.  accept() returns a connected handle (same calls as above) or -1. */
int xdos_tcp_listen(uint16_t port);
int xdos_tcp_accept(int listener);

/* UDP. */
int xdos_udp_open(uint16_t local_port);                      /* 0 = any port */
int xdos_udp_sendto(int h, const uint8_t ip[4], uint16_t port, const void *data, unsigned len);
/* Next datagram: bytes copied (truncated to len), 0 none; sender in ip/port. */
int xdos_udp_recvfrom(int h, void *buffer, unsigned len, uint8_t ip[4], uint16_t *port);
void xdos_udp_close(int h);

/* Every handle of an app is closed when its slot is released. */

#ifdef __cplusplus
}
#endif
#endif
