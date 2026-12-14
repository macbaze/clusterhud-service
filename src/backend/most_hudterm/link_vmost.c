/* link_vmost.c - EntryNav2 / Entry Evo (Linux): the MOST link through the unit's own vMOST client library, libvmostclient.so.1,
 * loaded with dlopen (vmost.h has what is known of it). It takes the place of link_dsi.c: vmostd is the unit's MOST daemon, it
 * talks to the MOST stack on the IPU (Cortex-M4) over the IMC sockets. docs/ENTRYNAV2.md.
 *
 * - One thread: vmostConnect with flag 0 (no GLib thread); poll() runs vmostProcessMessages, whose callback copies each message
 *   into a ring that poll() then hands out one by one.
 * - Shadows: 82/00 and 82/02 (HUDTerminal, copies of what is sent on them come to us: the factory signs, without the HMI
 *   plugin's SEEN), 52/00 (the cluster's NavigationStd answers, 0xCFF "guidance moved"), 02/00 (the central registry's answer).
 * - Transmission types of the back end: 4 -> tx 2 (vmostd's packetizer) and one flush 0x300 per picture (send_batch), as EB
 *   navigation's MostHighPacketizer; 0 and 1 -> tx 0 (vMOST has no selector for "one MOST High message": vmostd and the IPU choose
 *   the channel by length). Not checked on a car.
 * - Addresses: our own from vmostOwnAddrGet; the terminal's from CHS_MOST_HOSTS "<82/00>[,<82/02>]" (hex) or from the
 *   NetworkMaster's central registry (0x0100 02/00 A01 Get [82][inst]; status records [addr u16][fb][inst]).
 * - A received message carries one address. vmostd's copies of our own calls and the cluster's answers both arrive here; the back
 *   end tells them apart by function, handle and hash (is_ours, the pacing's waiting calls), as on DSI with echoes.
 *   CHS_VMOST_TRACE=<n> logs the first n received messages (what vmostd delivers to a second shadow is a car question).
 * - The library drops its connection itself when a read or write fails ('connected' back to 0): the link then counts as detached,
 *   and poll() connects again every 5 s and registers the shadows again. vmostDisconnect is never called (a second one aborts).
 *
 * Built into the EntryNav2 service (CHS_LINUX: most_link_default) and into the host tests (CHS_HOST: chs_most_link_vmost(),
 * with CHS_VMOST_LIB naming the stand-in library and CHS_VMOST_SOCKET its socket).
 */
#include "most_int.h"

#if defined(CHS_LINUX) || defined(CHS_HOST)
#include "vmost.h"

#define VMOST_SOCKET "/var/run/vmost_sockstream" /* vmostd's UDS (strings of /usr/local/bin/vmostd), srwxrwxrwx on the unit image */
#define ERR_ENOENT 2
#define RECONNECT_MS 5000u

static struct {
  vmost_connect_fn connect;
  vmost_shadow_fn shadow;
  vmost_process_fn process;
  vmost_send_fn send;
  vmost_flush_fn flush;
  vmost_ownaddr_fn ownaddr;
  volatile const int *connected; /* the library's flag, or 0 when it has none */
  uint8_t loaded, up;
  uint32_t retry_at;
  unsigned trace;
} V;

/* received messages: the callback copies them here (it runs inside process(), on the service thread) */
#define RING 32
#define RX_MAX 1024
struct rxe { uint16_t src; uint8_t fb, inst, op; uint16_t fkt, n; uint32_t full, hash; uint8_t d[RX_MAX]; };
static struct rxe g_ring[RING];
static uint32_t g_rd, g_wr;
static const struct chs_env *g_env;

static void vlog(int level, const char *fmt, ...)
{
  char b[200];
  va_list ap;
  if (!g_env || !g_env->log) return;
  va_start(ap, fmt);
  vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  g_env->log(level, "%s", b);
}

static uint32_t vnow(void)
{
  struct timespec ts;
  if (g_env && g_env->now_ms) return g_env->now_ms();
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
  return (uint32_t)ts.tv_sec * 1000u + (uint32_t)ts.tv_nsec / 1000000u; /* a constant divisor: no library call */
}

