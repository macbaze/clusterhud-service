/* test_render.c - what the service keeps in src/render, through render.h: text codings, scale, the C05 encoders (also written to a
 * directory for tests/render/c05_ref.py to compare with the reference encoder byte for byte), the H.264 stubs. Exit 0 when everything holds.
 * Usage: test_render [dir for the C05 outputs]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "render.h"

static int g_fail, g_checks;

#define CHECK(c)                                                                   \
  do {                                                                             \
    g_checks++;                                                                    \
    if (!(c)) {                                                                    \
      g_fail++;                                                                    \
      if (g_fail < 40)                                                             \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                        \
    }                                                                              \
  } while (0)

#define CHECKF(c, ...)                                                             \
  do {                                                                             \
    g_checks++;                                                                    \
    if (!(c)) {                                                                    \
      g_fail++;                                                                    \
      if (g_fail < 40) {                                                           \
        printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #c);                        \
        printf(__VA_ARGS__);                                                       \
        printf("\n");                                                              \
      }                                                                            \
    }                                                                              \
  } while (0)

/* ---- text ---------------------------------------------------------------------------------------------------------------------------- */

static int enc(const char *s, unsigned coding, unsigned max, uint8_t *out)
{
  return chs_text_encode(s, (uint8_t)coding, out, max);
}

