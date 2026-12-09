/* fake_vmostclient.c - stand-in for the unit's libvmostclient.so.1 (src/backend/most_hudterm/vmost.h), built as a shared library
 * for tests/vmost: records what the link calls as text lines, hands injected messages to the callback, can drop the connection. */
#include <stdio.h>
#include <string.h>
#include "../../src/backend/most_hudterm/vmost.h"

int connected;
static vmost_cb g_cb;
static void *g_user;
static char g_log[16384];
static unsigned g_len;
static int g_refuse_connect;
static struct { struct vmost_msg m; uint8_t d[64]; } g_q[16];
static unsigned g_qn;

static void add(const char *s)
{
  size_t n = strlen(s);
  if (g_len + n + 2 >= sizeof g_log) return;
  memcpy(g_log + g_len, s, n);
  g_len += (unsigned)n;
  g_log[g_len++] = '\n';
  g_log[g_len] = 0;
}

int vmostConnect(vmost_cb cb, void *user, int flag)
{
  char b[64];
  if (connected) return VMOST_ERR_ALREADY;
  if (g_refuse_connect) return 5;
  g_cb = cb;
  g_user = user;
  connected = 1;
  snprintf(b, sizeof b, "connect flag %d", flag);
  add(b);
  return 0;
}

int vmostFblockShadowRegister(uint8_t fb, uint8_t inst)
{
  char b[64];
  snprintf(b, sizeof b, "shadow %02x/%02x", fb, inst);
  add(b);
  return connected ? 0 : VMOST_ERR_NOT_CONNECTED;
}

int vmostProcessMessages(void)
{
  unsigned i;
  if (!connected) return VMOST_ERR_NOT_CONNECTED;
  for (i = 0; i < g_qn; i++) g_cb(&g_q[i].m, g_user);
  g_qn = 0;
  return 0;
}

int vmostMostMsgSend(const struct vmost_msg *m)
{
  char b[400];
  int k;
  unsigned i;
  if (!connected) return VMOST_ERR_NOT_CONNECTED;
  k = snprintf(b, sizeof b, "send %04x %02x/%02x %03x op %x tx %u:", m->addr, m->fb, m->inst, m->fkt, (unsigned)m->op, (unsigned)m->tx);
  for (i = 0; i < m->len && k < (int)sizeof b - 3; i++) k += snprintf(b + k, sizeof b - (size_t)k, "%02x", m->data[i]);
  add(b);
  return 0;
}

int vmostMostPacketizerFlush(uint16_t dev, uint8_t fb, uint8_t inst, uint16_t fkt, uint32_t op)
{
  char b[64];
  if (!connected) return VMOST_ERR_NOT_CONNECTED;
  snprintf(b, sizeof b, "flush %04x %02x/%02x %03x op %x", dev, fb, inst, fkt, (unsigned)op);
  add(b);
  return 0;
}

int vmostOwnAddrGet(uint16_t *out)
{
  *out = 0x0010;
  return 0;
}

/* ---- for the test ---- */
const char *fake_log(void) { return g_log; }
void fake_clear(void) { g_len = 0; g_log[0] = 0; }
void fake_drop(void) { connected = 0; }
void fake_refuse_connect(int on) { g_refuse_connect = on; }
void fake_inject(uint16_t addr, uint8_t fb, uint8_t inst, uint16_t fkt, uint32_t op, const uint8_t *d, uint16_t n)
{
  if (g_qn >= 16 || n > 64) return;
  memset(&g_q[g_qn], 0, sizeof g_q[g_qn]);
  g_q[g_qn].m.addr = addr;
  g_q[g_qn].m.fb = fb;
  g_q[g_qn].m.inst = inst;
  g_q[g_qn].m.fkt = fkt;
  g_q[g_qn].m.op = op;
  g_q[g_qn].m.len = n;
  memcpy(g_q[g_qn].d, d, n);
  g_q[g_qn].m.data = g_q[g_qn].d;
  g_qn++;
}
