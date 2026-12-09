/* link_dsi.c - the head unit's link: a DSI client of its own of the MOST service (DSI MOSTSubSystem.DSYSMOSTServer 4.5, the one the
 * HMI uses), moved from nbtevo-carplay-advanced src/hud.h (dsiOpen, request, onAttached, onData, send).
 *
 * Layout of libsys_dsi_colibry.gpp.so.8 (the variant the HMI loads) checked on 006_017_006: CDSIClient with the channel at +0x130,
 * the socket at +0x138, the fd at +0x140 (0x14c bytes); the CDSIIStream given to the callback has the id at +0x48, the data at +0x10
 * and the size at +0x08; the data callback is vtable slot 7 (+0x1c), attached 3 and detached 4.
 *
 * The DSI callbacks run on the connection's own thread: they only fill a single-producer ring of received messages and the link's
 * volatile fields (registry, our address); the service thread reads the ring in poll(). Sends take the lock (the DSI thread uses the
 * client in onAttached too).
 *
 * Type 4 here is only the DSI transmission field: each call goes as its own message with tx 4, 1 ms apart, and the MOST processor
 * (J5) packs them into 0x300 blocks; it sends a block by its own timer unless told to send now. After a batch's calls the link sends
 * the packetizer flush (CHBFunctionBase::sendPacketizerFlush: the last call's function, tx 4, TXControl 0x100, OpType 0xC, no data),
 * and the batch is not waited for as a whole (batch_async: the answers come as the J5 sends them). Both as in nbtevo-carplay-advanced's
 * branch fix-issue46-straight-first-point (6b09d00), which drew the MINI digital cluster without delay; without the flush a tester's
 * MINI digital showed one picture in 10-20 s. Car-proven for single calls (issue #41, MINI F56); whether payloads over 512 bytes (C05
 * type 1 segments of 2012) pass this stream is not known.
 *
 * batch_tx1 (switch batch_tx1, from the same branch's c610c54, untested in a car): the batch goes as our own 0x300 block in one MOST High (type 2)
 * message (OpType 0 Set: length of the records u16, then the records); the J5's batching and its timer are left out.
 */
#include "most_int.h"

#if !defined(CHS_HOST) && !defined(CHS_LINUX) /* Linux: link_vmost.c */

extern int pthread_create(int *, const void *, void *(*)(void *), void *); /* [V] build.sh VERIFIED_IMPORTS */

typedef void (*FnConnCtor)(void *);
typedef int (*FnConnAdd)(void *, void *);
typedef void (*FnConnStart)(void *);
typedef void (*FnCliCtor)(void *, const char *, const char *, int, int);
typedef void (*FnSetNotif)(void *, unsigned);
typedef void (*FnStreamCtor)(void *, void *, void *, int, unsigned, unsigned, unsigned, const void *, const void *, int);
typedef void (*FnStreamWrite)(void *, const void *, unsigned);
typedef int (*FnStreamSend)(void *, int);
typedef void (*FnStreamDtor)(void *);

static struct {
  FnConnCtor connCtor;
  FnConnAdd connAdd;
  FnConnStart connStart;
  FnCliCtor cliCtor;
  FnSetNotif setNotif;
  FnStreamCtor streamCtor;
  FnStreamWrite streamWrite;
  FnStreamSend streamSend;
  FnStreamDtor streamDtor;
  void *vtable;
} S;

enum {
  kReqRegisterClient = 0xF,
  kReqProcessMessage = 0x2
};
#define kInfoClientResponse 0x80000000u
#define kInfoMessage 0x80000001u
#define kAttrCommState 0xC0000000u
#define kAttrRegistry 0xC0000001u
/* what the HMI's MOST client subscribes to (without it the server sends no messages) */
static const uint32_t kSubs[] = { 0xC0000002u, 0xC0000003u, kAttrRegistry, kInfoMessage, 0x80000002u,
                                  0x80000003u, 0x80000004u, 0x80000005u,   0x80000006u,  0x80000007u };

static void *g_conn;
static char *g_cli;
static volatile int g_lock;
static volatile uint32_t g_client, g_seq;
static struct most_link g_link_dsi;
static const struct chs_env *g_env;

/* received messages: 64 entries, the DSI thread writes, the service thread reads */
#define RING 64
#define RX_DATA 512
struct rxe {
  uint16_t src, dst, fkt, n;
  uint8_t fb, inst, op, normal;
  uint32_t full, hash, ms;
  uint8_t d[RX_DATA];
};
static struct rxe g_ring[RING];
static volatile uint32_t g_wr, g_rd, g_lost;