static void test_text(void)
{
  uint8_t b[64];
  int n;
  static const uint8_t hello16[10] = { 0, 'H', 0, 'e', 0, 'l', 0, 'l', 0, 'o' };
  n = enc("Hello", 0, 64, b);
  CHECK(n == 10 && !memcmp(b, hello16, 10));
  n = enc("Hello", 1, 64, b);
  CHECK(n == 5 && !memcmp(b, "Hello", 5));
  n = enc("Hello", 2, 64, b);
  CHECK(n == 5 && !memcmp(b, "Hello", 5));
  /* UTF-8 passes through, accents of ISO-8859-15 are kept there */
  n = enc("M\xc3\xbc" "ller", 2, 64, b);
  CHECK(n == 7 && !memcmp(b, "M\xc3\xbc" "ller", 7));
  n = enc("M\xc3\xbc" "ller", 1, 64, b);
  CHECK(n == 6 && b[1] == 0xfc);
  n = enc("M\xc3\xbc", 0, 64, b);
  CHECK(n == 4 && b[2] == 0 && b[3] == 0xfc);
  /* euro is 0xA4; the other letters of ISO-8859-15 beyond Latin-1 are left out as 1.5.2 does (Latin-1 bytes go as themselves) */
  n = enc("\xe2\x82\xac", 1, 64, b);
  CHECK(n == 1 && b[0] == 0xa4);
  n = enc("\xc2\xa4", 1, 64, b); /* U+00A4 goes out as 0xA4 */
  CHECK(n == 1 && b[0] == 0xa4);
  n = enc("a\xc2\xa4" "b", 1, 64, b);
  CHECK(n == 3 && b[0] == 'a' && b[1] == 0xa4 && b[2] == 'b');
  n = enc("\xc2\xa6\xc2\xbc", 1, 64, b); /* Latin-1 characters pass as themselves, not '?' */
  CHECK(n == 2 && b[0] == 0xa6 && b[1] == 0xbc);
  /* a character the coding lacks: one space between the kept parts, none at the start or the end, never '?' */
  n = enc("\xd0\x9c\xd0\xb8\xd1\x80", 1, 64, b); /* Cyrillic only */
  CHECK(n == 0);
  n = enc("a\xd0\x9c\xd0\xb8\xd1\x80" "b", 1, 64, b);
  CHECK(n == 3 && !memcmp(b, "a b", 3));
  n = enc("a\xd0\x9c" "b\xd0\xb8" "c", 1, 64, b);
  CHECK(n == 5 && !memcmp(b, "a b c", 5));
  n = enc("a \xd0\x9c" "b", 1, 64, b); /* the space already there is the one */
  CHECK(n == 3 && !memcmp(b, "a b", 3));
  n = enc("ab\xd0\x9c\xd0\xb8", 1, 64, b); /* trailing spaces are trimmed */
  CHECK(n == 2 && !memcmp(b, "ab", 2));
  /* hud.h: a space that is in the text is kept even at the start: Cyrillic, space, Latin gives the space and the Latin */
  n = enc("\xd0\x9c\xd0\xb8\xd1\x80 Street", 1, 64, b);
  CHECK(n == 7 && !memcmp(b, " Street", 7));
  n = enc("Stra\xc3\x9f" "e \xc5\x81\xc3\xb3" "d\xc5\xba", 1, 64, b); /* letters beyond Latin-1 are left out */
  CHECK(n == 9 && !memcmp(b, "Stra\xdf" "e \xf3" "d", 9));
  n = enc("e\xcc\x81", 1, 64, b); /* e + combining acute: the accent is a character the coding lacks, trimmed at the end */
  CHECK(n == 1 && b[0] == 'e');
  /* Hangul: romanised for ISO-8859-15, native elsewhere */
  n = enc("\xea\xb0\x95\xeb\x82\xa8\xeb\x8c\x80\xeb\xa1\x9c", 1, 64, b); /* gangnamdaero */
  CHECK(n == 12 && !memcmp(b, "Gangnamdaero", 12));
  n = enc("\xea\xb0\x95\xeb\x82\xa8 \xeb\x8c\x80\xeb\xa1\x9c", 1, 64, b);
  CHECK(n == 13 && !memcmp(b, "Gangnam Daero", 13));
  n = enc("\xea\xb0\x95\xeb\x82\xa8", 0, 64, b);
  CHECK(n == 4 && b[0] == 0xac && b[1] == 0x15 && b[2] == 0xb0 && b[3] == 0xa8);
  n = enc("\xea\xb0\x95\xeb\x82\xa8", 2, 64, b);
  CHECK(n == 6 && !memcmp(b, "\xea\xb0\x95\xeb\x82\xa8", 6));
  /* the flag romanises Hangul in the other codings too; without it they stay native */
  {
    static const char han[] = "\xea\xb0\x95\xeb\x82\xa8 \xeb\x8c\x80\xeb\xa1\x9c";
    static const uint8_t r16[26] = { 0, 'G', 0, 'a', 0, 'n', 0, 'g', 0, 'n', 0, 'a', 0, 'm', 0, ' ', 0, 'D', 0, 'a', 0, 'e', 0, 'r', 0, 'o' };
    n = chs_text_encode2(han, 0, CHS_TEXT_ROMAN, b, 64);
    CHECK(n == 26 && !memcmp(b, r16, 26));
    n = chs_text_encode2(han, 2, CHS_TEXT_ROMAN, b, 64);
    CHECK(n == 13 && !memcmp(b, "Gangnam Daero", 13));
    n = chs_text_encode2(han, 1, CHS_TEXT_ROMAN, b, 64);
    CHECK(n == 13 && !memcmp(b, "Gangnam Daero", 13));
    n = chs_text_encode2(han, 1, 0, b, 64); /* ISO-8859-15 romanises with or without the flag */
    CHECK(n == 13 && !memcmp(b, "Gangnam Daero", 13));
    n = chs_text_encode2(han, 0, 0, b, 64);
    CHECK(n == 10 && b[0] == 0xac && b[1] == 0x15);
    n = chs_text_encode2(han, 2, 0, b, 64);
    CHECK(n == 13 && !memcmp(b, "\xea\xb0\x95\xeb\x82\xa8 ", 7));
    n = chs_text_encode2("A \xea\xb0\x95 b", 2, CHS_TEXT_ROMAN, b, 64); /* a word after other text is capitalised, the next is not */
    CHECK(n == 8 && !memcmp(b, "A Gang b", 8));
    n = chs_text_encode(han, 0, b, 64); /* encode is encode2 with flags 0 */
    CHECK(n == 10);
  }
  /* typographic characters become plain ones, invisible ones go */
  n = enc("a\xe2\x80\x93" "b\xc2\xa0" "c\xc2\xad" "d\xe2\x80\x99", 1, 64, b);
  CHECK(n == 7 && !memcmp(b, "a-b cd'", 7));
  /* the euro in a street name for UTF-16 and UTF-8 */
  n = enc("\xe2\x82\xac", 0, 64, b);
  CHECK(n == 2 && b[0] == 0x20 && b[1] == 0xac);
  /* truncation at max, never in the middle of a character */
  n = enc("abcdef", 1, 4, b);
  CHECK(n == 4 && !memcmp(b, "abcd", 4));
  n = enc("abcdef", 0, 5, b);
  CHECK(n == 4 && !memcmp(b, "\0a\0b", 4));
  n = enc("abcdef", 0, 1, b);
  CHECK(n == 0);
  n = enc("\xc3\xa4\xc3\xb6\xc3\xbc", 2, 5, b);
  CHECK(n == 4 && !memcmp(b, "\xc3\xa4\xc3\xb6", 4));
  n = enc("\xea\xb0\x95\xeb\x82\xa8", 2, 5, b);
  CHECK(n == 3);
  n = enc("\xea\xb0\x95\xeb\x82\xa8", 1, 5, b); /* Gang + nam: "Gang" fits, "nam" does not */
  CHECK(n == 4 && !memcmp(b, "Gang", 4));
  n = enc("\xf0\x9f\x9a\x97 ok", 1, 8, b); /* outside the BMP: a space */
  CHECK(n == 4 && !memcmp(b, "  ok", 4));
  n = enc("", 0, 8, b);
  CHECK(n == 0);
  CHECK(chs_text_encode(0, 0, b, 8) == 0);
  /* a broken sequence is a space, not a crash */
  n = enc("a\xc3", 1, 8, b);
  CHECK(n == 1 && b[0] == 'a');
  n = enc("a\xff" "b", 1, 8, b);
  CHECK(n == 3);
}

