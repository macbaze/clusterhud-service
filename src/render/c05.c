/* c05.c - pictures for MOST HUDTerminal C05 (ImageAddBitmap): the two run-length codings and the colour reduction.
 *
 * The formats are those of tools/hud_c05.py of nbtevo-carplay-advanced (branch claude/f54-c05-16bit, car-tested on the MINI F54 HUD and
 * in emulation of the 6WB), written here in C; tests/render/c05_ref.py holds the reference and compares byte for byte.
 *
 *   data   [width u16 BE][height u16 BE] + the pixels run-length coded
 *   0x81   (6WB) 4 bytes a pixel in the order A, B, G, R, alpha 0 = nothing drawn; per row: 0x80|n then one pixel = that pixel n times
 *          (2..127), or n then n pixels as they are (1..127); runs never cross a row; the whole padded to 8 bytes
 *   0x83   (MINI F54 HUD and digital cluster) 16-bit pixels, big-endian ARGB1555: 0x8000 | R5 G5 B5, always opaque (a transparent pixel is
 *          sent black); every pair of neighbouring pixels swapped; one stream over all rows: 0x80|(n-1) then the pixel = that pixel n
 *          times (2..128), or n-1 then n pixels (1..128); the stream padded to 4 bytes, then every 4 bytes reversed (the decoder reads
 *          32-bit words). The width must be a multiple of 4: a picture that is not gets black pixels on its right edge and the padded
 *          width in its header.
 *
 * Transparency: alpha below CHS_C05_ALPHA (110, the reference's default) is nothing drawn, anything else is opaque.
 * The colour reduction is a median cut on RGB555, weighted by pixel count, without dithering (long runs). A 0x81 picture takes the same
 * cut (widened back to 8 bits a channel), or a fixed cut of each channel to fewer bits (rgb_bits, e.g. 0x443 = 2048 colours).
 */
#include "render.h"
#include "rutil.h"

#define CHS_C05_ALPHA 110u

static inline uint32_t row_px(const struct chs_picture *p, uint32_t i, uint32_t j)
{
  uint32_t stride = p->stride ? p->stride : (uint32_t)p->w * 4u;
  return *(const uint32_t *)((const uint8_t *)p->argb + j * stride + i * 4u);
}

/* ---- output with counting: the size is known even when it does not fit ---------------------------------------------------------- */
struct wr {
  uint8_t *out;
  uint32_t max, n;
};
static inline void put(struct wr *w, uint8_t b)
{
  if (w->n < w->max)
    w->out[w->n] = b;
  w->n++;
}

static void q_reduce(uint8_t *px, uint32_t count, uint32_t colours);

/* ---- 0x81 ------------------------------------------------------------------------------------------------------------------------- */

/* the pixel as the unit takes it, one word, bytes A B G R in memory order: 0 for nothing drawn */
static inline uint32_t abgr_of(uint32_t argb)
{
  uint32_t a = argb >> 24;
  if (a < CHS_C05_ALPHA)
    return 0;
  return 0xff000000u | (argb & 0xffu) << 16 | (argb >> 8 & 0xffu) << 8 | (argb >> 16 & 0xffu);
}
static inline void put_abgr(struct wr *w, uint32_t v)
{
  put(w, (uint8_t)(v >> 24));
  put(w, (uint8_t)(v >> 16));
  put(w, (uint8_t)(v >> 8));
  put(w, (uint8_t)v);
}

/* the colour-reduced sources of a 0x81 picture: a median cut (s16: the 16-bit pixels after q_reduce, 0 = nothing drawn) or a fixed
 * cut of each channel to fewer bits (lut: 3 x 256 bytes, R, G, B, each value rounded to its nearest level and widened back by bit
 * replication so full scale stays 255); neither: the pixel as given */