static unsigned hexnum(const char *s, const char **end)
{
  unsigned v = 0;
  while ((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f') || (*s >= 'A' && *s <= 'F')) {
    v = v * 16 + (unsigned)(*s <= '9' ? *s - '0' : (*s | 0x20) - 'a' + 10);
    s++;
  }
  if (end) *end = s;
  return v;
}

static unsigned decnum(const char *s)
{
  unsigned v = 0;
  while (*s >= '0' && *s <= '9') v = v * 10 + (unsigned)(*s++ - '0');
  return v;
}

static int linked(void) { return V.up && (!V.connected || *V.connected); }

static void on_msg(void *msg, void *user)
{
  struct vmost_msg v;
  struct rxe *e;
  struct most_link *l = (struct most_link *)user;
  uint32_t n;
  memcpy(&v, msg, sizeof v);
  n = v.len;
  if (V.trace) {
    V.trace--;
    vlog(1, "most: vmost rx %04x %02x/%02x fkt %03x op %x len %u %02x%02x%02x%02x", v.addr, v.fb, v.inst, v.fkt, (unsigned)v.op,
         (unsigned)n, n > 0 && v.data ? v.data[0] : 0, n > 1 && v.data ? v.data[1] : 0, n > 2 && v.data ? v.data[2] : 0,
         n > 3 && v.data ? v.data[3] : 0);
  }
  /* the central registry's answer: records of [addr u16 BE][fb][inst] */
  if (v.fb == 0x02 && v.fkt == 0xA01 && v.op == MOST_OP_STATUS && v.data) {
    uint32_t i;
    for (i = 0; i + 4 <= n; i += 4)
      if (v.data[i + 2] == MOST_FB_HUD && (v.data[i + 3] == 0 || v.data[i + 3] == 2)) {
        uint16_t a = (uint16_t)(v.data[i] << 8 | v.data[i + 1]);
        if (l->host_of[v.data[i + 3] == 2 ? 1 : 0] != a) vlog(1, "most: registry: 82/%02x at %04x", v.data[i + 3], a);
        l->host_of[v.data[i + 3] == 2 ? 1 : 0] = a;
      }
    l->registry = 1;
  }
  if (g_wr - g_rd >= RING) return; /* full: dropped (the back end's pacing runs on time-outs) */
  e = &g_ring[g_wr % RING];
  e->src = v.addr;
  e->fb = v.fb;
  e->inst = v.inst;
  e->op = (uint8_t)v.op;
  e->fkt = v.fkt;
  e->full = n;
  e->n = (uint16_t)(n < RX_MAX ? n : RX_MAX);
  if (e->n && v.data) memcpy(e->d, v.data, e->n);
  e->hash = v.data ? most_hash(v.data, n) : 0;
  g_wr++;
}

static int vm_raw(uint16_t dst, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, const uint8_t *d, uint32_t n, uint32_t tx)
{
  struct vmost_msg m;
  if (!linked() || n > 0xFFFF) return -1;
  memset(&m, 0, sizeof m);
  m.addr = dst;
  m.fb = fb;
  m.inst = inst;
  m.fkt = fkt;
  m.op = op;
  m.len = (uint16_t)n;
  m.data = d;
  m.tx = tx;
  return V.send(&m) == 0 ? 0 : -1;
}

static void ask_registry(struct most_link *l)
{
  uint8_t q[2] = { MOST_FB_HUD, 0 };
  if (l->host_of[0] && l->host_of[0] != 0xFFFF) return;
  vm_raw(0x0100, 0x02, 0, 0xA01, 1 /* Get */, q, 2, VMOST_TX_NORMAL);
  q[1] = 2;
  vm_raw(0x0100, 0x02, 0, 0xA01, 1, q, 2, VMOST_TX_NORMAL);
}

/* connect and register: at open, and again after the library dropped the connection */
static int attach(struct most_link *l)
{
  static const uint8_t shadows[][2] = { { MOST_FB_HUD, 0 }, { MOST_FB_HUD, 2 }, { 0x52, 0 }, { 0x02, 0 } };
  unsigned i;
  int rc = V.connect(on_msg, l, 0);
  if (rc != 0 && rc != VMOST_ERR_ALREADY) {
    vlog(1, "most: vmostConnect: %d", rc);
    return -1;
  }
  V.up = 1;
  for (i = 0; i < sizeof shadows / sizeof shadows[0]; i++)
    if (V.shadow(shadows[i][0], shadows[i][1]) != 0) vlog(1, "most: shadow %02x/%02x refused", shadows[i][0], shadows[i][1]);
  if (V.ownaddr) {
    uint16_t a = 0;
    if (V.ownaddr(&a) == 0 && a) l->self = a;
  }
  l->attached = 1;
  l->registered = 1;
  ask_registry(l);
  vlog(1, "most: vMOST link up, device %04x", l->self);
  return 0;
}

static int vm_send(struct most_link *l, uint16_t dst, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, const uint8_t *d,
                   uint32_t n, uint8_t tx)
{
  if (!l->registered || !dst) return -1;
  if (tx == 4) {
    if (vm_raw(dst, fb, inst, fkt, op, d, n, VMOST_TX_PACKETIZER) != 0) return -1;
    return V.flush(dst, fb, inst, F_BATCH, 0) == 0 ? 0 : -1;
  }
  return vm_raw(dst, fb, inst, fkt, op, d, n, VMOST_TX_NORMAL);
}

/* a picture's records: each into the packetizer, then one flush - vmostd sends them as 0x300 on 82 (EB navigation's way) */
static int vm_send_batch(struct most_link *l, uint16_t dst, uint8_t inst, const uint8_t *rec, uint32_t n)
{
  uint32_t i = 0;
  if (!l->registered || !dst) return -1;
  while (i + 4 <= n) {
    uint32_t len = (uint32_t)(rec[i + 2] << 8 | rec[i + 3]);
    if (i + 4 + len > n) break;
    if (vm_raw(dst, MOST_FB_HUD, inst, (uint16_t)(rec[i] << 4 | rec[i + 1] >> 4), (uint8_t)(rec[i + 1] & 15), rec + i + 4, len,
               VMOST_TX_PACKETIZER) != 0)
      return -1;
    i += 4 + len;
  }
  return V.flush(dst, MOST_FB_HUD, inst, F_BATCH, 0) == 0 ? 0 : -1;
}

static int vm_poll(struct most_link *l, struct most_rx *rx)
{
  struct rxe *e;
  if (V.up && !linked()) { /* the library dropped its connection */
    V.up = 0;
    l->attached = 0;
    l->registered = 0;
    V.retry_at = vnow() + RECONNECT_MS;
    vlog(1, "most: vMOST connection lost");
  }
  if (!V.up && V.loaded && chs_since(vnow(), V.retry_at) >= 0) {
    V.retry_at = vnow() + RECONNECT_MS;
    attach(l);
  }
  if (g_rd == g_wr && linked()) V.process();
  if (g_rd == g_wr) return 0;
  e = &g_ring[g_rd % RING];
  memset(rx, 0, sizeof *rx);
  rx->src = e->src;
  rx->dst = l->self;
  rx->fb = e->fb;
  rx->inst = e->inst;
  rx->op = e->op;
  rx->fkt = e->fkt;
  rx->normal = 1;
  rx->n = e->n;
  rx->full = e->full;
  rx->hash = e->hash;
  rx->d = e->d;
  g_rd++; /* the entry is written again only after RING more messages */
  return 1;
}

static int vm_open(struct most_link *l, const struct chs_env *env)
{
  void *lib;
  const char *s, *e, *sock, *name;
  int fd;
  g_env = env;
  if (V.loaded) return V.up ? 0 : attach(l);
  sock = getenv("CHS_VMOST_SOCKET");
  if (!sock || !*sock) sock = VMOST_SOCKET;
  fd = open(sock, O_RDONLY); /* a socket answers ENXIO: it is there; only a missing one is refused */
  if (fd >= 0) close(fd);
  else if (errno == ERR_ENOENT) {
    vlog(1, "most: no vmostd socket %s", sock);
    return -1;
  }
  name = getenv("CHS_VMOST_LIB");
  lib = dlopen(name && *name ? name : "libvmostclient.so.1", RTLD_NOW);
  if (!lib && !(name && *name)) lib = dlopen("/usr/local/lib/libvmostclient.so.1", RTLD_NOW);
  if (!lib) {
    vlog(1, "most: libvmostclient.so.1 not found");
    return -1;
  }
  *(void **)&V.connect = dlsym(lib, "vmostConnect");
  *(void **)&V.shadow = dlsym(lib, "vmostFblockShadowRegister");
  *(void **)&V.process = dlsym(lib, "vmostProcessMessages");
  *(void **)&V.send = dlsym(lib, "vmostMostMsgSend");
  *(void **)&V.flush = dlsym(lib, "vmostMostPacketizerFlush");
  *(void **)&V.ownaddr = dlsym(lib, "vmostOwnAddrGet");
  V.connected = (volatile const int *)dlsym(lib, "connected");
  if (!V.connect || !V.shadow || !V.process || !V.send || !V.flush) {
    vlog(1, "most: vMOST symbols missing");
    return -1;
  }
  V.loaded = 1;
  s = getenv("CHS_VMOST_TRACE");
  V.trace = s && *s ? decnum(s) : 0;
  s = getenv("CHS_MOST_HOSTS");
  if (s && *s) {
    l->host_of[0] = (uint16_t)hexnum(s, &e);
    l->host_of[1] = (uint16_t)(*e == ',' ? hexnum(e + 1, 0) : 0);
    l->registry = 1;
  }
  return attach(l);
}

static void vm_close(struct most_link *l)
{
  l->registered = 0; /* the connection stays: the library aborts on a second disconnect */
}

/* flush = 0: this link flushes vmostd's packetizer itself, in vm_send and vm_send_batch (V.flush); the DSI "send now" message
 * is the other head unit's way (most_int.h). batch_async, batch_tx1: 0. */
static struct most_link g_link_vmost = { "vmost", vm_open, vm_close, vm_send, vm_send_batch, vm_poll, 0, 0, 0, 0, { 0, 0 }, 0,
                                         0, 0, 0 };

#ifdef CHS_LINUX
struct most_link *most_link_default(void) { return &g_link_vmost; }
#else
struct most_link *chs_most_link_vmost(void);
struct most_link *chs_most_link_vmost(void) { return &g_link_vmost; }
#endif

#endif