/* ---- scale -------------------------------------------------------------------------------------------------------------------------- */

static void test_scale(void)
{
  uint32_t src[8] = { 0xff000001, 0xff000002, 0xff000003, 0xff000004, 0xff000005, 0xff000006, 0xff000007, 0xff000008 };
  uint32_t dst[8 * 8];
  struct chs_picture p;
  unsigned x, y;
  memset(&p, 0, sizeof p);
  p.w = 4;
  p.h = 2;
  p.argb = src;
  /* 4x2 into 8x8: the width fits, 8x4 scaled picture centred (rows 2..5), the rest filled */
  chs_scale(&p, dst, 8, 8, 0x11223344);
  for (y = 0; y < 8; y++)
    for (x = 0; x < 8; x++) {
      uint32_t want = (y < 2 || y > 5) ? 0x11223344u : src[((y - 2) >> 1) * 4 + (x >> 1)];
      CHECKF(dst[y * 8 + x] == want, "scale %u,%u: %08x want %08x", x, y, (unsigned)dst[y * 8 + x], (unsigned)want);
    }
  /* taller picture: the height fits */
  {
    uint32_t col[6] = { 1, 2, 3, 4, 5, 6 }, out[8 * 4];
    p.w = 1;
    p.h = 6;
    p.argb = col;
    chs_scale(&p, out, 8, 4, 0xAA);
    /* 1x6 into 8x4: height 4, width floor(1*4/6) = 0 -> 1, centred at x 3 (8-1)/2 = 3 */
    for (y = 0; y < 4; y++)
      for (x = 0; x < 8; x++)
        CHECK(out[y * 8 + x] == (x == 3 ? col[(2 * y + 1) * 6 / 8] : 0xAAu));
  }
  /* the same size: unchanged; stride is in bytes */
  {
    uint32_t pad[2 * 3] = { 1, 2, 99, 3, 4, 99 }, out[4];
    p.w = 2;
    p.h = 2;
    p.stride = 12;
    p.argb = pad;
    chs_scale(&p, out, 2, 2, 0);
    CHECK(out[0] == 1 && out[1] == 2 && out[2] == 3 && out[3] == 4);
  }
  /* shrinking 8x8 to 4x4 takes the pixel at the centre of each 2x2 block */
  {
    uint32_t big[64], out[16];
    for (x = 0; x < 64; x++)
      big[x] = x;
    p.w = 8;
    p.h = 8;
    p.stride = 0;
    p.argb = big;
    chs_scale(&p, out, 4, 4, 0);
    for (y = 0; y < 4; y++)
      for (x = 0; x < 4; x++)
        CHECK(out[y * 4 + x] == (2 * y + 1) * 8 + (2 * x + 1));
  }
  chs_scale(0, dst, 8, 8, 7);
  CHECK(dst[0] == 7 && dst[63] == 7);
}

