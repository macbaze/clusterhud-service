/* ric_sock.c - the sockets of the SOME/IP back ends (see ric_sock.h).
 *
 * Constants (SOCK_STREAM, SOCK_DGRAM, MSG_DONTWAIT, EAGAIN, EWOULDBLOCK, O_NONBLOCK) and the getpeername pointer type
 * come from src/port/chs_port.h, with its verification marks. On the head unit the functions are looked up in
 * libsocket.so.3 with dlsym: socket, connect, send, recv, getpeername as that header notes; sendto and getsockname
 * (only the picture-in-picture back end uses them) are the BSD calls of the same library, unverified [U] - when they
 * are missing only UDP and the local address fail, TCP keeps working.
 *
 * SIGPIPE: a send on a connection the cluster reset raises SIGPIPE on a BSD stack. On the computer it is switched off
 * per socket (SO_NOSIGPIPE / MSG_NOSIGNAL); on the unit the service ignores SIGPIPE at start (src/svc/core.c).
 */
#include "../../port/chs_port.h"
#include "ric_sock.h"

typedef int (*chs_getsockname_fn)(int, void *, unsigned *);

static struct {
  int  (*socket_)(int, int, int);
  int  (*connect_)(int, const void *, unsigned);
  long (*send_)(int, const void *, size_t, int);
  long (*recv_)(int, void *, size_t, int);
  long (*sendto_)(int, const void *, size_t, int, const void *, unsigned);
  int  (*bind_)(int, const void *, unsigned);
  chs_getpeername_fn getpeername_;
  chs_getsockname_fn getsockname_;
  uint32_t src;                        /* the source address the sockets bind to, 0 none (the unit's own) */
  uint8_t  src_set;                    /* CHS_SOURCE_ADDR named it (the default does not replace it) */
  uint8_t  src_soft;                   /* the default's address: when it cannot be bound the unit's own address is taken */
  uint8_t  src_missing;                /* the last bind to the default's address failed (the alias is not on the interface) */
  int  ready;
} K;

#ifdef CHS_HOST
static int h_socket(int a, int b, int c) { return socket(a, b, c); }
static int h_bind(int fd, const void *sa, unsigned n) { return bind(fd, (const struct sockaddr *)sa, (socklen_t)n); }
static int h_connect(int fd, const void *sa, unsigned n) { return connect(fd, (const struct sockaddr *)sa, (socklen_t)n); }
static long h_send(int fd, const void *b, size_t n, int fl)
{
#ifdef MSG_NOSIGNAL
  fl |= MSG_NOSIGNAL;
#endif
  return (long)send(fd, b, n, fl);
}
static long h_recv(int fd, void *b, size_t n, int fl) { return (long)recv(fd, b, n, fl); }
static long h_sendto(int fd, const void *b, size_t n, int fl, const void *sa, unsigned sl)
{
  return (long)sendto(fd, b, n, fl, (const struct sockaddr *)sa, (socklen_t)sl);
}
static int h_getpeername(int fd, void *sa, unsigned *n)
{
  socklen_t l = (socklen_t)*n;
  int r = getpeername(fd, (struct sockaddr *)sa, &l);
  *n = (unsigned)l;
  return r;
}
static int h_getsockname(int fd, void *sa, unsigned *n)
{
  socklen_t l = (socklen_t)*n;
  int r = getsockname(fd, (struct sockaddr *)sa, &l);
  *n = (unsigned)l;
  return r;
}
#endif

