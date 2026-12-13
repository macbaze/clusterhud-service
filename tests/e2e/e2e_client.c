/* e2e_client - small test client for tests/e2e/run.sh.
 *
 *   e2e_client caps            prints what the car has, one key=value per line
 *   e2e_client bitmap          sends pictures inside / at the edge of / beyond the boxes
 *   e2e_client draw            sends drawings that fit and ones the unit refuses (with the limit)
 *   e2e_client hold SECONDS    sends one drawing once and keeps the session open (to see it resent after a service restart)
 *
 * Output is plain text the shell test greps.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "clusterhud.h"

static const char *DN[CHS_DISPLAYS] = { "cluster", "hud" };
static const char *AN[CHS_AREAS] = { "guidance", "side", "map" };

/* polls for up to ms, collecting REFUSED events; returns the refused detail or 0 */
static int settle(chs_t *c, int ms) {
  int refused = 0, waited = 0;
  struct chs_event ev;
  while (waited < ms) {
    int r;
    while ((r = chs_poll(c, &ev)) > 0)
      if (ev.type == CHS_EV_REFUSED) refused = ev.detail;
    usleep(10000);
    waited += 10;
  }
  return refused;
}

/* Waits until the service has answered everything sent before this call. The service handles datagrams in order and answers a
 * preference question only after the ones before it, so once the answer is here the ACK (and with it any REFUSED event) of the
 * earlier picture has been delivered too. Condition-based: no fixed wait that a loaded machine can overrun. Returns the refused
 * detail seen meanwhile, 0 if none. */
static int barrier(chs_t *c, const char *key) {
  char val[16];
  int i, rc = CHS_E_PENDING, refused = 0;
  struct chs_event ev;
  for (i = 0; i < 2000 && rc == CHS_E_PENDING; i++) { /* up to 10 s */
    int r;
    rc = chs_pref_get(c, key, val, sizeof val);
    while ((r = chs_poll(c, &ev)) > 0)
      if (ev.type == CHS_EV_REFUSED) refused = ev.detail;
    if (rc == CHS_E_PENDING) usleep(5000);
  }
  refused |= settle(c, 20);
  return refused;
}

static int wait_caps(chs_t *c, struct chs_caps *caps) {
  int i, rc = CHS_E_PENDING;
  for (i = 0; i < 1500 && rc == CHS_E_PENDING; i++) {
    struct chs_event ev;
    rc = chs_caps(c, caps);
    if (rc == CHS_E_PENDING) { while (chs_poll(c, &ev) > 0) {} usleep(10000); }
  }
  return rc;
}

static int cmd_caps(chs_t *c) {
  struct chs_caps caps;
  int d, a, rc = wait_caps(c, &caps);
  if (rc) { printf("caps rc=%d\n", rc); return 1; }
  printf("family=%s\n", caps.family);
  for (d = 0; d < CHS_DISPLAYS; d++) {
    const struct chs_display_caps *dc = &caps.display[d];
    printf("%s installed=%u allowed=%u available=%u factory=%u\n", DN[d], dc->installed, dc->allowed, dc->available,
           dc->factory);
    for (a = 0; a < CHS_AREAS; a++)
      printf("%s.%s installed=%u allowed=%u available=%u\n", DN[d], AN[a], dc->area[a].installed,
             dc->area[a].allowed, dc->area[a].available);
  }
  return 0;
}

static int probe(chs_t *c, uint8_t d, uint8_t a, struct chs_bitmap_info *bi) {
  int i, rc = CHS_E_PENDING;
  for (i = 0; i < 1500 && rc == CHS_E_PENDING; i++) {
    struct chs_event ev;
    rc = chs_bitmap_probe(c, d, a, bi);
    if (rc == CHS_E_PENDING) { while (chs_poll(c, &ev) > 0) {} usleep(10000); }
  }
  return rc;
}

static uint8_t g_pic_colours; /* chs_bitmap.colours of the next send_pic */

/* sends one picture; prints "<tag> rc=<final> limit=<what>:<limit>:<asked>" */
static int send_pic(chs_t *c, const char *tag, uint8_t d, uint8_t a, int x, int y, int w, int h, uint8_t flags,
                    uint32_t *pix) {
  struct chs_bitmap b;
  struct chs_limit lim;
  int rc, i, refused;
  memset(&b, 0, sizeof b);
  b.x = (int16_t)x; b.y = (int16_t)y; b.w = (uint16_t)w; b.h = (uint16_t)h;
  b.format = CHS_PIX_ARGB8888; b.flags = flags; b.pixels = pix; b.colours = g_pic_colours;
  for (i = 0; i < 1000; i++) {
    rc = chs_bitmap(c, d, a, &b);
    if (rc != CHS_E_BUSY && rc != CHS_E_PENDING) break;
    settle(c, 10);
  }
  { char key[32]; snprintf(key, sizeof key, "sync-%s", tag); refused = barrier(c, key); }
  if (rc == CHS_OK && refused) rc = -refused;
  memset(&lim, 0, sizeof lim);
  if (rc == CHS_E_TOO_BIG) chs_last_limit(c, &lim);
  printf("%s rc=%d limit=%u:%d:%d\n", tag, rc, lim.what, (int)lim.limit, (int)lim.asked);
  return rc;
}