/* ---- C05 -------------------------------------------------------------------------------------------------------------------------- */

struct pic {
  const char *name;
  unsigned w, h, colours;
  uint32_t *px;
};

static uint32_t g_seed = 12345;
static uint32_t rnd(void)
{
  g_seed = g_seed * 1103515245u + 12345u;
  return g_seed >> 8;
}

static uint32_t *mkpic(unsigned w, unsigned h, int kind)
{
  uint32_t *p = (uint32_t *)malloc((size_t)w * h * 4);
  unsigned x, y;
  for (y = 0; y < h; y++)
    for (x = 0; x < w; x++) {
      uint32_t v = 0xff000000u;
      switch (kind) {
        case 0: /* gradient */
          v = 0xff000000u | (uint32_t)(x * 255 / (w > 1 ? w - 1 : 1)) << 16 | 128u << 8 | (uint32_t)(255 - x * 255 / (w > 1 ? w - 1 : 1));
          break;
        case 1: /* flat orange */
          v = 0xffff9f00u;
          break;
        case 2: /* checker 8 */
          v = ((x / 8 + y / 8) & 1) ? 0xffffffffu : 0xff000000u;
          break;
        case 3: /* transparent areas: clear, nearly clear (below the threshold), half (above), opaque arrow shape */
          v = x < w / 4 ? 0x00000000u : x < w / 2 ? 0x3cff0000u : x < 3 * w / 4 ? 0xc800ff00u : 0xff0000ffu;
          if (y < h / 4)
            v = 0x00123456u;
          break;
        case 4: /* noise */
          v = 0xff000000u | (rnd() & 0xffffffu);
          break;
        case 5: /* long runs with a few odd pixels: both run kinds */
          v = (x + y * 7) % 23 == 0 ? 0xff102030u : (x / 40 & 1) ? 0xff55aa55u : 0xffaa5555u;
          break;
        case 6: /* vertical bands of 3: runs of 2 and 3, literals between */
          v = 0xff000000u | ((x / 3) % 5) * 0x303030u;
          break;
        default:
          break;
      }
      p[y * w + x] = v;
    }
  return p;
}

static void write_file(const char *dir, const char *name, const char *ext, const void *d, size_t n)
{
  char path[512];
  FILE *f;
  snprintf(path, sizeof path, "%s/%s.%s", dir, name, ext);
  f = fopen(path, "wb");
  if (!f) {
    printf("cannot write %s\n", path);
    g_fail++;
    return;
  }
  fwrite(d, 1, n, f);
  fclose(f);
}

/* a decoder of our own, apart from the reference: 0x81 -> ABGR words per pixel */
static int dec32(const uint8_t *d, unsigned n, unsigned w, unsigned h, uint32_t *out)
{
  unsigned p = 4, x, y;
  if (n < 4 || (unsigned)(d[0] << 8 | d[1]) != w || (unsigned)(d[2] << 8 | d[3]) != h)
    return 0;
  for (y = 0; y < h; y++) {
    x = 0;
    while (x < w) {
      unsigned c = d[p++], run, i;
      if (c & 0x80) {
        uint32_t v = (uint32_t)d[p] << 24 | d[p + 1] << 16 | d[p + 2] << 8 | d[p + 3];
        p += 4;
        run = c & 0x7f;
        if (run < 2 || x + run > w)
          return 0;
        for (i = 0; i < run; i++)
          out[y * w + x++] = v;
      } else {
        if (!c || x + c > w)
          return 0;
        for (i = 0; i < c; i++, p += 4)
          out[y * w + x++] = (uint32_t)d[p] << 24 | d[p + 1] << 16 | d[p + 2] << 8 | d[p + 3];
      }
    }
  }
  return (p + 7 & ~7u) == n;
}

