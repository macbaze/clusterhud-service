/* test_shiftdeck_c05.c - the 0x83 encoder on a ShiftDeck strip (iDriveDeck's cluster/HUD picture: gear, shift bar, RPM figure,
 * 356 x 96 as on the MINI digital cluster) against HMIEmu's hudterm.rle16 of the same picture, byte for byte. The fixture
 * fixtures/shiftdeck_356x96_shift.rgb is the reference design's picture (raw RGB); .mini-digital.rle16 is hudterm.rle16 of it
 * with red and blue swapped (blue first, as that unit wants), without the 4-byte size header. ShiftDeck asks no cut
 * (chs_bitmap.colours 0); the strip has at most 8 colours, so a cut to 8 (asked, or a tester's pref bmp_colours) must change
 * nothing either. Usage: test_shiftdeck_c05 <fixture dir>. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "render.h"

enum { W = 356, H = 96 };

static unsigned char *slurp(const char *dir, const char *name, long *n)
{
  char path[512];
  FILE *f;
  unsigned char *b;
  snprintf(path, sizeof path, "%s/%s", dir, name);
  f = fopen(path, "rb");
  if (!f) { perror(path); exit(1); }
  fseek(f, 0, SEEK_END);
  *n = ftell(f);
  fseek(f, 0, SEEK_SET);
  b = malloc((size_t)*n);
  if (!b || fread(b, 1, (size_t)*n, f) != (size_t)*n) exit(1);
  fclose(f);
  return b;
}

int main(int argc, char **argv)
{
  static uint32_t argb[W * H];
  static uint8_t scratch[W * H * 2], out[64 * 1024];
  const uint8_t colours[] = {0, 8};
  struct chs_picture p;
  long nrgb, nref, i;
  unsigned char *rgb, *ref;
  unsigned k, fails = 0;
  if (argc < 2) return 2;
  rgb = slurp(argv[1], "shiftdeck_356x96_shift.rgb", &nrgb);
  ref = slurp(argv[1], "shiftdeck_356x96_shift.mini-digital.rle16", &nref);
  if (nrgb != W * H * 3) { fprintf(stderr, "fixture size %ld\n", nrgb); return 1; }
  for (i = 0; i < W * H; i++) argb[i] = 0xFF000000u | (uint32_t)rgb[3 * i] << 16 | (uint32_t)rgb[3 * i + 1] << 8 | rgb[3 * i + 2];
  memset(&p, 0, sizeof p);
  p.w = W;
  p.h = H;
  p.argb = argb;
  for (k = 0; k < sizeof colours; k++) {
    int n = chs_c05_rle16x(&p, colours[k], 1, out, sizeof out, scratch);
    int ok = n == nref + 4 && out[0] == W >> 8 && out[1] == (W & 255) && out[2] == 0 && out[3] == H && !memcmp(out + 4, ref, (size_t)nref);
    printf("shiftdeck c05: colours %u, %d bytes (hudterm %ld + 4 header): %s\n", colours[k], n, nref, ok ? "identical" : "DIFFERENT");
    if (!ok) fails++;
  }
  free(rgb);
  free(ref);
  return fails ? 1 : 0;
}
