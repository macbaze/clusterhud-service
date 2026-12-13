/* link_fake.c - a scripted HUDTerminal for the most-hudterm tests and tools/most_trace.
 *
 * Every call the back end sends is written to a text log, one line each:
 *     "<inst> t<tx> <fkt>:<hex data>"            a single call (inst 00 / 02, tx 0 / 1 / 4)
 *     "<inst> batch <n>"                         a type 4 batch, followed by its n records as "<inst> b <fkt>:<hex>"
 *     "<inst> flush <fkt>"                       the packetizer flush (fake_dsi: a link like the head unit's DSI one)
 *     "<inst> block <n>"                         batch_tx1: the batch as one type 1 0x300 block, its records as "<inst> b ..."
 * With print set the lines also go to stdout. The scripted cluster answers each call with ResultAck (ImageGetSize from a size
 * table, the F54's 0 x 0 for other handles), or stays silent, refuses batches, answers busy, refuses chosen functions.
 */
#include <stdio.h>
#include <string.h>

#include "../../src/backend/most_hudterm/most_int.h"

enum { FK_ANSWER = 0, FK_SILENT = 1 };

struct fake_rx {
  uint16_t src, dst, fkt, n;
  uint8_t fb, inst, op, normal;
  uint8_t d[128];
};

struct fake {
  struct most_link link;
  char *log;
  unsigned loglen, logcap;
  int print;
  uint8_t mode[2];
  uint8_t refuse_batch;           /* answer 0x300 / a batch with ErrorAck (0x300, 41) */
  uint8_t silent_batch;           /* batches go unanswered (a unit whose MOST High is not carried), single calls are answered */
  uint8_t silent_tx1;             /* type 1 calls go unanswered (no MOST High at all): the fall-back goes on to type 0 */
  uint8_t na41_batch;             /* a batch's records are refused one by one with ErrorAck 0x41 (function not available) */
  uint8_t late_batch;             /* a batch's answers are held until fake_release() (the J5 sends its block late) */
  struct fake_rx late[256];
  unsigned nlate;
  uint32_t flushes;
  uint8_t c04_refuse41_tx0;       /* ImageGetSize at type 0 refused with 0x41 (MINI digital) */
  uint8_t busy_n;                 /* the next n answers: Error 0x40 busy */
  uint16_t refuse_fkt;            /* refuse calls of this function ... */
  uint8_t refuse_n;               /* ... this many times (0xFF: always) */
  uint16_t refuse_h_lo, refuse_h_hi; /* refuse every call but ImageGetSize on handles lo..hi (handles a 6WB does not have) */
  uint8_t mute_c04;               /* ImageGetSize not answered (a HUD that starts late) */
  uint8_t fail_send;              /* every call fails at the link (returns -1, nothing goes out) */
  uint8_t echo;                   /* our calls come back as the head unit's node 0x2000 sends them */
  uint8_t hmi_echo;               /* ... are seen by the HMI only (the F54 over DSI): queued in hq for the test to forward (SEEN) */
  struct { uint8_t inst, n; uint16_t fkt; uint32_t full, hash; uint8_t d[32]; } hq[256];
  unsigned hqn;
  struct { uint16_t h, w, ht; } size[16];
  unsigned nsize;
  struct fake_rx q[512];
  unsigned qh, qn;
  uint32_t calls, batches, records;
  uint8_t cur[128];
};

static struct fake g_fake;

static void flog(struct fake *f, const char *s)
{
  unsigned n = (unsigned)strlen(s);
  if (f->print) fputs(s, stdout);
  if (!f->log || f->loglen + n + 1 > f->logcap) return;
  memcpy(f->log + f->loglen, s, n + 1);
  f->loglen += n;
}

static void fake_push(struct fake *f, uint16_t src, uint16_t dst, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, uint8_t normal,
                      const uint8_t *d, unsigned n)
{
  struct fake_rx *r;
  if (f->qn >= 512) return;
  r = &f->q[(f->qh + f->qn) & 511];
  f->qn++;
  r->src = src;
  r->dst = dst;
  r->fb = fb;
  r->inst = inst;
  r->fkt = fkt;
  r->op = op;
  r->normal = normal;
  if (n > sizeof r->d) n = sizeof r->d;
  r->n = (uint16_t)n;
  if (n) memcpy(r->d, d, n);
}