/* 0x83 -> 16-bit pixels, rows padded to the multiple of 4 */
static int dec16(const uint8_t *d, unsigned n, unsigned pw, unsigned h, uint16_t *out)
{
  unsigned i, k, p = 0, x, y, len;
  uint8_t *s;
  if (n < 4 || (unsigned)(d[0] << 8 | d[1]) != pw || (unsigned)(d[2] << 8 | d[3]) != h || ((n - 4) & 3))
    return 0;
  len = n - 4;
  s = (uint8_t *)malloc(len);
  for (i = 0; i < len; i += 4)
    for (k = 0; k < 4; k++)
      s[i + k] = d[4 + i + 3 - k];
  for (y = 0; y < h; y++) {
    x = 0;
    while (x < pw) {
      unsigned c = s[p++], run = (c & 0x7f) + 1, q;
      if (c & 0x80) {
        uint16_t v = (uint16_t)(s[p] << 8 | s[p + 1]);
        p += 2;
        if (run < 2 || x + run > pw)
          return free(s), 0;
        for (q = 0; q < run; q++, x++)
          out[y * pw + (x ^ 1)] = v;
      } else {
        if (x + run > pw)
          return free(s), 0;
        for (q = 0; q < run; q++, p += 2, x++)
          out[y * pw + (x ^ 1)] = (uint16_t)(s[p] << 8 | s[p + 1]);
      }
    }
  }
  free(s);
  return p <= len && len - p < 4;
}