static int cmd_bitmap(chs_t *c) {
  const uint8_t d = CHS_DISPLAY_HUD, a = CHS_AREA_MAP;
  struct chs_bitmap_info bi;
  uint32_t *pix;
  size_t n;
  int i, rc = CHS_E_PENDING;
  for (i = 0; i < 500 && rc == CHS_E_PENDING; i++) {
    rc = chs_claim(c, d, a, CHS_KIND_BITMAP, CHS_CLAIM_EXTENDED);
    if (rc == CHS_E_PENDING) settle(c, 20);
  }
  printf("claim rc=%d\n", rc);
  if (rc) return 1;
  rc = probe(c, d, a, &bi);
  if (rc < 0 || !bi.supported) { printf("probe rc=%d supported=%u\n", rc, bi.supported); return 1; }
  printf("probe nominal=%d,%d,%u,%u extended=%d,%d,%u,%u x_min=%d y_min=%d x_max=%d y_max=%d\n", bi.nominal.x,
         bi.nominal.y, bi.nominal.w, bi.nominal.h, bi.extended.x, bi.extended.y, bi.extended.w, bi.extended.h,
         bi.x_min, bi.y_min, bi.x_max, bi.y_max);
  n = (size_t)bi.extended.w * bi.extended.h + 16;
  pix = (uint32_t *)malloc(n * 4);
  if (!pix) return 1;
  for (i = 0; (size_t)i < n; i++) pix[i] = 0xFF2080E0u;

  send_pic(c, "nominal", d, a, bi.nominal.x, bi.nominal.y, bi.nominal.w, bi.nominal.h, 0, pix);
  g_pic_colours = 64; /* the client's colour count reaches the back end */
  send_pic(c, "extended", d, a, bi.extended.x, bi.extended.y, bi.extended.w, bi.extended.h, CHS_BMP_EXTENDED, pix);
  g_pic_colours = 0;
  /* one pixel beyond the smallest origin the unit takes */
  send_pic(c, "beyond_x", d, a, bi.x_min - 1, bi.extended.y, bi.extended.w, bi.extended.h, CHS_BMP_EXTENDED, pix);
  /* one pixel wider than the nominal box */
  send_pic(c, "wide", d, a, bi.nominal.x, bi.nominal.y, bi.nominal.w + 1, bi.nominal.h, 0, pix);
  free(pix);
  return 0;
}

/* a triangle at (x,y) of side s, as polygon p of the drawing */
static void tri(struct chs_drawing *d, unsigned p, int x, int y, int s) {
  unsigned f = d->n_pt;
  d->poly[p].first = (uint16_t)f; d->poly[p].n = 3; d->poly[p].tone = CHS_TONE_ROUTE; d->poly[p].flags = CHS_DRAW_FILLED;
  d->pt[f].x = (int16_t)(x + s / 2); d->pt[f].y = (int16_t)y;
  d->pt[f + 1].x = (int16_t)(x + s); d->pt[f + 1].y = (int16_t)(y + s);
  d->pt[f + 2].x = (int16_t)x; d->pt[f + 2].y = (int16_t)(y + s);
  d->n_pt = (uint16_t)(f + 3);
  if (d->n_poly < p + 1) d->n_poly = (uint16_t)(p + 1);
}

/* sends one drawing; prints "<tag> rc=<final> limit=<what>:<limit>:<asked>" */
static int send_drawing(chs_t *c, const char *tag, uint8_t d, uint8_t a, const struct chs_drawing *dr) {
  struct chs_limit lim;
  int rc, i, refused;
  for (i = 0; i < 1000; i++) {
    rc = chs_draw(c, d, a, dr);
    if (rc != CHS_E_BUSY && rc != CHS_E_PENDING) break;
    settle(c, 10);
  }
  if (rc == CHS_OK) { char key[32]; snprintf(key, sizeof key, "sync-%s", tag); refused = barrier(c, key); if (refused) rc = -refused; }
  memset(&lim, 0, sizeof lim);
  if (rc == CHS_E_TOO_BIG || rc == CHS_E_UNSUPPORTED) chs_last_limit(c, &lim);
  printf("%s rc=%d limit=%u:%d:%d\n", tag, rc, lim.what, (int)lim.limit, (int)lim.asked);
  return rc;
}