int ric_sock_load(void)
{
  if (K.ready) return 0;
#ifdef CHS_HOST
  K.socket_ = h_socket;
  K.connect_ = h_connect;
  K.bind_ = h_bind;
  K.send_ = h_send;
  K.recv_ = h_recv;
  K.sendto_ = h_sendto;
  K.getpeername_ = h_getpeername;
  K.getsockname_ = h_getsockname;
#else
  {
    void *h = dlopen(CHS_LIBSOCKET, RTLD_NOW);
    if (!h) return -1;
    *(void **)&K.socket_ = dlsym(h, "socket");
    *(void **)&K.connect_ = dlsym(h, "connect");
    *(void **)&K.send_ = dlsym(h, "send");
    *(void **)&K.recv_ = dlsym(h, "recv");
    *(void **)&K.getpeername_ = dlsym(h, "getpeername");
    if (!K.socket_ || !K.connect_ || !K.send_ || !K.recv_ || !K.getpeername_) return -1;
    *(void **)&K.sendto_ = dlsym(h, "sendto");           /* [U] may stay NULL: UDP then fails */
    *(void **)&K.getsockname_ = dlsym(h, "getsockname"); /* [U] */
    *(void **)&K.bind_ = dlsym(h, "bind");               /* [U] only needed with a source address */
  }
#endif
  {
    /* CHS_SOURCE_ADDR "a.b.c.d": every SOME/IP socket (B006, B009, service discovery) leaves from this address, as NBT-AAD's
     * 160.48.199.120 does, so the cluster sees us as a client of our own and not as BMW's navigation (which holds the
     * head unit's own address). "unit" (or "0"): the unit's own address, also over ric_sock_source_default(). The address must
     * exist on the interface: CarPlay Advanced's boot.sh adds the alias (docs/PIP_MODELS.md section 5). */
    const char *a = getenv("CHS_SOURCE_ADDR");
    char buf[32];
    unsigned n = 0;
    int len_ok = 0;
    uint16_t port;
    K.src = 0;
    K.src_set = 0;
    if (a && *a) {
      K.src_set = 1;                   /* named: the default below never replaces it */
      if (!strcmp(a, "unit") || !strcmp(a, "0")) a = "";
      while (a[n] && n < sizeof buf - 3) { buf[n] = a[n]; n++; }
      len_ok = a[n] == 0;
      buf[n++] = ':';                  /* ric_parse_addr wants a port: a dummy one */
      buf[n++] = '1';
      buf[n] = 0;
      if (n > 2 && (!len_ok || ric_parse_addr(buf, &K.src, &port) != 0)) K.src = 0;
    }
  }
  K.ready = 1;
  return 0;
}

/* bound to the source address when one is set; -1 when that fails (the socket is not used). The default's address
 * (ric_sock_source_default) is soft: when it cannot be bound the socket stays with the unit's own address, so that the
 * guidance still reaches the cluster, and ric_sock_source_missing() says so. */
static int bind_source(int fd)
{
  struct chs_sockaddr_in sa;
  if (!K.src) return 0;
  if (!K.bind_) {
    if (!K.src_soft) return -1;
    K.src_missing = 1;
    return 0;
  }
  chs_sa_set(&sa, K.src, 0);
  if (K.bind_(fd, &sa, sizeof sa) == 0) {
    K.src_missing = 0;
    return 0;
  }
  if (!K.src_soft) return -1;
  K.src_missing = 1;
  return 0;
}

void ric_sock_source_default(uint32_t ip)
{
  if (ric_sock_load() < 0 || K.src_set) return;
  K.src = ip;
  K.src_soft = 1;
  K.src_missing = 0;
}

uint32_t ric_sock_source(void) { return K.src; }

int ric_sock_source_missing(void) { return K.src && K.src_missing; }

/* errno says "try again later" */
static int again(void)
{
  int e = errno;
  return e == EAGAIN || e == EWOULDBLOCK || e == EINTR;
}

static int nonblock(int fd)
{
  int fl = fcntl(fd, F_GETFL, 0);
  return (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) ? -1 : 0;
}