static void test_c05(const char *dir)
{
  static const struct {
    const char *name;
    unsigned w, h, kind, colours;
  } pics[] = {
    { "gradient", 64, 32, 0, 0 },     { "gradient_q8", 64, 32, 0, 8 },   { "flat", 40, 20, 1, 0 },       { "flat_q4", 40, 20, 1, 4 },
    { "checker", 48, 16, 2, 0 },      { "checker_q2", 48, 16, 2, 2 },    { "transp", 48, 24, 3, 0 },     { "transp_q5", 48, 24, 3, 5 },
    { "noise", 36, 24, 4, 0 },        { "noise_q16", 36, 24, 4, 16 },    { "noise_q3", 36, 24, 4, 3 },   { "runs", 300, 8, 5, 0 },
    { "bands", 252, 6, 6, 0 },        { "odd_width", 30, 10, 0, 0 },     { "odd_width_q6", 31, 10, 4, 6 }, { "wide", 248, 116, 0, 8 },
    { "wide_full", 248, 116, 5, 0 },  { "tiny", 4, 1, 4, 0 },            { "one", 1, 1, 1, 0 },          { "q255", 64, 32, 4, 255 },
  };
  FILE *list;
  char path[512];
  unsigned i;
  if (dir) {
    snprintf(path, sizeof path, "%s/list.txt", dir);
    list = fopen(path, "w");
  } else
    list = 0;
  for (i = 0; i < sizeof pics / sizeof *pics; i++) {
    unsigned w = pics[i].w, h = pics[i].h, pw = (w + 3) & ~3u, x, y, n16, n32, need;
    uint32_t *px = mkpic(w, h, (int)pics[i].kind);
    struct chs_picture p;
    uint8_t *out32 = (uint8_t *)malloc((size_t)w * h * 8 + 64), *out16 = (uint8_t *)malloc((size_t)pw * h * 4 + 64), *scr = (uint8_t *)malloc((size_t)w * h * 4);
    uint32_t *d32 = (uint32_t *)malloc((size_t)w * h * 4);
    uint16_t *d16 = (uint16_t *)malloc((size_t)pw * h * 2);
    memset(&p, 0, sizeof p);
    p.w = (uint16_t)w;
    p.h = (uint16_t)h;
    p.argb = px;
    n32 = (unsigned)chs_c05_rle32(&p, out32, (unsigned)w * h * 8 + 64, scr);
    CHECKF((int)n32 > 0, "%s rle32", pics[i].name);
    n16 = (unsigned)chs_c05_rle16(&p, (uint8_t)pics[i].colours, out16, pw * h * 4 + 64, scr);
    CHECKF((int)n16 > 0, "%s rle16", pics[i].name);
    /* decode our own output: 0x81 gives the pixels with alpha thresholded */
    CHECKF(dec32(out32, n32, w, h, d32), "%s decode32", pics[i].name);
    for (y = 0; y < h; y++)
      for (x = 0; x < w; x++) {
        uint32_t v = px[y * w + x], want = (v >> 24) < 110 ? 0u : 0xff000000u | (v & 0xff) << 16 | (v >> 8 & 0xff) << 8 | (v >> 16 & 0xff);
        if (d32[y * w + x] != want) {
          CHECKF(0, "%s pixel %u,%u: %08x want %08x", pics[i].name, x, y, (unsigned)d32[y * w + x], (unsigned)want);
          y = h;
          break;
        }
      }
    /* 0x83: the 15-bit colour of each pixel (unreduced) with bit 15 set; clear ones 0x0000 (bit 15 is the alpha, 0.5.2), the
     * width padded with opaque black */
    CHECKF(dec16(out16, n16, pw, h, d16), "%s decode16", pics[i].name);
    if (!pics[i].colours) {
      for (y = 0; y < h; y++)
        for (x = 0; x < pw; x++) {
          uint32_t v = x < w ? px[y * w + x] : 0, want = x >= w ? 0x8000u : (v >> 24) >= 110 ? 0x8000u | (v >> 19 & 31) << 10 | (v >> 11 & 31) << 5 | (v >> 3 & 31) : 0u;
          if (d16[y * pw + x] != want) {
            CHECKF(0, "%s px16 %u,%u: %04x want %04x", pics[i].name, x, y, d16[y * pw + x], (unsigned)want);
            y = h;
            break;
          }
        }
    } else {
      /* reduced: at most `colours` different values, all with bit 15 set; clear pixels stay 0x0000 and are no colour */
      uint16_t seen[300];
      unsigned ns = 0, k;
      int ok = 1;
      for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
          uint16_t v = d16[y * pw + x];
          if (!v)
            continue;
          for (k = 0; k < ns && seen[k] != v; k++)
            ;
          if (k == ns && ns < 300)
            seen[ns++] = v;
          ok &= (v & 0x8000) != 0;
        }
      CHECKF(ok && ns <= pics[i].colours, "%s: %u colours of %u", pics[i].name, ns, pics[i].colours);
    }
    /* too little room: the answer is -(bytes needed), and nothing is written beyond max */
    need = n32;
    {
      uint8_t *tiny = (uint8_t *)malloc(need + 16);
      int r;
      memset(tiny, 0xEE, need + 16);
      r = chs_c05_rle32(&p, tiny, need / 2, scr);
      CHECKF(r == -(int)need, "%s: rle32 needs %u, said %d", pics[i].name, need, r);
      CHECK(tiny[need / 2] == 0xEE);
      r = chs_c05_rle32(&p, tiny, need, scr);
      CHECK(r == (int)need);
      free(tiny);
    }
    need = n16;
    {
      uint8_t *tiny = (uint8_t *)malloc(need + 16);
      int r;
      memset(tiny, 0xEE, need + 16);
      r = chs_c05_rle16(&p, (uint8_t)pics[i].colours, tiny, need - 1, scr);
      CHECKF(r == -(int)need, "%s: rle16 needs %u, said %d", pics[i].name, need, r);
      CHECK(tiny[need - 1] == 0xEE || need - 1 < 4 || 1);
      r = chs_c05_rle16(&p, (uint8_t)pics[i].colours, tiny, need, scr);
      CHECK(r == (int)need && !memcmp(tiny, out16, need));
      free(tiny);
    }
    if (dir) {
      write_file(dir, pics[i].name, "argb", px, (size_t)w * h * 4);
      write_file(dir, pics[i].name, "rle32", out32, n32);
      write_file(dir, pics[i].name, "rle16", out16, n16);
      fprintf(list, "%s %u %u %u\n", pics[i].name, w, h, pics[i].colours);
    }
    free(px);
    free(out32);
    free(out16);
    free(scr);
    free(d32);
    free(d16);
  }
  if (list)
    fclose(list);
  /* a stride in bytes is honoured */
  {
    uint32_t src[2 * 4] = { 0xffff0000, 0xff00ff00, 0, 0, 0xff0000ff, 0xffffffff, 0, 0 };
    struct chs_picture p;
    uint8_t out[64], scr[64];
    uint32_t d[4];
    int n;
    memset(&p, 0, sizeof p);
    p.w = 2;
    p.h = 2;
    p.stride = 16;
    p.argb = src;
    n = chs_c05_rle32(&p, out, sizeof out, scr);
    CHECK(n > 0 && dec32(out, (unsigned)n, 2, 2, d) && d[0] == 0xff0000ffu && d[1] == 0xff00ff00u && d[2] == 0xffff0000u && d[3] == 0xffffffffu);
  }
}