static int claim_drawing(chs_t *c, uint8_t d, uint8_t a, struct chs_area_info *ai) {
  int i, rc = CHS_E_PENDING;
  for (i = 0; i < 500 && rc == CHS_E_PENDING; i++) {
    rc = chs_claim(c, d, a, CHS_KIND_DRAWING, 0);
    if (rc == CHS_E_PENDING) settle(c, 20);
  }
  printf("claim rc=%d\n", rc);
  if (rc) return rc;
  rc = CHS_E_PENDING;
  for (i = 0; i < 1500 && rc == CHS_E_PENDING; i++) {
    struct chs_event ev;
    rc = chs_area_info(c, d, a, ai);
    if (rc == CHS_E_PENDING) { while (chs_poll(c, &ev) > 0) {} usleep(10000); }
  }
  printf("area rc=%d width=%u height=%u poly_count=%u roles=0x%x\n", rc, ai->width, ai->height, ai->poly_count, ai->text_roles);
  return rc;
}

static int cmd_draw(chs_t *c) {
  const uint8_t d = CHS_DISPLAY_HUD, a = CHS_AREA_GUIDANCE;
  struct chs_area_info ai;
  struct chs_drawing *dr = (struct chs_drawing *)calloc(1, sizeof *dr);
  unsigned i;
  if (!dr || claim_drawing(c, d, a, &ai)) return 1;
  /* inside the box: shown */
  tri(dr, 0, 4, 4, 10);
  dr->n_text = 1; dr->text[0].role = CHS_TEXT_ROAD; snprintf(dr->text[0].text, sizeof dr->text[0].text, "Fits Street");
  dr->bar = CHS_DRAW_NO_BAR;
  send_drawing(c, "fits", d, a, dr);
  /* a point far outside the unit's box: refused by the service's fitting, with the limit */
  memset(dr, 0, sizeof *dr);
  tri(dr, 0, 4, 4, 10);
  dr->pt[1].x = 30000;
  dr->bar = CHS_DRAW_NO_BAR;
  send_drawing(c, "outside", d, a, dr);
  /* more polygons than the back end of this run takes (CHS_NULL_DRAW_POLYS) */
  memset(dr, 0, sizeof *dr);
  for (i = 0; i < 8; i++) tri(dr, i, (int)(4 + i), 4, 6);
  dr->bar = CHS_DRAW_NO_BAR;
  send_drawing(c, "toomany", d, a, dr);
  /* a text line the area does not have */
  memset(dr, 0, sizeof *dr);
  tri(dr, 0, 4, 4, 10);
  dr->n_text = 1; dr->text[0].role = CHS_TEXT_LINE3; strcpy(dr->text[0].text, "no such line");
  dr->bar = CHS_DRAW_NO_BAR;
  send_drawing(c, "noline", d, a, dr);
  /* the one that fits is still the picture of the area */
  memset(dr, 0, sizeof *dr);
  tri(dr, 0, 6, 6, 8);
  dr->n_text = 1; dr->text[0].role = CHS_TEXT_ROAD; strcpy(dr->text[0].text, "Last Fit");
  dr->bar = CHS_DRAW_NO_BAR;
  send_drawing(c, "last", d, a, dr);
  free(dr);
  return 0;
}

static int cmd_hold(chs_t *c, int seconds) {
  const uint8_t d = CHS_DISPLAY_HUD, a = CHS_AREA_GUIDANCE;
  struct chs_area_info ai;
  struct chs_drawing *dr = (struct chs_drawing *)calloc(1, sizeof *dr);
  struct chs_event ev;
  int i;
  if (!dr || claim_drawing(c, d, a, &ai)) return 1;
  tri(dr, 0, 4, 4, 10);
  dr->n_text = 1; dr->text[0].role = CHS_TEXT_ROAD; strcpy(dr->text[0].text, "Held Street");
  dr->bar = CHS_DRAW_NO_BAR;
  send_drawing(c, "held", d, a, dr);
  /* one drawing, never sent again: only the library's own replay can show it after a restart */
  for (i = 0; i < seconds * 100; i++) {
    while (chs_poll(c, &ev) > 0) printf("EV %u\n", ev.type);
    usleep(10000);
  }
  free(dr);
  return 0;
}

int main(int argc, char **argv) {
  chs_t *c;
  int rc;
  setvbuf(stdout, NULL, _IOLBF, 0);
  if (argc < 2) { fprintf(stderr, "usage: e2e_client caps|bitmap|draw|hold\n"); return 2; }
  c = chs_open("e2e-client", CHS_ABI);
  if (!c) { fprintf(stderr, "chs_open failed\n"); return 1; }
  if (!strcmp(argv[1], "caps")) rc = cmd_caps(c);
  else if (!strcmp(argv[1], "bitmap")) rc = cmd_bitmap(c);
  else if (!strcmp(argv[1], "draw")) rc = cmd_draw(c);
  else if (!strcmp(argv[1], "hold")) rc = cmd_hold(c, argc > 2 ? atoi(argv[2]) : 10);
  else { fprintf(stderr, "unknown command\n"); rc = 2; }
  chs_close(c);
  return rc;
}