/* a message another device sends (tests: the navigation's set-up, its drawing, HUDSelection, night) */
void fake_inject(uint16_t src, uint16_t dst, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, const uint8_t *d, unsigned n)
{
  fake_push(&g_fake, src, dst, fb, inst, fkt, op, 1, d, n);
}

static void answer(struct fake *f, uint8_t inst, uint16_t fkt, const uint8_t *d, uint32_t n, uint8_t tx)
{
  uint16_t host = f->link.host_of[inst == 2 ? 1 : 0], self = f->link.self;
  uint8_t a[16];
  if (f->mode[inst == 2 ? 1 : 0] == FK_SILENT) return;
  if (f->busy_n) {
    f->busy_n--;
    a[0] = n > 0 ? d[0] : 0;
    a[1] = n > 1 ? d[1] : 0;
    a[2] = MOST_ERR_BUSY;
    fake_push(f, host, self, MOST_FB_HUD, inst, fkt, MOST_OP_ERROR, 1, a, 3);
    return;
  }
  if (f->refuse_n && fkt == f->refuse_fkt) {
    if (f->refuse_n != 0xFF) f->refuse_n--;
    a[0] = n > 0 ? d[0] : 0;
    a[1] = n > 1 ? d[1] : 0;
    a[2] = 0x07;
    fake_push(f, host, self, MOST_FB_HUD, inst, fkt, MOST_OP_ERRORACK, 1, a, 3);
    return;
  }
  if (f->refuse_h_hi && fkt != F_GETSIZE && n >= 2 && (d[0] << 8 | d[1]) >= f->refuse_h_lo && (d[0] << 8 | d[1]) <= f->refuse_h_hi) {
    a[0] = d[0];
    a[1] = d[1];
    a[2] = 0x07;
    fake_push(f, host, self, MOST_FB_HUD, inst, fkt, MOST_OP_ERRORACK, 1, a, 3);
    return;
  }
  if (fkt == F_GETSIZE && f->mute_c04) return;
  if (fkt == F_GETSIZE && n >= 2) {
    uint16_t h = (uint16_t)(d[0] << 8 | d[1]), w = 0, ht = 0;
    unsigned i, k = 0;
    if (tx == 0 && f->c04_refuse41_tx0) {
      a[0] = d[0];
      a[1] = d[1];
      a[2] = 0x41;
      fake_push(f, host, self, MOST_FB_HUD, inst, fkt, MOST_OP_ERRORACK, 1, a, 3);
      return;
    }
    for (i = 0; i < f->nsize; i++)
      if (f->size[i].h == h) w = f->size[i].w, ht = f->size[i].ht;
    a[k++] = d[0];
    a[k++] = d[1];
    if (n == 3) a[k++] = 1;
    a[k++] = (uint8_t)(w >> 8);
    a[k++] = (uint8_t)w;
    a[k++] = (uint8_t)(ht >> 8);
    a[k++] = (uint8_t)ht;
    fake_push(f, host, self, MOST_FB_HUD, inst, fkt, MOST_OP_RESULTACK, 1, a, k);
    return;
  }
  fake_push(f, host, self, MOST_FB_HUD, inst, fkt, MOST_OP_RESULTACK, 1, d, n > 8 ? 8 : n);
}

static void hexline(struct fake *f, const char *head, uint16_t fkt, const uint8_t *d, uint32_t n)
{
  char line[4400];
  unsigned k, i;
  k = (unsigned)snprintf(line, sizeof line, "%s %03x:", head, fkt);
  for (i = 0; i < n && k + 4 < sizeof line; i++) k += (unsigned)snprintf(line + k, sizeof line - k, "%02x", d[i]);
  line[k++] = '\n';
  line[k] = 0;
  flog(f, line);
}

