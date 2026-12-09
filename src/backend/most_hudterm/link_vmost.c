/* link_vmost.c - EntryNav2 / Entry Evo (Linux, research: docs/ENTRYNAV2.md): the MOST link through the unit's own vMOST client
 * library, libvmostclient.so.1 (vMOST 1.6, plain C), loaded with dlopen. It takes the place of link_dsi.c: vmostd is the unit's
 * MOST daemon, it talks to the MOST stack on the IPU (Cortex-M4) over the IMC sockets.
 *
 * What the library is, read in the copy of the unit's 3bb8 002_079_004 (libvmostclient.so.1.6.0, ARM):
 *   vmostConnect(cb, user, flag)        0x4b78: stores cb in mostMsgReceivedClientCb and user in gUserData, then connectToServer;
 *                                       flag 0 = no GLib thread, the caller runs vmostProcessMessages; 27 = already connected.
 *                                       It retries forever when vmostd's socket is missing: open() checks the socket first.
 *   cb(msg, user)                       called from vmostProcessMessages (0x2480: ldr r3,[mostMsgReceivedClientCb]; blx r3 with
 *                                       r0 = the message, r1 = *gUserData), so on the thread that polls: ours.
 *   vmostFblockShadowRegister(fb, inst) register as a proxy of fb/inst: copies of what that FBlock sends come to us
 *   vmostMostMsgSend(msg)               tail call to sendMostMsg; the message (24 bytes, as libVMostAdapter's MostHighPacketizer
 *                                       and libvmostcpp build it): +0 u16 target address, +2 FBlock, +3 instance, +4 u16 function,
 *                                       +8 u32 OpType, +12 u16 length, +16 data pointer, +20 u32 transmission
 *                                       (0 normal, 2 = add to vmostd's packetizer; > 2 refused by isMessageValid)
 *   vmostMostPacketizerFlush(dev, fb, inst, fkt, op)  closes a bundle: EB navigation flushes (dev, 0x82, inst, 0x300, 0)
 *   connected                           data symbol, 1 while the library holds its connection
 * A received message has the same layout (+16 points into the library's buffer, valid during the callback only).
 *
 * Mapping of the back end's transmission types: 4 -> transmission 2 and a flush per picture (send_batch) - what EB navigation does;
 * 0 -> 0. Type 1 (one MOST High message a call) has no selector of its own here: it goes as 0, and vmostd/the IPU decide the channel
 * by length. Not checked on a car.
 *
 * Addresses: CHS_MOST_HOSTS "<82/00>[,<82/02>]" (hex) as link_udp.c; otherwise the NetworkMaster's central registry is asked
 * (0x0100, FBlock 02/00, A01 Get [82][00]) and its status records [addr u16][fb][inst] fill host_of.
 */
#include "most_int.h"

#if defined(CHS_LINUX)

#define VMOST_SOCKET "/var/run/vmost_sockstream" /* vmostd's UDS (strings of /usr/local/bin/vmostd), srwxrwxrwx in the QEMU run */
#define ENOENT_ 2

struct vmsg {           /* 24 bytes on 32-bit ARM */
  uint16_t addr;
  uint8_t fb, inst;
  uint16_t fkt, pad0;
  uint32_t op;
  uint16_t len, pad1;
  const uint8_t *data;
  uint32_t tx;
};

typedef void (*vm_cb)(void *msg, void *user);
static struct {
  int (*connect)(vm_cb, void *, int);
  int (*disconnect)(void);
  int (*shadow)(uint8_t, uint8_t);
  int (*process)(void);
  int (*send)(const struct vmsg *);
  int (*flush)(uint16_t, uint8_t, uint8_t, uint16_t, uint32_t);
  volatile const int *connected;
  int up;
} V;

/* received messages: the callback copies them here (it runs inside process(), on the service thread) */
#define RING 32
#define RX_MAX 1024
struct rxe { uint16_t src; uint8_t fb, inst, op; uint16_t fkt, n; uint32_t full, hash; uint8_t d[RX_MAX]; };
static struct rxe g_ring[RING];
static uint32_t g_rd, g_wr;
static struct most_link *g_l;
static const struct chs_env *g_env;