struct src32 {
  const struct chs_picture *p;
  const uint8_t *s16, *lut;
  const uint32_t *s32; /* the smoothed and cut picture (ABGR, 0 = nothing drawn), when smoothing ran */
  uint32_t w;
};
static inline uint32_t px32(const struct src32 *s, uint32_t i, uint32_t j)
{
  uint32_t v;
  if (s->s32)
    return s->s32[j * s->w + i];
  if (s->s16) {
    uint32_t k = 2u * (j * s->w + i), r, g, b;
    v = (uint32_t)s->s16[k] << 8 | s->s16[k + 1];
    if (!v)
      return 0;
    r = v >> 10 & 31u;
    g = v >> 5 & 31u;
    b = v & 31u;
    r = r << 3 | r >> 2;
    g = g << 3 | g >> 2;
    b = b << 3 | b >> 2;
    return 0xff000000u | b << 16 | g << 8 | r;
  }
  v = abgr_of(row_px(s->p, i, j));
  if (s->lut && v)
    v = 0xff000000u | (uint32_t)s->lut[512 + (v >> 16 & 0xffu)] << 16 | (uint32_t)s->lut[256 + (v >> 8 & 0xffu)] << 8 |
        s->lut[v & 0xffu];
  return v;
}

/* one channel's 256 values cut to n bits (1..7): nearest level, widened back by repeating its bits */
static void lut_bits(uint8_t *t, uint32_t n)
{
  uint32_t v, top = (1u << n) - 1u;
  for (v = 0; v < 256; v++) {
    uint32_t q = (v + (1u << (7 - n))) >> (8 - n), e, sh;
    if (q > top)
      q = top;
    e = q << (8 - n);
    for (sh = n; sh < 8; sh <<= 1)
      e |= e >> sh;
    t[v] = (uint8_t)e;
  }
}

static uint8_t q_lut32[3 * 256]; /* static work memory, as the median cut's */

/* ---- smoothing before a fixed cut (0.5.12) ----
 * A 0x81 picture is stored as runs of equal pixels, so what costs bytes is every change of colour along a row, not the number of
 * colours. Map pictures have faint texture and shading in their flat areas (building outlines, tree dots, gradients) that the cut
 * leaves as many short runs. Lee's sigma filter (J.-S. Lee, "Digital image smoothing and the sigma filter", 1983) evens those out and
 * keeps edges: each pixel becomes the mean of those of its 3 x 3 neighbours (itself included) whose every channel is within
 * SIGMA_TOL of its own; across a road edge or a letter the other side is too different to count. Two passes, then the cut, then one
 * stray pixel between two equal ones and within DESPECKLE_TOL of them takes their colour (it joins two runs into one).
 * Ten Apple Maps pictures of the 6WB HUD's map area: 82 % of the bytes of the plain 4096-colour cut, none over the picture slot
 * (3 of 10 before), text and roads unchanged. Integer only: the mean divides by 1..9 through a reciprocal table. */
#define SIGMA_TOL 20u
#define DESPECKLE_TOL 17u
#define SMOOTH_MAX_W 1024u
static uint32_t q_ring[2 * SMOOTH_MAX_W]; /* pass 2 in place: the rows above and of the pixel, as pass 1 left them */
static const uint16_t q_recip[10] = { 0, 65535u, 32768u, 21846u, 16384u, 13108u, 10923u, 9363u, 8192u, 7282u }; /* ceil(2^16/n) */