static void nosigpipe(int fd)
{
#if defined(CHS_HOST) && defined(SO_NOSIGPIPE)
  int one = 1;
  (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#else
  (void)fd;
#endif
}

int ric_tcp_start(uint32_t ip, uint16_t port)
{
  struct chs_sockaddr_in sa;
  int fd;
  if (ric_sock_load() < 0) return -1;
  fd = K.socket_(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  if (nonblock(fd) < 0) {
    close(fd);
    return -1;
  }
  nosigpipe(fd);
  if (bind_source(fd) < 0) {
    close(fd);
    return -1;
  }
  chs_sa_set(&sa, ip, port);
  /* 0: made at once (loopback); -1: in progress or failed - both are found out by ric_tcp_connected() and its time-out */
  (void)K.connect_(fd, &sa, sizeof sa);
  return fd;
}

int ric_tcp_connected(int fd)
{
  struct chs_sockaddr_in sa;
  unsigned n = sizeof sa;
  if (fd < 0) return 0;
  return K.getpeername_(fd, &sa, &n) == 0;
}

int ric_tcp_local(int fd, uint32_t *ip, uint16_t *port)
{
  struct chs_sockaddr_in sa;
  unsigned n = sizeof sa;
  if (fd < 0 || !K.getsockname_ || K.getsockname_(fd, &sa, &n) != 0) return -1;
  chs_sa_get(&sa, ip, port);
  return 0;
}

long ric_tcp_send(int fd, const void *buf, unsigned n)
{
  long r;
  if (fd < 0) return -1;
  if (n == 0) return 0;
  r = K.send_(fd, buf, n, MSG_DONTWAIT);
  if (r >= 0) return r;
  return again() ? 0 : -1;
}

long ric_tcp_recv(int fd, void *buf, unsigned n)
{
  long r;
  if (fd < 0) return -1;
  r = K.recv_(fd, buf, n, MSG_DONTWAIT);
  if (r > 0) return r;
  if (r == 0) return -1; /* orderly close by the cluster */
  return again() ? 0 : -1;
}

void ric_tcp_close(int fd)
{
  if (fd >= 0) close(fd);
}

int ric_udp_open(void)
{
  int fd;
  if (ric_sock_load() < 0 || !K.sendto_) return -1;
  fd = K.socket_(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0) return -1;
  if (nonblock(fd) < 0 || bind_source(fd) < 0) {
    close(fd);
    return -1;
  }
  return fd;
}

int ric_udp_send(int fd, uint32_t ip, uint16_t port, const void *buf, unsigned n)
{
  struct chs_sockaddr_in sa;
  long r;
  if (fd < 0 || !K.sendto_) return -1;
  chs_sa_set(&sa, ip, port);
  r = K.sendto_(fd, buf, n, MSG_DONTWAIT, &sa, sizeof sa);
  if (r >= 0) return 1;
  return again() ? 0 : -1;
}

int ric_parse_addr(const char *s, uint32_t *ip, uint16_t *port)
{
  uint32_t v = 0, part = 0, p = 0;
  unsigned dots = 0, digits = 0;
  if (!s) return -1;
  for (; *s && *s != ':'; s++) {
    if (*s == '.') {
      if (!digits || part > 255 || dots >= 3) return -1;
      v = (v << 8) | part;
      part = 0;
      digits = 0;
      dots++;
    } else if (*s >= '0' && *s <= '9') {
      part = part * 10u + (uint32_t)(*s - '0');
      if (part > 255) return -1;
      digits++;
    } else {
      return -1;
    }
  }
  if (dots != 3 || !digits || *s != ':') return -1;
  v = (v << 8) | part;
  s++;
  digits = 0;
  for (; *s; s++) {
    if (*s < '0' || *s > '9') return -1;
    p = p * 10u + (uint32_t)(*s - '0');
    if (p > 65535) return -1;
    digits++;
  }
  if (!digits || p == 0) return -1;
  *ip = v;
  *port = (uint16_t)p;
  return 0;
}

/* "30502 32502" or "30502,32502": up to 4 ports into out (ric_sock.h) */
uint8_t ric_parse_ports(const char *s, uint16_t *out)
{
  uint8_t n = 0;
  while (*s) {
    uint32_t p = 0;
    unsigned digits = 0;
    while (*s == ' ' || *s == ',' || *s == '\n') s++;
    if (!*s) break;
    while (*s >= '0' && *s <= '9') {
      p = p * 10u + (uint32_t)(*s++ - '0');
      if (p > 65535u) return 0;
      digits++;
    }
    if (!digits || !p || (*s && *s != ' ' && *s != ',' && *s != '\n') || n >= 4u) return 0;
    out[n++] = (uint16_t)p;
  }
  return n;
}
