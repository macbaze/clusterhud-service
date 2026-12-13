/* link_udp.c - the computer's link: HMIEmu's MOST port (hmiemu/ports/endpoints.py pack_most / unpack_most).
 *
 * A datagram is  device u16, fblock u8, instance u8, function u16, op u8, length u16 (big-endian), data;  device is the source address
 * when sending to the port and the target address when receiving from it. The port carries only the control channel: the terminal's
 * answers go by MOST High (HMIEmu mini-f5x-hud 8.5 / 8.7), so a run sees no answers and the pacing runs on its time-outs.
 *
 *   CHS_MOST_UDP     "<ip>:<port>" of the run's MOST port (ports.json); unset = no link (open fails)
 *   CHS_MOST_SELF    our address, hex (default 100: the navigation's head unit, as `probe guidance`)
 *   CHS_MOST_HOSTS   "<82/00 device>[,<82/02 device>]" hex for the made-up registry (default 101; 0 = not there)
 *   CHS_MOST_MASTER  1: play the network master and the navigation as hmiemu/most_guidance.py does (A00 Configuration OK until the
 *                    cluster asks the registry A01, A01 answered for 52/00, 52/CFF answered 00, 52's properties 276 = 01, D10 zeros);
 *                    the link counts as attached (and the terminal as reachable) only from the CFF answer on
 *
 * Long calls: the port takes a message whole, as DSYSMOSTServer does on the unit, whose MOST stack segments a message of more than
 * one control-channel page (TelID 1/2/3). HMIEmu's interface-chip stand-in segments only with INIC_SEGMENT=45 set on the run;
 * without it a message of more than 50 data bytes reaches the firmware as one oversized telegram and is not carried out (checked
 * 2026-12-03 on mini-f5x-hud, old units: an 11-point polygon, 50 bytes, draws; a 12-point one, 54 bytes, does not; with
 * INIC_SEGMENT=45 the whole 24-point arrow draws). So emulator runs set INIC_SEGMENT=45; the back end sends whole calls, as 1.5.2.
 *
 * Type 4: a batch goes as 0x300 Set (op 0) on the control channel, records without the block's leading length, at most 50 data bytes
 * a message (HMIEmu most_guidance.py BATCH_LIMIT: the board's control channel page); a record over 50 bytes goes alone as a plain
 * call. Type 1 (MOST High single) is not carried by the port: such calls go as plain calls too.
 */
#include "most_int.h"

#ifdef CHS_HOST

struct udp_priv {
  int fd;
  struct sockaddr_in to;
  uint8_t master, asked;
  uint32_t next_cfg;
  uint8_t buf[MOST_SEG_HIGH_MAX + 100], out[MOST_SEG_HIGH_MAX + 100];
};
static struct udp_priv g_udp;
static const struct chs_env *g_env;