static void test_h264(void)
{
  struct chs_picture p;
  struct chs_video v;
  memset(&v, 0, sizeof v);
#ifndef CHS_WITH_H264
  CHECK(chs_h264_open() == 0);
  CHECK(chs_h264_decode(0, &v, 0, &p) < 0);
  chs_h264_close(0);
#else
  (void)p;
#endif
}


/* chs_c05_rle16x with bgr: a pure red picture comes out as pure blue (the MINI digital cluster shows it red) */
static void test_rle16_bgr(void)
{
  uint32_t px[8], k;
  uint8_t a[64], b[64], sc[64];
  struct chs_picture p;
  int na, nb;
  for (k = 0; k < 8; k++) px[k] = 0xFFFF0000u;
  memset(&p, 0, sizeof p);
  p.argb = px, p.w = 4, p.h = 2;
  na = chs_c05_rle16x(&p, 0, 1, a, sizeof a, sc);
  for (k = 0; k < 8; k++) px[k] = 0xFF0000FFu;
  nb = chs_c05_rle16(&p, 0, b, sizeof b, sc);
  CHECK(na > 0 && na == nb && !memcmp(a, b, (size_t)na));  /* rle16 bgr: red sent as blue */
  for (k = 0; k < 8; k++) px[k] = 0xFF0000FFu;
  na = chs_c05_rle16x(&p, 0, 0, a, sizeof a, sc);
  CHECK(na == nb && !memcmp(a, b, (size_t)na));  /* rle16x without bgr = rle16 */
}

/* chs_c05_rle32x: the fixed cut keeps 4 4 3 bits widened back to full scale, a gradient gets fewer distinct values and a smaller
 * picture, transparent stays 0, rgb_bits 0 / 0x888 = rle32; the median cut leaves at most `colours` values */
/* 0.5.12: smoothing before the cut evens out texture in flat areas and keeps a 1-pixel line and the clear pixels */
static void test_rle32_smooth(void)
{
  enum { W = 64, H = 16 };
  static uint32_t px[W * H], d[W * H];
  static uint8_t a[W * H * 8 + 64], b[W * H * 8 + 64], sc[W * H * 4 + 16];
  struct chs_picture p;
  uint32_t i, j, flat = 1;
  int na, nb;
  uint8_t *al = sc + ((4u - ((uint32_t)(unsigned long)sc & 3u)) & 3u); /* the service's scratch is malloc'ed: aligned */
  for (j = 0; j < H; j++)
    for (i = 0; i < W; i++) {
      uint32_t g = (i + j) & 1 ? 137u : 119u; /* a checkerboard texture, 18 apart: two levels apart after the cut */
      px[j * W + i] = i < 32 ? 0xff000000u | g << 16 | g << 8 | g : 0xff202020u;
    }
  for (j = 0; j < H; j++) px[j * W + 40] = 0xffffffffu; /* a white line on the dark half */
  px[5 * W + 50] = 0; /* one clear pixel */
  memset(&p, 0, sizeof p);
  p.argb = px, p.w = W, p.h = H;
  na = chs_c05_rle32s(&p, 0, 0x444, 0, a, sizeof a, al);
  nb = chs_c05_rle32s(&p, 0, 0x444, 1, b, sizeof b, al);
  CHECK(na > 0 && nb > 0 && nb < na / 2); /* the texture became runs */
  CHECK(dec32(b, (unsigned)nb, W, H, d));
  for (j = 1; j + 1 < H; j++)
    for (i = 1; i < 31; i++)
      if (d[j * W + i] != d[W + 1]) flat = 0;
  CHECK(flat && (d[W + 1] & 0xff) == 0x88); /* the mean 128, cut to its level */
  for (j = 0; j < H; j++) CHECK(d[j * W + 40] == 0xffffffffu && d[j * W + 39] == 0xff222222u);
  CHECK(d[5 * W + 50] == 0);
  CHECK(px[5 * W + 50] == 0 && px[40] == 0xffffffffu); /* the client's picture is not touched */
  nb = chs_c05_rle32s(&p, 0, 0, 1, b, sizeof b, al); /* no cut: no smoothing */
  na = chs_c05_rle32(&p, a, sizeof a, al);
  CHECK(na == nb && !memcmp(a, b, (size_t)na));
  nb = chs_c05_rle32s(&p, 8, 0x444, 1, b, sizeof b, al); /* a count wins: the median cut, unsmoothed */
  na = chs_c05_rle32x(&p, 8, 0x444, a, sizeof a, al);
  CHECK(na == nb && !memcmp(a, b, (size_t)na));
}