static inline uint32_t chan_far(uint32_t a, uint32_t b, uint32_t tol)
{
  uint32_t k;
  for (k = 0; k < 24; k += 8) {
    uint32_t x = a >> k & 0xffu, y = b >> k & 0xffu;
    if ((x > y ? x - y : y - x) > tol)
      return 1;
  }
  return 0;
}
/* the mean of the close neighbours of (i, j) in rows above / here / below (0 = no such row) */
static uint32_t sigma_px(const uint32_t *up, const uint32_t *mid, const uint32_t *dn, uint32_t i, uint32_t W)
{
  const uint32_t *rows[3];
  uint32_t c = mid[i], s0 = 0, s1 = 0, s2 = 0, n = 0, r, d;
  if (!c)
    return 0;
  rows[0] = up;
  rows[1] = mid;
  rows[2] = dn;
  for (r = 0; r < 3; r++) {
    if (!rows[r])
      continue;
    for (d = 0; d < 3; d++) {
      uint32_t x = i + d, v;
      if (x == 0 || x > W) /* i - 1 .. i + 1, shifted by one */
        continue;
      v = rows[r][x - 1];
      if (!v || chan_far(v, c, SIGMA_TOL))
        continue;
      s0 += v & 0xffu;
      s1 += v >> 8 & 0xffu;
      s2 += v >> 16 & 0xffu;
      n++;
    }
  }
  s0 = ((s0 + n / 2) * q_recip[n]) >> 16;
  s1 = ((s1 + n / 2) * q_recip[n]) >> 16;
  s2 = ((s2 + n / 2) * q_recip[n]) >> 16;
  return 0xff000000u | s2 << 16 | s1 << 8 | s0;
}
/* smooth, cut and despeckle the picture into buf (W x H ABGR words); 0 = too wide for the ring */
static int smooth32(const struct chs_picture *p, const uint8_t *lut, uint32_t *buf)
{
  uint32_t W = p->w, H = p->h, i, j;
  uint32_t *prev = q_ring, *cur = q_ring + SMOOTH_MAX_W, *t;
  if (W > SMOOTH_MAX_W)
    return 0;
  for (j = 0; j < H; j++) /* the picture as given, in ABGR, 0 = nothing drawn */
    for (i = 0; i < W; i++)
      buf[j * W + i] = abgr_of(row_px(p, i, j));
  /* pass 1 and pass 2: each reads the rows as the pass before left them (the ring keeps the row above and this row) */
  for (i = 0; i < 2; i++) {
    for (j = 0; j < H; j++) {
      uint32_t x, *row = buf + j * W;
      for (x = 0; x < W; x++) /* a word loop: nothing of libc is linked on the unit */
        cur[x] = row[x];
      for (x = 0; x < W; x++)
        row[x] = sigma_px(j ? prev : 0, cur, j + 1 < H ? row + W : 0, x, W);
      t = prev;
      prev = cur;
      cur = t;
    }
  }
  for (j = 0; j < H * W; j++) { /* the cut */
    uint32_t v = buf[j];
    if (v)
      buf[j] = 0xff000000u | (uint32_t)lut[512 + (v >> 16 & 0xffu)] << 16 | (uint32_t)lut[256 + (v >> 8 & 0xffu)] << 8 | lut[v & 0xffu];
  }
  for (j = 0; j < H; j++) { /* a stray pixel between two equal ones (as cut, before this step) takes their colour */
    uint32_t *row = buf + j * W, left;
    if (W < 3)
      continue;
    left = row[0];
    for (i = 1; i + 1 < W; i++) {
      uint32_t m = row[i];
      if (left && m && left == row[i + 1] && m != left && !chan_far(m, left, DESPECKLE_TOL))
        row[i] = left;
      left = m;
    }
  }
  return 1;
}

int chs_c05_rle32(const struct chs_picture *p, uint8_t *out, uint32_t max, uint8_t *scratch)
{
  return chs_c05_rle32x(p, 0, 0, out, max, scratch);
}

int chs_c05_rle32x(const struct chs_picture *p, uint8_t colours, uint16_t rgb_bits, uint8_t *out, uint32_t max, uint8_t *scratch)
{
  return chs_c05_rle32s(p, colours, rgb_bits, 0, out, max, scratch);
}