static void log0(const char *m)
{
  if (g_env && g_env->log) g_env->log(1, "%s", m);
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

static void on_msg(void *msg, void *user)
{
  const uint8_t *m = (const uint8_t *)msg;
  struct vmsg v;
  struct rxe *e;
  struct most_link *l = (struct most_link *)user;
  uint32_t n;
  memcpy(&v, m, sizeof v);
  n = v.len;
  /* the central registry's answer: records of [addr u16 BE][fb][inst] */
  if (v.fb == 0x02 && v.fkt == 0xA01 && v.op == MOST_OP_STATUS && v.data) {
    uint32_t i;
    for (i = 0; i + 4 <= n; i += 4)
      if (v.data[i + 2] == MOST_FB_HUD && (v.data[i + 3] == 0 || v.data[i + 3] == 2))
        l->host_of[v.data[i + 3] == 2 ? 1 : 0] = (uint16_t)(v.data[i] << 8 | v.data[i + 1]);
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
  struct vmsg m;
  if (!V.up || (V.connected && !*V.connected) || n > 0xFFFF) return -1;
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

static int vm_send(struct most_link *l, uint16_t dst, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, const uint8_t *d,
                   uint32_t n, uint8_t tx)
{
  if (!l->registered || !dst) return -1;
  if (tx == 4) {
    if (vm_raw(dst, fb, inst, fkt, op, d, n, 2) != 0) return -1;
    return V.flush(dst, fb, inst, F_BATCH, 0) == 0 ? 0 : -1;
  }
  return vm_raw(dst, fb, inst, fkt, op, d, n, 0);
}

/* a picture's records: each into the packetizer, then one flush - vmostd sends them as 0x300 on 82 (EB navigation's way) */
static int vm_send_batch(struct most_link *l, uint16_t dst, uint8_t inst, const uint8_t *rec, uint32_t n)
{
  uint32_t i = 0;
  if (!l->registered || !dst) return -1;
  while (i + 4 <= n) {
    uint32_t len = (uint32_t)(rec[i + 2] << 8 | rec[i + 3]);
    if (i + 4 + len > n) break;
    if (vm_raw(dst, MOST_FB_HUD, inst, (uint16_t)(rec[i] << 4 | rec[i + 1] >> 4), (uint8_t)(rec[i + 1] & 15), rec + i + 4, len, 2) != 0)
      return -1;
    i += 4 + len;
  }
  return V.flush(dst, MOST_FB_HUD, inst, F_BATCH, 0) == 0 ? 0 : -1;
}

static int vm_poll(struct most_link *l, struct most_rx *rx)
{
  struct rxe *e;
  if (g_rd == g_wr && V.up && (!V.connected || *V.connected)) V.process();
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
  const char *s, *e;
  int fd;
  g_env = env;
  g_l = l;
  if (V.up) return 0;
  fd = open(VMOST_SOCKET, O_RDONLY);
  if (fd >= 0) close(fd);
  else if (errno == ENOENT_) {
    log0("most: no vmostd socket " VMOST_SOCKET);
    return -1;
  }
  lib = dlopen("libvmostclient.so.1", RTLD_NOW);
  if (!lib) lib = dlopen("/usr/local/lib/libvmostclient.so.1", RTLD_NOW);
  if (!lib) {
    log0("most: libvmostclient.so.1 not found");
    return -1;
  }
  *(void **)&V.connect = dlsym(lib, "vmostConnect");
  *(void **)&V.disconnect = dlsym(lib, "vmostDisconnect");
  *(void **)&V.shadow = dlsym(lib, "vmostFblockShadowRegister");
  *(void **)&V.process = dlsym(lib, "vmostProcessMessages");
  *(void **)&V.send = dlsym(lib, "vmostMostMsgSend");
  *(void **)&V.flush = dlsym(lib, "vmostMostPacketizerFlush");
  V.connected = (volatile const int *)dlsym(lib, "connected");
  if (!V.connect || !V.disconnect || !V.shadow || !V.process || !V.send || !V.flush) {
    log0("most: vMOST symbols missing");
    return -1;
  }
  if (V.connect(on_msg, l, 0) != 0) {
    log0("most: vmostConnect failed");
    return -1;
  }
  V.up = 1;
  if (V.shadow(MOST_FB_HUD, 0) != 0) log0("most: shadow 82/00 refused");
  if (V.shadow(MOST_FB_HUD, 2) != 0) log0("most: shadow 82/02 refused");
  if (V.shadow(0x52, 0) != 0) log0("most: shadow 52/00 refused"); /* the cluster's 0xCFF "guidance moved" (cluster or HUD) */
  l->self = 0; /* vmostd fills in the source address */
  l->attached = 1;
  l->registered = 1;
  s = getenv("CHS_MOST_HOSTS");
  if (s && *s) {
    l->host_of[0] = (uint16_t)hexnum(s, &e);
    l->host_of[1] = (uint16_t)(*e == ',' ? hexnum(e + 1, 0) : 0);
    l->registry = 1;
  } else {
    static const uint8_t q[2] = { MOST_FB_HUD, 0 };
    vm_raw(0x0100, 0x02, 0, 0xA01, 1 /* Get */, q, 2, 0);
  }
  log0("most: vMOST link up");
  return 0;
}

static void vm_close(struct most_link *l)
{
  l->registered = 0; /* the connection stays: the library aborts on a second disconnect (libvmostclient has no guard) */
}

static struct most_link g_link_vmost = { "vmost", vm_open, vm_close, vm_send, vm_send_batch, vm_poll, 0, 0, 0, 0, { 0, 0 }, 0 };

struct most_link *most_link_default(void) { return &g_link_vmost; }

#endif