static int fake_send(struct most_link *l, uint16_t dst, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, const uint8_t *d, uint32_t n,
                     uint8_t tx)
{
  struct fake *f = (struct fake *)l;
  char head[16];
  (void)dst, (void)op;
  if (f->fail_send) return -1;
  if (fb != MOST_FB_HUD) { /* another FBlock (KombiSelection): logged with its FBlock and op, not answered */
    snprintf(head, sizeof head, "fb%02x.%02x op%u tx%u", fb, inst, op, tx);
    hexline(f, head, fkt, d, n);
    return 0;
  }
  snprintf(head, sizeof head, "%02x t%u", inst, tx);
  hexline(f, head, fkt, d, n);
  f->calls++;
  if (f->echo) fake_push(f, 0x2000, l->host_of[inst == 2], fb, inst, fkt, MOST_OP_START_RA, 1, d, n);
  if (f->hmi_echo && f->hqn < 256) {
    unsigned k = f->hqn++;
    f->hq[k].inst = inst;
    f->hq[k].fkt = fkt;
    f->hq[k].n = (uint8_t)(n > 32 ? 32 : n);
    f->hq[k].full = n;
    f->hq[k].hash = most_hash(d, n);
    memcpy(f->hq[k].d, d, f->hq[k].n);
  }
  if (tx == 4 && f->refuse_batch) {
    uint8_t a[3] = { 0, 0, 0x41 };
    fake_push(f, l->host_of[inst == 2], l->self, MOST_FB_HUD, inst, F_BATCH, MOST_OP_ERRORACK, 1, a, 3);
    return 0;
  }
  if (tx == 1 && f->silent_tx1) return 0;
  answer(f, inst, fkt, d, n, tx);
  return 0;
}

static int fake_send_batch(struct most_link *l, uint16_t dst, uint8_t inst, const uint8_t *rec, uint32_t n)
{
  struct fake *f = (struct fake *)l;
  char head[32];
  uint32_t i = 0, k = 0;
  (void)dst;
  while (i + 4 <= n) {
    i += 4 + (uint32_t)(rec[i + 2] << 8 | rec[i + 3]);
    k++;
  }
  if (l->batch_tx1) { /* one block, answered with one block: the single answers (answer()) as its records */
    static uint8_t a[2 + 64 * 24];
    uint32_t an = 2;
    snprintf(head, sizeof head, "%02x block %u\n", inst, k);
    flog(f, head);
    i = 0;
    while (i + 4 <= n) {
      uint32_t len = (uint32_t)(rec[i + 2] << 8 | rec[i + 3]);
      uint16_t fkt = (uint16_t)(rec[i] << 4 | rec[i + 1] >> 4);
      unsigned q0 = f->qn, j;
      snprintf(head, sizeof head, "%02x b", inst);
      hexline(f, head, fkt, rec + i + 4, len);
      answer(f, inst, fkt, rec + i + 4, len, 4);
      for (j = q0; j < f->qn; j++) {
        struct fake_rx *r = &f->q[(f->qh + j) & 511];
        if (an + 4 + r->n <= sizeof a) {
          a[an] = (uint8_t)(r->fkt >> 4);
          a[an + 1] = (uint8_t)((r->fkt & 15) << 4 | r->op);
          a[an + 2] = 0;
          a[an + 3] = (uint8_t)r->n;
          memcpy(a + an + 4, r->d, r->n);
          an += 4 + r->n;
        }
      }
      f->qn = q0; /* the single answers go only inside the block */
      i += 4 + len;
    }
    a[0] = (uint8_t)((an - 2) >> 8);
    a[1] = (uint8_t)(an - 2);
    fake_push(f, l->host_of[inst == 2], l->self, MOST_FB_HUD, inst, F_BATCH, MOST_OP_RESULTACK, 1, a, an);
    return 0;
  }
  snprintf(head, sizeof head, "%02x batch %u\n", inst, k);
  flog(f, head);
  f->batches++;
  if (f->silent_batch) {
    i = 0;
    while (i + 4 <= n) {
      uint32_t len = (uint32_t)(rec[i + 2] << 8 | rec[i + 3]);
      snprintf(head, sizeof head, "%02x b", inst);
      hexline(f, head, (uint16_t)(rec[i] << 4 | rec[i + 1] >> 4), rec + i + 4, len);
      i += 4 + len;
    }
    return 0;
  }
  if (f->refuse_batch) {
    uint8_t a[3] = { 0, 0, 0x41 };
    i = 0;
    while (i + 4 <= n) {
      uint32_t len = (uint32_t)(rec[i + 2] << 8 | rec[i + 3]);
      uint16_t fkt = (uint16_t)(rec[i] << 4 | rec[i + 1] >> 4);
      snprintf(head, sizeof head, "%02x b", inst);
      hexline(f, head, fkt, rec + i + 4, len);
      i += 4 + len;
    }
    fake_push(f, l->host_of[inst == 2], l->self, MOST_FB_HUD, inst, F_BATCH, MOST_OP_ERRORACK, 1, a, 3);
    return 0;
  }
  i = 0;
  while (i + 4 <= n) {
    uint32_t len = (uint32_t)(rec[i + 2] << 8 | rec[i + 3]);
    uint16_t fkt = (uint16_t)(rec[i] << 4 | rec[i + 1] >> 4);
    unsigned q0 = f->qn;
    snprintf(head, sizeof head, "%02x b", inst);
    hexline(f, head, fkt, rec + i + 4, len);
    f->records++;
    if (f->na41_batch) {
      uint8_t a[3] = { len > 0 ? rec[i + 4] : 0, len > 1 ? rec[i + 5] : 0, 0x41 };
      fake_push(f, l->host_of[inst == 2], l->self, MOST_FB_HUD, inst, fkt, MOST_OP_ERRORACK, 1, a, 3);
      i += 4 + len;
      continue;
    }
    if (f->late_batch) { /* the answer goes to the held list instead of the queue */
      answer(f, inst, fkt, rec + i + 4, len, 4);
      while (f->qn > q0 && f->nlate < 256) {
        f->late[f->nlate++] = f->q[(f->qh + f->qn - 1) & 511];
        f->qn--;
      }
      i += 4 + len;
      continue;
    }
    if (f->echo) fake_push(f, 0x2000, l->host_of[inst == 2], MOST_FB_HUD, inst, fkt, MOST_OP_START_RA, 1, rec + i + 4, len);
    answer(f, inst, fkt, rec + i + 4, len, 4);
    i += 4 + len;
  }
  return 0;
}