int chs_c05_rle32s(const struct chs_picture *p, uint8_t colours, uint16_t rgb_bits, uint8_t smooth, uint8_t *out, uint32_t max,
                   uint8_t *scratch)
{
  struct wr w;
  struct src32 s;
  uint32_t i, j, W, H;
  if (!p || !p->argb || !p->w || !p->h || (!out && max))
    return 0;
  W = p->w;
  H = p->h;
  s.p = p;
  s.s16 = 0;
  s.lut = 0;
  s.s32 = 0;
  s.w = W;
  if (colours >= 2 && scratch) { /* median cut, as 0x83's: on RGB555, then widened back to 8 bits a channel */
    for (j = 0; j < H; j++)
      for (i = 0; i < W; i++) {
        uint32_t v = row_px(p, i, j), px = 0;
        if (v >> 24 >= CHS_C05_ALPHA)
          px = 0x8000u | (v >> 19 & 31u) << 10 | (v >> 11 & 31u) << 5 | (v >> 3 & 31u);
        scratch[2 * (j * W + i)] = (uint8_t)(px >> 8);
        scratch[2 * (j * W + i) + 1] = (uint8_t)px;
      }
    q_reduce(scratch, W * H, colours);
    s.s16 = scratch;
  } else if (rgb_bits) { /* fixed cut: 0xRGB, bits kept per channel; 8 (or 0) = the channel untouched */
    uint32_t c, any = 0;
    for (c = 0; c < 3; c++) {
      uint32_t n = rgb_bits >> (8 - 4 * c) & 15u;
      if (n >= 1 && n <= 7) {
        lut_bits(q_lut32 + 256 * c, n);
        any = 1;
      } else
        for (i = 0; i < 256; i++)
          q_lut32[256 * c + i] = (uint8_t)i;
    }
    if (any)
      s.lut = q_lut32;
    /* smoothing: only with a cut (without one the smoothed shades would still all differ) and with room for the picture */
    if (any && smooth && scratch && ((uint32_t)(unsigned long)scratch & 3u) == 0 && smooth32(p, q_lut32, (uint32_t *)(void *)scratch))
      s.s32 = (const uint32_t *)(const void *)scratch;
  }
  w.out = out;
  w.max = max;
  w.n = 0;
  put(&w, (uint8_t)(W >> 8));
  put(&w, (uint8_t)W);
  put(&w, (uint8_t)(H >> 8));
  put(&w, (uint8_t)H);
  for (j = 0; j < H; j++) {
    i = 0;
    while (i < W) {
      uint32_t v = px32(&s, i, j), n = 1;
      while (i + n < W && px32(&s, i + n, j) == v && n < 127)
        n++;
      if (n >= 2) {
        put(&w, (uint8_t)(0x80 | n));
        put_abgr(&w, v);
        i += n;
        continue;
      }
      /* literals: up to the pixel before the next pair of equal ones */
      n = 1;
      while (i + n < W && n < 127 && (i + n + 1 >= W || px32(&s, i + n, j) != px32(&s, i + n + 1, j)))
        n++;
      put(&w, (uint8_t)n);
      {
        uint32_t q;
        for (q = 0; q < n; q++)
          put_abgr(&w, px32(&s, i + q, j));
      }
      i += n;
    }
  }
  while (w.n & 7u)
    put(&w, 0);
  return w.n > max ? -(int)w.n : (int)w.n;
}

/* ---- 0x83 ------------------------------------------------------------------------------------------------------------------------- */

/* colour reduction: static work memory (zero data), so not re-entrant */
#define Q_MAX 255u
static uint32_t q_hist[32768];
static uint16_t q_entries[32768];
static uint8_t q_lut[32768];
static uint16_t q_pal[Q_MAX + 1];
static uint32_t q_lo[Q_MAX + 1], q_hi[Q_MAX + 1], q_nbox, q_nent;