/* sleeps instead of spinning: with QNX's fixed priorities a sched_yield() loop may never let the lock's owner run */
static void lock(void)
{
  while (__sync_lock_test_and_set(&g_lock, 1)) usleep(1000);
}
static void unlock(void) { __sync_lock_release(&g_lock); }

/* request buffer: little-endian integers aligned from the start of the payload (DSI stream) */
struct buf {
  uint8_t b[MOST_SEG_HIGH_MAX + 400]; /* one call up to 56 KB of data (a type-1 C05) */
  uint32_t n;
};
static void b_align(struct buf *p, uint32_t a)
{
  while ((p->n & (a - 1)) && p->n < sizeof p->b) p->b[p->n++] = 0;
}
static void b_u8(struct buf *p, uint8_t v)
{
  if (p->n < sizeof p->b) p->b[p->n++] = v;
}
static void b_u16(struct buf *p, uint16_t v)
{
  b_align(p, 2);
  b_u8(p, (uint8_t)v);
  b_u8(p, (uint8_t)(v >> 8));
}
static void b_u32(struct buf *p, uint32_t v)
{
  int i;
  b_align(p, 4);
  for (i = 0; i < 4; i++) b_u8(p, (uint8_t)(v >> (8 * i)));
}
static void b_bytes(struct buf *p, const uint8_t *d, uint32_t k)
{
  uint32_t i;
  for (i = 0; i < k; i++) b_u8(p, d[i]);
}

static int request(uint32_t id, const struct buf *p) /* only with the client connected; serialised by the lock */
{
  unsigned long long st[0x400 / 8];
  int rc;
  if (!g_cli || !g_link_dsi.attached) return 0;
  memset(st, 0, sizeof st);
  S.streamCtor(st, g_cli + 0x130, g_cli + 0x138, *(int *)(void *)(g_cli + 0x140), 0x100, 7, id, g_cli + 0x110, g_cli + 0x118, 0);
  if (p->n) S.streamWrite(st, p->b, p->n);
  rc = S.streamSend(st, -1);
  S.streamDtor(st);
  return rc >= 0;
}

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static void log0(const char *m)
{
  if (g_env && g_env->log) g_env->log(1, "%s", m);
}

static void onAttached(void *self)
{
  static struct buf p;
  const char *nm = "ClusterHud";
  uint32_t k = 0;
  unsigned i;
  (void)self;
  g_link_dsi.attached = 1;
  g_link_dsi.registered = 0;
  p.n = 0;
  while (nm[k]) k++;
  b_u32(&p, k + 1);
  b_bytes(&p, (const uint8_t *)nm, k + 1);
  b_align(&p, 4);
  lock();
  request(kReqRegisterClient, &p);
  for (i = 0; i < sizeof kSubs / sizeof kSubs[0]; i++) S.setNotif(g_cli, kSubs[i]);
  unlock();
  log0("most: attached to MOSTSubSystem.DSYSMOSTServer, registering");
}

static void onDetached(void *self)
{
  (void)self;
  g_link_dsi.attached = 0;
  g_link_dsi.registered = 0;
  log0("most: detached from the MOST service");
}