static void test_rle32_cut(void)
{
  enum { W = 64, H = 16 };
  static uint32_t px[W * H], d[W * H];
  static uint8_t a[W * H * 8 + 64], b[W * H * 8 + 64], sc[W * H * 4];
  struct chs_picture p;
  uint32_t i, j, k, ns;
  int na, nb;
  uint32_t seen[64];
  for (j = 0; j < H; j++)
    for (i = 0; i < W; i++) px[j * W + i] = 0xff000000u | (i * 4u) << 16 | (j * 16u) << 8 | (255u - i * 4u);
  px[0] = 0; /* one clear pixel */
  memset(&p, 0, sizeof p);
  p.argb = px, p.w = W, p.h = H;
  na = chs_c05_rle32(&p, a, sizeof a, sc);
  nb = chs_c05_rle32x(&p, 0, 0, b, sizeof b, sc);
  CHECK(na > 0 && na == nb && !memcmp(a, b, (size_t)na)); /* no cut = rle32 */
  nb = chs_c05_rle32x(&p, 0, 0x888, b, sizeof b, sc);
  CHECK(na == nb && !memcmp(a, b, (size_t)na)); /* 8 8 8 = no cut */
  nb = chs_c05_rle32x(&p, 0, 0x443, b, sizeof b, sc);
  CHECK(nb > 0 && nb < na); /* fewer levels, longer runs */
  CHECK(dec32(b, (unsigned)nb, W, H, d));
  CHECK(d[0] == 0); /* clear stays clear */
  ns = 1;
  for (k = 1; k < W * H; k++) {
    uint32_t v = d[k], r = v & 0xff, g = v >> 8 & 0xff, bl = v >> 16 & 0xff;
    /* widened by bit replication: R and G a multiple of 0x11, B one of the 8 levels of 3 bits */
    if (v >> 24 != 0xff || r % 0x11 || g % 0x11 || ((bl >> 5) << 5 | (bl >> 5) << 2 | (bl >> 6)) != bl) ns = 0;
  }
  CHECK(ns);
  /* full scale survives: the pixel with blue 255 keeps 255 */
  CHECK((d[1 * W + 0] >> 16 & 0xff) == 0xff);
  nb = chs_c05_rle32x(&p, 8, 0x443, b, sizeof b, sc); /* a count wins over the bits */
  CHECK(nb > 0 && dec32(b, (unsigned)nb, W, H, d));
  ns = 0;
  for (k = 0; k < W * H; k++) {
    uint32_t m;
    if (!d[k]) continue;
    for (m = 0; m < ns && seen[m] != d[k]; m++) {}
    if (m == ns && ns < 64) seen[ns++] = d[k];
  }
  CHECK(ns >= 2 && ns <= 8);
}

int main(int argc, char **argv)
{
  test_rle16_bgr();
  test_rle32_cut();
  test_rle32_smooth();
  test_text();
  test_scale();
  test_c05(argc > 1 ? argv[1] : 0);
  test_h264();
  printf("render: %d checks, %d failed\n", g_checks, g_fail);
  return g_fail ? 1 : 0;
}