static inline uint32_t q_comp(uint16_t c, uint32_t axis)
{
  return axis == 0 ? (c >> 10) & 31u : axis == 1 ? (c >> 5) & 31u : c & 31u;
}
static uint32_t q_count(uint32_t b)
{
  uint32_t i, t = 0;
  for (i = q_lo[b]; i < q_hi[b]; i++)
    t += q_hist[q_entries[i]];
  return t;
}
/* splits box b at the count-weighted median of its widest axis (red before green before blue on a tie); 0 when it holds one colour */
static int q_split(uint32_t b)
{
  uint32_t lo = q_lo[b], hi = q_hi[b], mn[3] = { 31, 31, 31 }, mx[3] = { 0, 0, 0 }, axis = 0, a, i, j, cut, run, total = 0;
  uint32_t h32[32];
  if (hi - lo < 2)
    return 0;
  for (i = lo; i < hi; i++)
    for (a = 0; a < 3; a++) {
      uint32_t v = q_comp(q_entries[i], a);
      if (v < mn[a])
        mn[a] = v;
      if (v > mx[a])
        mx[a] = v;
    }
  for (a = 1; a < 3; a++)
    if (mx[a] - mn[a] > mx[axis] - mn[axis])
      axis = a;
  if (mx[axis] == mn[axis])
    return 0;
  for (i = 0; i < 32; i++)
    h32[i] = 0;
  for (i = lo; i < hi; i++) {
    h32[q_comp(q_entries[i], axis)] += q_hist[q_entries[i]];
    total += q_hist[q_entries[i]];
  }
  cut = mn[axis];
  run = 0;
  for (a = mn[axis]; a < mx[axis]; a++) { /* values up to cut go left */
    run += h32[a];
    cut = a;
    if (run * 2 >= total)
      break;
  }
  i = lo;
  j = hi;
  while (i < j) {
    if (q_comp(q_entries[i], axis) <= cut)
      i++;
    else {
      uint16_t t = q_entries[i];
      q_entries[i] = q_entries[--j];
      q_entries[j] = t;
    }
  }
  if (i == lo || i == hi)
    return 0;
  q_hi[b] = i;
  q_lo[q_nbox] = i;
  q_hi[q_nbox] = hi;
  q_nbox++;
  return 1;
}

/* the 16-bit pixels in px (bit 15 set, RGB555 below, 2 bytes each, high byte first) reduced to `colours` colours in place */
static void q_reduce(uint8_t *px, uint32_t count, uint32_t colours)
{
  uint32_t p, c, b;
  if (colours < 2)
    colours = 2;
  if (colours > Q_MAX)
    colours = Q_MAX;
  for (c = 0; c < 32768; c++)
    q_hist[c] = 0;
  for (p = 0; p < count; p++)
    q_hist[(px[2 * p] << 8 | px[2 * p + 1]) & 0x7fffu]++;
  q_nent = 0;
  for (c = 0; c < 32768; c++)
    if (q_hist[c])
      q_entries[q_nent++] = (uint16_t)c;
  q_nbox = 1;
  q_lo[0] = 0;
  q_hi[0] = q_nent;
  while (q_nbox < colours) {
    uint32_t best = 0, bestCount = 0;
    int any = 0;
    for (b = 0; b < q_nbox; b++) {
      uint32_t n = q_count(b);
      if (q_hi[b] - q_lo[b] >= 2 && (!any || n > bestCount)) {
        best = b;
        bestCount = n;
        any = 1;
      }
    }
    if (!any)
      break;
    if (!q_split(best)) { /* the biggest cannot be split: the others once, the first that can */
      int did = 0;
      for (b = 0; b < q_nbox && !did; b++)
        if (b != best)
          did = q_split(b);
      if (!did)
        break;
    }
  }
  for (b = 0; b < q_nbox; b++) {
    uint32_t s[3] = { 0, 0, 0 }, n = 0, i;
    for (i = q_lo[b]; i < q_hi[b]; i++) {
      uint16_t col = q_entries[i];
      uint32_t k = q_hist[col];
      s[0] += q_comp(col, 0) * k;
      s[1] += q_comp(col, 1) * k;
      s[2] += q_comp(col, 2) * k;
      n += k;
      q_lut[col] = (uint8_t)b;
    }
    q_pal[b] = (uint16_t)(0x8000u | chs_r_udiv(s[0], n) << 10 | chs_r_udiv(s[1], n) << 5 | chs_r_udiv(s[2], n));
  }
  for (p = 0; p < count; p++) {
    uint16_t v;
    if (!px[2 * p] && !px[2 * p + 1])
      continue; /* transparent (top bit clear) stays transparent */
    v = q_pal[q_lut[(px[2 * p] << 8 | px[2 * p + 1]) & 0x7fffu]];
    px[2 * p] = (uint8_t)(v >> 8);
    px[2 * p + 1] = (uint8_t)v;
  }
}