static void onData(void *self, void *is)
{
  const char *s = (const char *)is;
  uint32_t id, len;
  const uint8_t *p;
  (void)self;
  if (!is) return;
  id = *(const uint32_t *)(const void *)(s + 0x48);
  len = *(const uint32_t *)(const void *)(s + 0x08);
  p = *(const uint8_t *const *)(const void *)(s + 0x10);
  if (!p) return;
  if (id == kInfoClientResponse && len >= 6) {
    g_client = rd32(p);
    g_link_dsi.self = rd16(p + 4);
    if (g_client == 0xffffffffu) {
      log0("most: MOST registration refused");
      return;
    }
    g_link_dsi.registered = 1;
    lock();
    S.setNotif(g_cli, kAttrCommState);
    unlock();
  } else if (id == kAttrRegistry && len >= 4) {
    uint32_t cnt = rd32(p), i;
    uint16_t t0 = 0, t2 = 0;
    for (i = 0; i < cnt && 4 + i * 4 + 4 <= len; i++) {
      uint16_t key = rd16(p + 4 + i * 4 + 2);
      if (key == ((MOST_FB_HUD << 8) | 0) && !t0) t0 = rd16(p + 4 + i * 4);
      if (key == ((MOST_FB_HUD << 8) | 2) && !t2) t2 = rd16(p + 4 + i * 4);
    }
    g_link_dsi.host_of[0] = t0;
    g_link_dsi.host_of[1] = t2;
    if (cnt) g_link_dsi.registry = 1;
  } else if (id == kInfoMessage && len >= 32) { /* MessageType: tx, tag, val, dst, src, fblock, inst, fkt, op, tag, len, data */
    uint8_t fb = p[16];
    uint32_t an = rd32(p + 28), w = g_wr;
    struct rxe *e;
    if (32 + an > len) an = 0;
    /* the terminal, AuxiliaryInput for day / night, and the navigation's GPS (Vehicle 52/00 C17) for the 6WB HUD's warnings */
    if (fb != MOST_FB_HUD && fb != 0x24 && !(fb == 0x52 && p[17] == 0 && rd16(p + 18) == 0xC17)) return;
    if (w - g_rd >= RING) {
      g_lost++;
      return;
    }
    e = &g_ring[w & (RING - 1)];
    e->dst = rd16(p + 12);
    e->src = rd16(p + 14);
    e->fb = fb;
    e->inst = p[17];
    e->fkt = rd16(p + 18);
    e->op = p[20];
    {
      uint32_t tag = rd32(p + 4), val = rd32(p + 8);
      e->normal = (uint8_t)(tag == 2 && !(val >= 4 && val <= 9)); /* not the send status of a message of ours */
    }
    e->full = an;
    e->ms = g_env && g_env->now_ms ? g_env->now_ms() : 0;
    e->hash = most_hash(p + 32, an);
    e->n = (uint16_t)(an > RX_DATA ? RX_DATA : an);
    memcpy(e->d, p + 32, e->n);
    __sync_synchronize();
    g_wr = w + 1;
    if (g_env && g_env->wake) g_env->wake(); /* the answer is acted on now, not at the next 50 ms tick */
  }
}

static void *connThread(void *a)
{
  (void)a;
  S.connStart(g_conn);
  log0("most: DSI connection ended");
  return 0;
}

static int dsi_open(struct most_link *l, const struct chs_env *env)
{
  void *lib;
  void **vt;
  int t;
  (void)l;
  g_env = env;
  if (g_cli) return 0; /* the client lives as long as the process: a second open reuses it */
  lib = dlopen("libsys_dsi_colibry.gpp.so.8", RTLD_NOW);
  if (!lib) lib = dlopen("/opt/sys/lib/libsys_dsi_colibry.gpp.so.8", RTLD_NOW);
  if (!lib) {
    log0("most: libsys_dsi_colibry.gpp.so.8 not found");
    return -1;
  }
  S.connCtor = (FnConnCtor)dlsym(lib, "_ZN14CDSIConnectionC1Ev");
  S.connAdd = (FnConnAdd)dlsym(lib, "_ZN14CDSIConnection3addER10CDSIClient");
  S.connStart = (FnConnStart)dlsym(lib, "_ZN14CDSIConnection5startEv");
  S.cliCtor = (FnCliCtor)dlsym(lib, "_ZN10CDSIClientC1EPKcS1_ii");
  S.setNotif = (FnSetNotif)dlsym(lib, "_ZN10CDSIClient15setNotificationEj");
  S.streamCtor = (FnStreamCtor)dlsym(lib, "_ZN11CDSIOStreamC1ER11CDSIChannelP13CDSITCPSocketiN3DSI11RequestTypeENS4_7CommandEjRK8SPartyIDS9_i");
  S.streamWrite = (FnStreamWrite)dlsym(lib, "_ZN11CDSIOStream5writeEPKvj");
  S.streamSend = (FnStreamSend)dlsym(lib, "_ZN11CDSIOStream4sendEi");
  S.streamDtor = (FnStreamDtor)dlsym(lib, "_ZN11CDSIOStreamD1Ev");
  S.vtable = dlsym(lib, "_ZTV10CDSIClient");
  if (!S.connCtor || !S.connAdd || !S.connStart || !S.cliCtor || !S.setNotif || !S.streamCtor || !S.streamWrite || !S.streamSend ||
      !S.streamDtor || !S.vtable) {
    log0("most: DSI symbols missing");
    return -1;
  }
  g_conn = calloc(1, 0x400);
  g_cli = (char *)calloc(1, 0x400);
  vt = (void **)calloc(16, sizeof(void *)); /* CDSIClient vtable: 8 slots (0x28 bytes with the header) */
  if (!g_conn || !g_cli || !vt) return -1;
  S.connCtor(g_conn);
  S.cliCtor(g_cli, "DSYSMOSTServer", "MOSTSubSystem", 4, 5);
  memcpy(vt, (char *)S.vtable + 8, 8 * sizeof(void *));
  vt[3] = (void *)&onAttached;
  vt[4] = (void *)&onDetached;
  vt[7] = (void *)&onData;
  *(void ***)(void *)g_cli = vt;
  S.connAdd(g_conn, g_cli);
  return pthread_create(&t, 0, connThread, 0) == 0 ? 0 : -1;
}