static int fake_flush(struct most_link *l, uint16_t dst, uint8_t inst, uint16_t fkt)
{
  struct fake *f = (struct fake *)l;
  char head[32];
  (void)dst;
  snprintf(head, sizeof head, "%02x flush %03x\n", inst, fkt);
  flog(f, head);
  f->flushes++;
  return 0;
}

/* the link behaves as the head unit's DSI one: the packetizer flush after a batch, batches not waited for as a whole */
void fake_dsi(struct fake *f)
{
  f->link.flush = fake_flush;
  f->link.batch_async = 1;
}

/* the held answers (late_batch) arrive now */
void fake_release(struct fake *f)
{
  unsigned i;
  for (i = 0; i < f->nlate && f->qn < 512; i++) f->q[(f->qh + f->qn++) & 511] = f->late[i];
  f->nlate = 0;
}

static int fake_poll(struct most_link *l, struct most_rx *rx)
{
  struct fake *f = (struct fake *)l;
  struct fake_rx *r;
  if (!f->qn) return 0;
  r = &f->q[f->qh];
  f->qh = (f->qh + 1) & 511;
  f->qn--;
  memcpy(f->cur, r->d, r->n);
  rx->src = r->src;
  rx->dst = r->dst;
  rx->fb = r->fb;
  rx->inst = r->inst;
  rx->fkt = r->fkt;
  rx->op = r->op;
  rx->normal = r->normal;
  rx->n = r->n;
  rx->full = r->n;
  rx->d = f->cur;
  rx->hash = most_hash(f->cur, r->n);
  return 1;
}

static int fake_open(struct most_link *l, const struct chs_env *env)
{
  (void)l, (void)env;
  return 0;
}
static void fake_close(struct most_link *l) { (void)l; }

/* a fresh cluster: hosts of 82/00 and 82/02 (0 = not in the registry); the log buffer is the caller's */
struct fake *fake_reset(uint16_t host0, uint16_t host2, char *log, unsigned cap)
{
  struct fake *f = &g_fake;
  memset(f, 0, sizeof *f);
  f->link.name = "fake";
  f->link.open = fake_open;
  f->link.close = fake_close;
  f->link.send = fake_send;
  f->link.send_batch = fake_send_batch;
  f->link.poll = fake_poll;
  f->link.self = 0x0105;
  f->link.attached = 1;
  f->link.registered = 1;
  f->link.registry = (uint8_t)(host0 || host2);
  f->link.host_of[0] = host0;
  f->link.host_of[1] = host2;
  f->log = log;
  f->logcap = cap;
  if (log && cap) log[0] = 0;
  return f;
}

void fake_size(struct fake *f, uint16_t h, uint16_t w, uint16_t ht)
{
  if (f->nsize < 16) {
    f->size[f->nsize].h = h;
    f->size[f->nsize].w = w;
    f->size[f->nsize].ht = ht;
    f->nsize++;
  }
}