int chs_c05_rle16(const struct chs_picture *p, uint8_t colours, uint8_t *out, uint32_t max, uint8_t *scratch)
{
  return chs_c05_rle16x(p, colours, 0, out, max, scratch);
}

int chs_c05_rle16x(const struct chs_picture *p, uint8_t colours, uint8_t bgr, uint8_t *out, uint32_t max, uint8_t *scratch)
{
  struct wr w;
  uint32_t i, j, W, H, PW, k, hdr = 4;
  if (!p || !p->argb || !p->w || !p->h || !scratch || (!out && max))
    return 0;
  W = p->w;
  H = p->h;
  PW = (W + 3u) & ~3u;
  for (j = 0; j < H; j++)
    for (i = 0; i < W; i++) {
      uint32_t v = row_px(p, i, j), a = v >> 24, px = 0; /* 1-5-5-5: the top bit is the pixel's alpha (test 2026-12-11; was 0x8000, black) */
      if (a >= CHS_C05_ALPHA)
        px = bgr ? 0x8000u | (v >> 3 & 31u) << 10 | (v >> 11 & 31u) << 5 | (v >> 19 & 31u)
                 : 0x8000u | (v >> 19 & 31u) << 10 | (v >> 11 & 31u) << 5 | (v >> 3 & 31u);
      scratch[2 * (j * W + i)] = (uint8_t)(px >> 8);
      scratch[2 * (j * W + i) + 1] = (uint8_t)px;
    }
  if (colours)
    q_reduce(scratch, W * H, colours);
  w.out = out;
  w.max = max;
  w.n = 0;
  put(&w, (uint8_t)(PW >> 8));
  put(&w, (uint8_t)PW);
  put(&w, (uint8_t)(H >> 8));
  put(&w, (uint8_t)H);
  /* the pixel at column c of row j with the neighbouring pairs swapped; black beyond the picture's width */
#define PX16(c, jj) (((c) ^ 1u) < W ? (uint32_t)(scratch[2 * ((jj) * W + ((c) ^ 1u))] << 8 | scratch[2 * ((jj) * W + ((c) ^ 1u)) + 1]) : 0x8000u)
  for (j = 0; j < H; j++) {
    i = 0;
    while (i < PW) {
      uint32_t v = PX16(i, j), n = 1;
      while (i + n < PW && PX16(i + n, j) == v && n < 128)
        n++;
      if (n >= 2) {
        put(&w, (uint8_t)(0x80 | (n - 1)));
        put(&w, (uint8_t)(v >> 8));
        put(&w, (uint8_t)v);
        i += n;
        continue;
      }
      n = 1;
      while (i + n < PW && n < 128 && (i + n + 1 >= PW || PX16(i + n, j) != PX16(i + n + 1, j)))
        n++;
      put(&w, (uint8_t)(n - 1));
      for (k = 0; k < n; k++) {
        uint32_t q = PX16(i + k, j);
        put(&w, (uint8_t)(q >> 8));
        put(&w, (uint8_t)q);
      }
      i += n;
    }
  }
#undef PX16
  while ((w.n - hdr) & 3u)
    put(&w, 0);
  if (w.n > max)
    return -(int)w.n;
  for (k = hdr; k < w.n; k += 4) { /* every 4 bytes reversed */
    uint8_t a = out[k], b = out[k + 1];
    out[k] = out[k + 3];
    out[k + 1] = out[k + 2];
    out[k + 2] = b;
    out[k + 3] = a;
  }
  return (int)w.n;
}
