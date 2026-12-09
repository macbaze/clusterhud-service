/* ric_sock.h - non-blocking TCP (and UDP) client of the SOME/IP back ends.
 *
 * On the head unit the socket functions live in libsocket.so.3 and are looked
 * up with dlsym (docs/BUILD_RULES.md rule 6); constants and the getpeername
 * pointer type come from src/port/chs_port.h; on a computer the system's are
 * called. No call here blocks: connect() is started and its completion is
 * checked on later ticks with getpeername(), which answers 0 only once the
 * connection stands (no errno value needed for that).
 */
#ifndef RIC_SOCK_H
#define RIC_SOCK_H

#include <stdint.h>

/* 0 when the socket functions are there, -1 when not (no libsocket). */
int  ric_sock_load(void);
/* Starts a connection to ip:port (host byte order). Returns the descriptor
 * (connection in progress or made) or -1. */
int  ric_tcp_start(uint32_t ip, uint16_t port);
/* 1 once the connection stands, 0 while it does not (yet). */
int  ric_tcp_connected(int fd);
/* Bytes taken (may be fewer than n), 0 when the socket cannot take any now,
 * -1 when the connection is broken. */
long ric_tcp_send(int fd, const void *buf, unsigned n);
/* Bytes read, 0 when nothing is waiting, -1 when the peer closed or the
 * connection is broken. */
long ric_tcp_recv(int fd, void *buf, unsigned n);
void ric_tcp_close(int fd);
/* The local end of a connection (ip, port in host order): 0, or -1 when not known. The picture-in-picture back end
 * names it in its event subscription. */
int  ric_tcp_local(int fd, uint32_t *ip, uint16_t *port);

/* UDP, for the picture-in-picture back end (service discovery, the emulator's video port). A non-blocking socket, or
 * -1. send: 1 sent, 0 the socket cannot take it now, -1 error. */
int  ric_udp_open(void);
int  ric_udp_send(int fd, uint32_t ip, uint16_t port, const void *buf, unsigned n);

/* The source address every later socket binds to (host order), unless CHS_SOURCE_ADDR names one ("unit" = the unit's
 * own address). Taken by the picture-in-picture back end: 160.48.199.120, NBT-AAD's producer address, or its pref source_addr. Soft: when the
 * address is not on the interface the sockets keep the unit's own address. */
void     ric_sock_source_default(uint32_t ip);
/* The source address in use (0: the unit's own) and whether the last bind to it failed (1: talking from the unit's own). */
uint32_t ric_sock_source(void);
int      ric_sock_source_missing(void);

/* "a.b.c.d:port" -> ip/port in host order. 0 on success. */
int  ric_parse_addr(const char *s, uint32_t *ip, uint16_t *port);
/* "30502 32502" or "30502,32502": up to 4 ports into out (room for 4); their number, 0 for anything else. */
uint8_t ric_parse_ports(const char *s, uint16_t *out);

#endif