static uint32_t udp_now(void)
{
  struct timespec ts;
  if (g_env && g_env->now_ms) return g_env->now_ms();
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
  return (uint32_t)ts.tv_sec * 1000u + (uint32_t)ts.tv_nsec / 1000000u;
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

static int raw(struct most_link *l, uint16_t dev, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, const uint8_t *d, uint32_t n)
{
  struct udp_priv *u = (struct udp_priv *)l->priv;
  uint8_t *o = u->out;
  if (n + 9 > sizeof u->out) return -1;
  o[0] = (uint8_t)(dev >> 8);
  o[1] = (uint8_t)dev;
  o[2] = fb;
  o[3] = inst;
  o[4] = (uint8_t)(fkt >> 8);
  o[5] = (uint8_t)fkt;
  o[6] = op;
  o[7] = (uint8_t)(n >> 8);
  o[8] = (uint8_t)n;
  if (n) memcpy(o + 9, d, n);
  return sendto(u->fd, o, n + 9, 0, (struct sockaddr *)&u->to, sizeof u->to) == (ssize_t)(n + 9) ? 0 : -1;
}

static int udp_send(struct most_link *l, uint16_t dst, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, const uint8_t *d,
                    uint32_t n, uint8_t tx)
{
  (void)dst;
  if (tx == 4 && n + 4 <= MOST_CTRL_SET_MAX) {
    uint8_t r[MOST_CTRL_SET_MAX];
    r[0] = (uint8_t)(fkt >> 4);
    r[1] = (uint8_t)((fkt & 15) << 4 | op);
    r[2] = (uint8_t)(n >> 8);
    r[3] = (uint8_t)n;
    memcpy(r + 4, d, n);
    return raw(l, l->self, fb, inst, F_BATCH, MOST_OP_SET, r, n + 4);
  }
  return raw(l, l->self, fb, inst, fkt, op, d, n);
}

static int udp_send_batch(struct most_link *l, uint16_t dst, uint8_t inst, const uint8_t *rec, uint32_t n)
{
  uint32_t i = 0, start = 0;
  (void)dst;
  while (i < n) {
    uint32_t len = (uint32_t)(rec[i + 2] << 8 | rec[i + 3]) + 4;
    if (len > MOST_CTRL_SET_MAX) { /* too long for a control-channel Set: alone, as a plain call */
      if (i > start) raw(l, l->self, MOST_FB_HUD, inst, F_BATCH, MOST_OP_SET, rec + start, i - start);
      raw(l, l->self, MOST_FB_HUD, inst, (uint16_t)(rec[i] << 4 | rec[i + 1] >> 4), (uint8_t)(rec[i + 1] & 15), rec + i + 4, len - 4);
      i += len;
      start = i;
      continue;
    }
    if (i + len - start > MOST_CTRL_SET_MAX) {
      raw(l, l->self, MOST_FB_HUD, inst, F_BATCH, MOST_OP_SET, rec + start, i - start);
      start = i;
    }
    i += len;
  }
  if (n > start) raw(l, l->self, MOST_FB_HUD, inst, F_BATCH, MOST_OP_SET, rec + start, n - start);
  return 0;
}

/* the network master and the navigation (CHS_MOST_MASTER), as hmiemu/most_guidance.py */
static void master(struct most_link *l, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, const uint8_t *d, uint32_t n)
{
  struct udp_priv *u = (struct udp_priv *)l->priv;
  if (fb == 2 && fkt == 0xA01 && op == 1 && n >= 2) {
    u->asked = 1;
    if (d[0] == 0x52 && d[1] == 0) {
      uint8_t a[4] = { (uint8_t)(l->self >> 8), (uint8_t)l->self, d[0], d[1] };
      raw(l, l->self, 2, 0, 0xA01, MOST_OP_STATUS, a, 4);
    }
  } else if (fb == 0x52 && fkt == 0xCFF && op == 2) {
    uint8_t z = 0;
    raw(l, l->self, 0x52, inst, 0xCFF, MOST_OP_STATUS, &z, 1);
    /* the cluster has found the navigation (registry, 276, D10, CFF: the order of the emulated MINI's session): its terminal is
     * reachable now, so nothing goes to it before this */
    l->attached = 1;
    l->registered = 1;
    l->registry = 1;
  } else if (fb == 0x52 && fkt == 0x001 && op == 0 && n >= 2) {
    uint16_t id = (uint16_t)(d[n - 2] << 8 | d[n - 1]);
    static const uint8_t on = 1, zeros[9] = { 0 };
    if (id == 0x276) raw(l, l->self, 0x52, inst, 0x276, MOST_OP_STATUS, &on, 1);
    if (id == 0xD10) raw(l, l->self, 0x52, inst, 0xD10, MOST_OP_STATUS, zeros, 9);
  }
}

static int udp_poll(struct most_link *l, struct most_rx *rx)
{
  struct udp_priv *u = (struct udp_priv *)l->priv;
  ssize_t r;
  uint32_t n;
  if (u->master && !u->asked && chs_since(udp_now(), u->next_cfg) >= 0) {
    uint8_t ok = 1;
    raw(l, l->self, 2, 0, 0xA00, MOST_OP_STATUS, &ok, 1);
    u->next_cfg = udp_now() + 2000;
  }
  for (;;) {
    r = recv(u->fd, u->buf, sizeof u->buf, MSG_DONTWAIT);
    if (r < 9) return 0;
    n = (uint32_t)(u->buf[7] << 8 | u->buf[8]);
    if (n + 9 > (uint32_t)r) continue;
    if (u->master) master(l, u->buf[2], u->buf[3], (uint16_t)(u->buf[4] << 8 | u->buf[5]), u->buf[6], u->buf + 9, n);
    memset(rx, 0, sizeof *rx);
    rx->dst = (uint16_t)(u->buf[0] << 8 | u->buf[1]);
    rx->fb = u->buf[2];
    rx->inst = u->buf[3];
    rx->fkt = (uint16_t)(u->buf[4] << 8 | u->buf[5]);
    rx->op = u->buf[6];
    /* the port does not say who sent it: a HUDTerminal message comes from the terminal's device */
    rx->src = rx->fb == MOST_FB_HUD ? l->host_of[rx->inst == 2 ? 1 : 0] : 0xFFFF;
    rx->normal = 1;
    rx->n = (uint16_t)n;
    rx->full = n;
    rx->d = u->buf + 9;
    rx->hash = most_hash(rx->d, n);
    return 1;
  }
}

static int udp_open(struct most_link *l, const struct chs_env *env)
{
  struct udp_priv *u = &g_udp;
  const char *a = getenv("CHS_MOST_UDP"), *s, *e;
  char host[64];
  unsigned i = 0;
  g_env = env;
  if (!a || !*a) return -1;
  memset(u, 0, sizeof *u);
  while (a[i] && a[i] != ':' && i + 1 < sizeof host) {
    host[i] = a[i];
    i++;
  }
  host[i] = 0;
  if (a[i] != ':') return -1;
  u->to.sin_family = AF_INET;
#ifdef __APPLE__
  u->to.sin_len = sizeof u->to;
#endif
  u->to.sin_port = htons((uint16_t)atoi(a + i + 1));
  if (inet_pton(AF_INET, host, &u->to.sin_addr) != 1) return -1;
  u->fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (u->fd < 0) return -1;
  l->priv = u;
  s = getenv("CHS_MOST_SELF");
  l->self = (uint16_t)(s && *s ? hexnum(s, 0) : 0x100);
  s = getenv("CHS_MOST_HOSTS");
  if (s && *s) {
    l->host_of[0] = (uint16_t)hexnum(s, &e);
    l->host_of[1] = (uint16_t)(*e == ',' ? hexnum(e + 1, 0) : 0);
  } else {
    l->host_of[0] = 0x101;
    l->host_of[1] = 0;
  }
  s = getenv("CHS_MOST_MASTER");
  u->master = (uint8_t)(s && s[0] == '1');
  u->next_cfg = udp_now();
  /* master: attached once the cluster's session is up (master()); else the network is someone else's and already up */
  l->attached = (uint8_t)!u->master;
  l->registered = (uint8_t)!u->master;
  l->registry = (uint8_t)!u->master;
  return 0;
}

static void udp_close(struct most_link *l)
{
  struct udp_priv *u = (struct udp_priv *)l->priv;
  if (u && u->fd >= 0) close(u->fd);
  if (u) u->fd = -1;
  l->registered = 0;
}

static struct most_link g_link_udp = { "udp", udp_open, udp_close, udp_send, udp_send_batch, udp_poll, 0, 0, 0, 0, { 0, 0 }, 0, 0, 0, 0 };

struct most_link *most_link_default(void) { return &g_link_udp; }

#endif
