/* render_stub.c - fixed stand-ins for src/render in the most-hudterm tests (and tools/most_trace while src/render has no fitting
 * yet): the call lists then depend on the back end alone. Weak, so a real src/render linked in wins. Texts always come from the real
 * src/render/text.c (chs_text_encode2).
 *
 *   fit:  chs_fit_check refuses a point outside the box (CHS_LIM_X / CHS_LIM_Y) and more polygons than max_polys (CHS_LIM_POLYS);
 *         chs_fit_drawing copies the drawing moved by box.x / box.y and cuts a polygon over max_points into fans of at most
 *         max_points points around its first point (enough for the triangles and squares of the tests; the real one cuts along the
 *         polygon's own edges). g_stub_fit keeps the options of the last fit, for the tests.
 *   C05:  w * h / 4 bytes of 0x5A (at least 1), -needed when max is too small (MOST_STUB_FIT_ONLY leaves it out)
 */
#include <stdio.h>
#include <string.h>

#include "clusterhud.h"
#include "backend.h"
#include "../../src/render/render.h"

#define WEAK __attribute__((weak))

struct chs_fit g_stub_fit;

static int stub_lim(struct chs_limit *lim, int r, uint8_t what, int32_t l, int32_t asked)
{
  if (lim) {
    memset(lim, 0, sizeof *lim);
    lim->what = what;
    lim->limit = l;
    lim->asked = asked;
  }
  return r;
}

WEAK int chs_fit_check(const struct chs_drawing *in, const struct chs_fit *f, struct chs_limit *lim)
{
  unsigned i, j;
  if (in->n_poly > f->max_polys) return stub_lim(lim, CHS_E_TOO_BIG, CHS_LIM_POLYS, f->max_polys, in->n_poly);
  for (i = 0; i < in->n_poly; i++)
    for (j = 0; j < in->poly[i].n; j++) {
      const struct chs_pt *p = &in->pt[in->poly[i].first + j];
      if (p->x < 0 || p->x > (int)f->box.w) return stub_lim(lim, CHS_E_TOO_BIG, CHS_LIM_X, p->x < 0 ? 0 : f->box.w, p->x);
      if (p->y < 0 || p->y > (int)f->box.h) return stub_lim(lim, CHS_E_TOO_BIG, CHS_LIM_Y, p->y < 0 ? 0 : f->box.h, p->y);
    }
  return CHS_OK;
}

WEAK int chs_fit_drawing(const struct chs_drawing *in, const struct chs_fit *f, struct chs_drawing *out)
{
  unsigned i, j;
  uint16_t m = f->max_points < 3 ? 3 : f->max_points;
  g_stub_fit = *f;
  if (chs_fit_check(in, f, 0) != CHS_OK) return CHS_E_TOO_BIG;
  out->n_poly = out->n_pt = 0;
  out->n_text = in->n_text;
  out->bar = in->bar;
  out->urgent = in->urgent;
  memcpy(out->text, in->text, sizeof out->text);
  for (i = 0; i < in->n_poly; i++) {
    const struct chs_draw_poly *p = &in->poly[i];
    unsigned k = 1; /* next point of the source after the fan's centre */
    do {
      unsigned take = p->n - k < (unsigned)(m - 1) ? p->n - k : (unsigned)(m - 1);
      struct chs_draw_poly *q;
      if (out->n_poly >= f->max_polys || out->n_pt + take + 1 > CHS_DRAW_POINTS) return CHS_E_TOO_BIG;
      q = &out->poly[out->n_poly++];
      *q = *p;
      q->first = out->n_pt;
      q->n = (uint16_t)(take + 1);
      out->pt[out->n_pt].x = (int16_t)(in->pt[p->first].x + f->box.x);
      out->pt[out->n_pt++].y = (int16_t)(in->pt[p->first].y + f->box.y);
      for (j = 0; j < take; j++) {
        out->pt[out->n_pt].x = (int16_t)(in->pt[p->first + k + j].x + f->box.x);
        out->pt[out->n_pt++].y = (int16_t)(in->pt[p->first + k + j].y + f->box.y);
      }
      k += take - 1; /* the next piece starts at this piece's last point */
    } while (k + 1 < p->n);
  }
  return out->n_poly;
}

#ifndef MOST_STUB_FIT_ONLY
static int fake_c05(const struct chs_picture *p, uint8_t *out, uint32_t max)
{
  uint32_t n = (uint32_t)p->w * p->h / 4;
  if (!n) n = 1;
  if (n > max) return -(int)n;
  memset(out, 0x5A, n);
  return (int)n;
}
WEAK int chs_c05_rle16(const struct chs_picture *p, uint8_t colours, uint8_t *out, uint32_t max, uint8_t *scratch)
{
  (void)colours, (void)scratch;
  return fake_c05(p, out, max);
}
WEAK int chs_c05_rle16x(const struct chs_picture *p, uint8_t colours, uint8_t bgr, uint8_t *out, uint32_t max, uint8_t *scratch)
{
  (void)colours, (void)bgr, (void)scratch;
  return fake_c05(p, out, max);
}
WEAK int chs_c05_rle32(const struct chs_picture *p, uint8_t *out, uint32_t max, uint8_t *scratch)
{
  (void)scratch;
  return fake_c05(p, out, max);
}
WEAK int chs_c05_rle32x(const struct chs_picture *p, uint8_t colours, uint16_t rgb_bits, uint8_t *out, uint32_t max, uint8_t *scratch)
{
  (void)colours;
  (void)rgb_bits;
  (void)scratch;
  return fake_c05(p, out, max);
}
int g_stub_smooth = -1, g_stub_bits = -1; /* what the last 0x81 picture was coded with (the stand-in's only) */
WEAK int chs_c05_rle32s(const struct chs_picture *p, uint8_t colours, uint16_t rgb_bits, uint8_t smooth, uint8_t *out, uint32_t max,
                        uint8_t *scratch)
{
  (void)colours;
  (void)scratch;
  g_stub_smooth = smooth;
  g_stub_bits = rgb_bits;
  return fake_c05(p, out, max);
}
#endif