static void dsi_close(struct most_link *l)
{
  (void)l; /* the DSI connection stays (its library has no clean stop); nothing more is sent */
}

/* a MOST message: destination, FBlock, instance, function, OpType, data; tx the transmission type, txc the TXControl value */
static int dsi_msg(struct most_link *l, uint16_t dst, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, const uint8_t *d,
                   uint32_t n, uint8_t tx, uint32_t txc)
{
  static struct buf p;
  int ok;
  if (!l->registered || !dst) return -1;
  p.n = 0;
  b_u32(&p, g_client);
  b_u32(&p, tx);
  b_u32(&p, 1);
  b_u32(&p, txc); /* transmission, TXControl variant, value */
  b_u16(&p, dst);
  b_u16(&p, l->self);
  b_u8(&p, fb);
  b_u8(&p, inst);
  b_u16(&p, fkt);
  b_u8(&p, op);
  b_u32(&p, ++g_seq);
  b_u32(&p, n);
  b_bytes(&p, d, n);
  lock();
  ok = request(kReqProcessMessage, &p);
  unlock();
  return ok ? 0 : -1;
}

static int dsi_send(struct most_link *l, uint16_t dst, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, const uint8_t *d,
                    uint32_t n, uint8_t tx)
{
  return dsi_msg(l, dst, fb, inst, fkt, op, d, n, tx, 0);
}

/* the packetizer flush (see the head of the file) */
static int dsi_flush(struct most_link *l, uint16_t dst, uint8_t inst, uint16_t fkt)
{
  return dsi_msg(l, dst, MOST_FB_HUD, inst, fkt, MOST_OP_STATUS, 0, 0, 4, MOST_TXC_FLUSH);
}

/* the records of a batch, each as its own type 4 message 1 ms apart; with batch_tx1 all of them as one type 2 message to 0x300 */
static int dsi_send_batch(struct most_link *l, uint16_t dst, uint8_t inst, const uint8_t *rec, uint32_t n)
{
  uint32_t i = 0;
  if (l->batch_tx1) {
    static uint8_t b[2 + MOST_BATCH_MAX];
    if (n > MOST_BATCH_MAX) return -1;
    b[0] = (uint8_t)(n >> 8);
    b[1] = (uint8_t)n;
    memcpy(b + 2, rec, n);
    return dsi_msg(l, dst, MOST_FB_HUD, inst, F_BATCH, MOST_OP_SET, b, 2 + n, MOST_TX_ASYNC, 0);
  }
  while (i + 4 <= n) {
    uint32_t len = (uint32_t)(rec[i + 2] << 8 | rec[i + 3]);
    if (i + 4 + len > n) break;
    if (i) usleep(1000);
    dsi_send(l, dst, MOST_FB_HUD, inst, (uint16_t)(rec[i] << 4 | rec[i + 1] >> 4), (uint8_t)(rec[i + 1] & 15), rec + i + 4, len, 4);
    i += 4 + len;
  }
  return 0;
}

static int dsi_poll(struct most_link *l, struct most_rx *rx)
{
  uint32_t r = g_rd;
  struct rxe *e;
  (void)l;
  if (r == g_wr) return 0;
  __sync_synchronize();
  e = &g_ring[r & (RING - 1)];
  rx->src = e->src;
  rx->dst = e->dst;
  rx->fb = e->fb;
  rx->inst = e->inst;
  rx->op = e->op;
  rx->normal = e->normal;
  rx->fkt = e->fkt;
  rx->n = e->n;
  rx->full = e->full;
  rx->hash = e->hash;
  rx->ms = e->ms;
  rx->d = e->d;
  g_rd = r + 1; /* the entry may be written again only after the next poll: the ring has 63 more */
  return 1;
}

static struct most_link g_link_dsi = { "dsi", dsi_open, dsi_close, dsi_send, dsi_send_batch, dsi_poll, 0, 0, 0, 0, { 0, 0 }, 0,
                                       dsi_flush, 1, 0 };

struct most_link *most_link_default(void) { return &g_link_dsi; }

#endif
