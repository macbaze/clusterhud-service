/* chs_tool - the service's capabilities and test bitmaps, ON THE HEAD UNIT (a preload library, as the service itself):
 *
 *   CHS_TOOL="caps" LD_PRELOAD=/path/libchs-tool.so /bin/cat
 *   CHS_TOOL="bitmap <pattern|file.bgra> <w> <h> [x] [y] [ext] [count] [hold s] [area]" LD_PRELOAD=... /bin/cat
 *
 * caps    chs_caps, then chs_area_info and chs_bitmap_probe for the HUD's three areas (as tools/chs_caps.c does on a computer).
 * bitmap  claims the HUD area (map by default; "side" for the junction-view side area) for bitmaps, waits until it owns it, then
 *         sends <count> pictures (default 1) of <w> x <h> at x, y (ext 1: against the extended box, CHS_BMP_EXTENDED) and keeps
 *         the last one up for <hold> seconds (default 10) before it releases the area. A pattern is drawn here: bands, checker,
 *         ramp, frame (every picture of a count is shifted, so each one differs); otherwise the argument is a file of raw BGRA
 *         (w * h * 4 bytes, the computer converts the PNG) - one picture, or several one after another (hud_gauge.py frames),
 *         sent in turn and from the first again at the end; "rate:" gives the time pictures 2..count took, so
 *         fps = (count - 1) * 1000 / ms. Prints for each picture the call's result, the time until the service
 *         took it (chs_bitmap no longer CHS_E_BUSY for the next one) and any refusal with its limit.
 *
 * The text goes to standard output and to /dev/shmem/chs-tool.out. The app id is "chs-tool". The process ends in the constructor
 * (cat's main never runs). Built by build.sh (section "car-side tools"); rules of docs/BUILD_RULES.md: chs_port.h only, no
 * variable division. */
#include "../../src/port/chs_port.h"
#include "clusterhud.h"

extern void *malloc(size_t);

#define OUT_FILE CHS_SHM_DEFAULT "/chs-tool.out"
static int g_out = -1;

static void say(const char *fmt, ...)
{
  char b[512];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  if (n < 0) return;
  if (n >= (int)sizeof b) n = (int)sizeof b - 1;
  write(1, b, (size_t)n);
  if (g_out >= 0) write(g_out, b, (size_t)n);
}

static unsigned now_ms(void)
{
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (unsigned)t.tv_sec * 1000u + (unsigned)t.tv_nsec / 1000000u;
}

/* the next word of s (spaces between), copied into w; returns the rest */
static const char *word(const char *s, char *w, unsigned n)
{
  unsigned k = 0;
  while (*s == ' ') s++;
  while (*s && *s != ' ' && k + 1 < n) w[k++] = *s++;
  w[k] = 0;
  while (*s && *s != ' ') s++;
  return s;
}

static int num(const char *s, int dflt)
{
  if (!*s) return dflt;
  int neg = *s == '-', v = 0;
  if (neg) s++;
  while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
  return neg ? -v : v;
}

static int same(const char *a, const char *b)
{
  while (*a && *a == *b) a++, b++;
  return *a == *b;
}

static const char *const AREA[CHS_AREAS] = { "guidance", "side", "map" };
static const char *const SRC[4] = { "?", "measured", "profile", "guessed" };

static const char *err(int r)
{
  switch (r) {
  case 0: return "ok";
  case CHS_E_PENDING: return "pending";
  case CHS_E_ARG: return "bad argument";
  case CHS_E_NOSVC: return "no service";
  case CHS_E_UNSUPPORTED: return "unsupported";
  case CHS_E_NOT_ALLOWED: return "not allowed";
  case CHS_E_NO_CLAIM: return "no claim";
  case CHS_E_TOO_BIG: return "too big";
  case CHS_E_BUSY: return "busy";
  case CHS_E_ABI: return "abi";
  case CHS_E_OFF: return "off";
  }
  return "?";
}

/* chs_poll until nothing waits; events printed; returns the last OWNED / PREEMPTED state change for (d, a): 1 owned, -1 lost, 0 none */
/* BUSY refusals that came as events: chs_bitmap answers 0 at once and the service refuses later when the one before was not
 * taken yet (car 2026-12-09: 37 of 40 pictures; the "rate:" line alone then gave 55 fps where the HUD drew 4) */
static int g_busy_refused;

static int pump(chs_t *c, uint8_t d, uint8_t a)
{
  struct chs_event ev;
  int r, st = 0;
  while ((r = chs_poll(c, &ev)) == 1) {
    static const char *const T[] = { "none", "owned", "preempted", "resumed", "factory", "caps changed", "restarted", "refused" };
    say("event %s display %u area %u detail %u%s%s\n", ev.type < 8 ? T[ev.type] : "?", ev.display, ev.area, ev.detail,
        ev.app[0] ? " app " : "", ev.app);
    if (ev.display == d && ev.area == a) {
      if (ev.type == CHS_EV_OWNED || ev.type == CHS_EV_RESUMED) st = 1;
      if (ev.type == CHS_EV_PREEMPTED) st = -1;
    }
    if (ev.type == CHS_EV_REFUSED) {
      struct chs_limit l;
      if (ev.detail == (uint8_t)-CHS_E_BUSY) g_busy_refused++;
      if (chs_last_limit(c, &l) == 0) say("  limit %u: %d, asked %d\n", l.what, (int)l.limit, (int)l.asked);
    }
  }
  if (r < 0 && r != CHS_E_PENDING) say("chs_poll: %d %s\n", r, err(r));
  return st;
}

static int wait_caps(chs_t *c, struct chs_caps *k, unsigned ms)
{
  unsigned t0 = now_ms();
  int r;
  while ((r = chs_caps(c, k)) == CHS_E_PENDING && now_ms() - t0 < ms) {
    pump(c, 0xFF, 0xFF);
    usleep(50000);
  }
  return r;
}

static void print_probe(chs_t *c, uint8_t d, uint8_t a)
{
  struct chs_bitmap_info p;
  unsigned t0 = now_ms();
  int r;
  while ((r = chs_bitmap_probe(c, d, a, &p)) == CHS_E_PENDING && now_ms() - t0 < 4000) {
    pump(c, 0xFF, 0xFF);
    usleep(50000);
  }
  if (r) { say("    bitmap_probe: %d %s\n", r, err(r)); return; }
  if (!p.supported) { say("    bitmap: not supported\n"); return; }
  say("    bitmap [%s] native %u, colours %u, transparency %u, replaces %u, slots %u, most_tx %u\n", p.source < 4 ? SRC[p.source] : "?",
      p.native_format, p.colours, p.transparency, p.replaces, p.slots, p.most_tx);
  say("      nominal %ux%u at %d,%d covers 0x%x; origin x %d..%d y %d..%d; extended %ux%u at %d,%d covers 0x%x\n", p.nominal.w,
      p.nominal.h, p.nominal.x, p.nominal.y, p.nominal_covers, p.x_min, p.x_max, p.y_min, p.y_max, p.extended.w, p.extended.h,
      p.extended.x, p.extended.y, p.extended_covers);
  say("      limits: segment %u bytes, picture %u bytes, %u calls, %u ms a picture; video %u (codecs 0x%x, decode %u, %ux%u)\n",
      (unsigned)p.max_segment_bytes, (unsigned)p.max_picture_bytes, p.calls_per_picture, p.ms_per_picture, p.video, p.video_codecs,
      p.video_decode, p.video_w, p.video_h);
}

static int caps(chs_t *c)
{
  struct chs_caps k;
  int r = wait_caps(c, &k, 6000);
  if (r) { say("chs_caps: %d %s\n", r, err(r)); return 1; }
  say("family %s, firmware %s, generation %u, night %u\n", k.family, k.firmware, (unsigned)k.generation, k.night);
  for (uint8_t d = 0; d < CHS_DISPLAYS; d++) {
    const struct chs_display_caps *p = &k.display[d];
    say("%s: installed %u allowed %u available %u, transport %u, most_tx %u, factory %u, source %s, panel %ux%u\n",
        d ? "hud" : "cluster", p->installed, p->allowed, p->available, p->transport, p->most_tx, p->factory,
        p->source < 4 ? SRC[p->source] : "?", p->width, p->height);
    if (!p->installed) continue;
    for (uint8_t a = 0; a < CHS_AREAS; a++) {
      const struct chs_area_caps *ac = &p->area[a];
      say("  %s: kinds installed 0x%x allowed 0x%x available 0x%x, owner '%s'\n", AREA[a], ac->installed, ac->allowed,
          ac->available, ac->owner);
      struct chs_area_info i;
      unsigned t0 = now_ms();
      while ((r = chs_area_info(c, d, a, &i)) == CHS_E_PENDING && now_ms() - t0 < 3000) {
        pump(c, 0xFF, 0xFF);
        usleep(50000);
      }
      if (r) { say("    area_info: %d %s\n", r, err(r)); continue; }
      say("    picture %ux%u [%s], text %u lines x %u chars roles 0x%x, polygons %u points x %u flags 0x%x, refresh %u ms\n",
          i.width, i.height, i.source < 4 ? SRC[i.source] : "?", i.text_slots, i.text_chars, i.text_roles, i.poly_points,
          i.poly_count, i.poly_flags, i.refresh_ms);
      if (i.arrow.w) say("    arrow box %d,%d %ux%u\n", i.arrow.x, i.arrow.y, i.arrow.w, i.arrow.h);
      for (unsigned j = 0; j < i.colours && j < 12; j++)
        say("    colour %2u day %08x night %08x\n", j, (unsigned)i.palette_day[j], (unsigned)i.palette_night[j]);
      if (i.colours)
        say("    tones day %u %u %u, night %u %u %u\n", i.tone_day[0], i.tone_day[1], i.tone_day[2], i.tone_night[0], i.tone_night[1],
            i.tone_night[2]);
      if (ac->installed & (CHS_KIND_BITMAP | CHS_KIND_VIDEO)) print_probe(c, d, a);
    }
  }
  return 0;
}

/* one picture of a pattern, shifted by k */
static void pattern(uint32_t *px, unsigned w, unsigned h, const char *name, unsigned k)
{
  static const uint32_t col[8] = { 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFF00u, 0xFF00FFFFu, 0xFFFF00FFu, 0xFFFFFFFFu, 0xFF808080u };
  for (unsigned y = 0; y < h; y++)
    for (unsigned x = 0; x < w; x++) {
      uint32_t v;
      if (same(name, "checker")) v = (((x + k * 4) >> 3) ^ (y >> 3)) & 1 ? 0xFFFFFFFFu : 0xFF000000u;
      else if (same(name, "ramp")) v = 0xFF000000u | ((x + k * 8) & 255u) << 16 | (y * 2 & 255u) << 8 | 0x40u;
      else if (same(name, "frame")) v = x < 2 || y < 2 || x + 2 >= w || y + 2 >= h || x == (k * 8 & 255u) ? 0xFFFFFFFFu : 0xFF000000u;
      else v = col[((x >> 4) + k) & 7u]; /* bands */
      px[y * w + x] = v;
    }
}

/* one picture of <want> bytes from fd; 0 when it was all there */
static int read_frame(int fd, uint32_t *px, long want)
{
  long got = 0, n;
  while (got < want && (n = (long)read(fd, (char *)px + got, (size_t)(want - got))) > 0) got += n;
  return got == want ? 0 : -1;
}

static int bitmap(chs_t *c, const char *args)
{
  char src[160], t[16];
  const char *s = word(args, src, sizeof src);
  s = word(s, t, sizeof t); int w = num(t, 248);
  s = word(s, t, sizeof t); int h = num(t, 116);
  s = word(s, t, sizeof t); int x = num(t, 0);
  s = word(s, t, sizeof t); int y = num(t, 0);
  s = word(s, t, sizeof t); int ext = num(t, 0);
  s = word(s, t, sizeof t); int count = num(t, 1);
  s = word(s, t, sizeof t); int hold = num(t, 10);
  s = word(s, t, sizeof t);
  uint8_t d = CHS_DISPLAY_HUD, a = same(t, "side") ? CHS_AREA_SIDE : CHS_AREA_MAP;
  if (w < 1 || h < 1 || w > 1024 || h > 512 || count < 1 || count > 500) { say("bad size or count\n"); return 1; }
  uint32_t *px = (uint32_t *)malloc((size_t)w * (size_t)h * 4u);
  if (!px) { say("no memory\n"); return 1; }
  int file = src[0] == '/', fd = -1, frames = 0, wrapped = 0;
  if (file) {
    fd = open(src, O_RDONLY);
    if (fd < 0) { say("cannot open %s\n", src); return 1; }
    if (read_frame(fd, px, (long)w * h * 4) != 0) { say("%s: shorter than one picture (w * h * 4 bytes)\n", src); return 1; }
    frames = 1;
  }
  struct chs_caps k;
  int r = wait_caps(c, &k, 6000);
  if (r) { say("chs_caps: %d %s\n", r, err(r)); return 1; }
  print_probe(c, d, a);
  r = chs_claim(c, d, a, CHS_KIND_BITMAP, ext ? CHS_CLAIM_EXTENDED : 0);
  say("claim hud %s bitmap%s: %d %s\n", AREA[a], ext ? " extended" : "", r, err(r));
  if (r) return 1;
  unsigned t0 = now_ms();
  int owned = 0;
  while (!owned && now_ms() - t0 < 5000) {
    owned = pump(c, d, a) > 0;
    usleep(50000);
  }
  say(owned ? "owned after %u ms\n" : "not owned within %u ms: sending anyway (the service keeps it for its turn)\n", now_ms() - t0);
  struct chs_bitmap b;
  memset(&b, 0, sizeof b);
  b.x = (int16_t)x, b.y = (int16_t)y, b.w = (uint16_t)w, b.h = (uint16_t)h;
  b.format = CHS_PIX_ARGB8888;
  b.flags = ext ? CHS_BMP_EXTENDED : 0;
  b.pixels = px;
  unsigned first = now_ms(), second = first;
  for (int i = 0; i < count; i++) {
    if (!file) pattern(px, (unsigned)w, (unsigned)h, src, (unsigned)i);
    else if (i > 0 && read_frame(fd, px, (long)w * h * 4) != 0) {
      /* a file of several pictures one after another (hud_gauge.py frames): at its end start again from the first */
      chs_lseek(fd, 0, SEEK_SET);
      read_frame(fd, px, (long)w * h * 4);
      wrapped = 1;
    } else if (i > 0 && !wrapped) frames++;
    unsigned ts = now_ms(), busy = 0;
    while ((r = chs_bitmap(c, d, a, &b)) == CHS_E_BUSY && now_ms() - ts < 15000) {
      busy++;
      pump(c, d, a);
      usleep(20000);
    }
    say("picture %d: %d %s after %u ms (%u busy answers)\n", i + 1, r, err(r), now_ms() - ts, busy);
    if (r == CHS_E_TOO_BIG) {
      struct chs_limit l;
      if (chs_last_limit(c, &l) == 0) say("  limit %u: %d, asked %d\n", l.what, (int)l.limit, (int)l.asked);
    }
    if (i == 0) second = now_ms();
    if (r && r != CHS_E_BUSY) break;
    pump(c, d, a);
  }
  /* the last picture's own time: the next send would be busy until it is taken; wait for that with a removal-free probe */
  unsigned tl = now_ms();
  if (fd >= 0) close(fd);
  if (file) say("file %s: %d different picture(s) of %d x %d\n", src, frames, w, h);
  /* fps for the host to work out (no division here): pictures 2..count each waited until the one before was taken */
  if (count > 1) say("rate: %d pictures after the first in %u ms\n", count - 1, tl - second);
  say("%d picture(s) handed over in %u ms; holding %d s (the service log has the cluster's times)\n", count, tl - first, hold);
  for (int i = 0; i < hold * 10; i++) {
    pump(c, d, a);
    usleep(100000);
  }
  /* what the HUD really got: the pictures not refused as busy, over the time they were handed over */
  say("taken: %d of %d picture(s) in %u ms (%d refused busy)\n", count - g_busy_refused, count, tl - first, g_busy_refused);
  r = chs_release(c, d, a);
  say("release: %d %s\n", r, err(r));
  for (int i = 0; i < 5; i++) {
    pump(c, d, a);
    usleep(100000);
  }
  return 0;
}

/* part <w> <h> <rx> <ry> <rw> <rh> <step s> [map|side]: can the unit draw a part of the picture over what it shows? A whole picture,
 * then a rectangle over it, then one half transparent, then black, then the whole picture again. Needs the service's pref bmp_noclear 1
 * (else it clears before each picture and only the last shows). Each phase is named, with the time it starts. */
static int send_one(chs_t *c, uint8_t d, uint8_t a, const struct chs_bitmap *b, const char *what)
{
  unsigned ts = now_ms(), busy = 0;
  int r;
  while ((r = chs_bitmap(c, d, a, b)) == CHS_E_BUSY && now_ms() - ts < 15000) {
    busy++;
    pump(c, d, a);
    usleep(20000);
  }
  say("%s: %u x %u at %d,%d: %d %s after %u ms (%u busy answers)\n", what, b->w, b->h, b->x, b->y, r, err(r), now_ms() - ts, busy);
  return r;
}

static void wait_s(chs_t *c, uint8_t d, uint8_t a, int s)
{
  for (int i = 0; i < s * 10; i++) {
    pump(c, d, a);
    usleep(100000);
  }
}

static int part(chs_t *c, const char *args)
{
  char t[16];
  const char *s = args;
  s = word(s, t, sizeof t); int w = num(t, 248);
  s = word(s, t, sizeof t); int h = num(t, 116);
  s = word(s, t, sizeof t); int rx = num(t, 94);
  s = word(s, t, sizeof t); int ry = num(t, 38);
  s = word(s, t, sizeof t); int rw = num(t, 60);
  s = word(s, t, sizeof t); int rh = num(t, 40);
  s = word(s, t, sizeof t); int step = num(t, 5);
  s = word(s, t, sizeof t);
  uint8_t d = CHS_DISPLAY_HUD, a = same(t, "side") ? CHS_AREA_SIDE : CHS_AREA_MAP;
  if (w < 4 || h < 1 || w > 512 || h > 256 || rw < 4 || (rw & 3) || (w & 3) || rh < 1 || rx < 0 || ry < 0 || rx + rw > w || ry + rh > h) {
    say("bad sizes: widths a multiple of 4, the rectangle inside the picture\n");
    return 1;
  }
  uint32_t *px = (uint32_t *)malloc((size_t)w * (size_t)h * 4u), *rc = (uint32_t *)malloc((size_t)rw * (size_t)rh * 4u);
  if (!px || !rc) { say("no memory\n"); return 1; }
  struct chs_caps k;
  int r = wait_caps(c, &k, 6000);
  if (r) { say("chs_caps: %d %s\n", r, err(r)); return 1; }
  r = chs_claim(c, d, a, CHS_KIND_BITMAP, 0);
  say("claim hud %s bitmap: %d %s\n", AREA[a], r, err(r));
  if (r) return 1;
  unsigned t0 = now_ms();
  while (now_ms() - t0 < 3000 && pump(c, d, a) <= 0) usleep(50000);
  /* the whole picture: a white frame, four colour quarters, a white diagonal */
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      uint32_t v = (x < 3 || y < 3 || x + 3 >= w || y + 3 >= h) ? 0xFFFFFFFFu
                 : ((x * h > y * w ? x * h - y * w : y * w - x * h) < w) ? 0xFFFFFFFFu
                 : (x < w / 2) ? (y < h / 2 ? 0xFFFF0000u : 0xFF00FF00u) : (y < h / 2 ? 0xFF0000FFu : 0xFFFFFF00u);
      px[y * w + x] = v;
    }
  struct chs_bitmap b;
  memset(&b, 0, sizeof b);
  b.w = (uint16_t)w, b.h = (uint16_t)h;
  b.format = CHS_PIX_ARGB8888;
  b.pixels = px;
  say("PHASE 1 whole picture (frame, four colour quarters, diagonal) at %u ms\n", now_ms());
  if (send_one(c, d, a, &b, "whole")) return 1;
  wait_s(c, d, a, step);
  memset(&b, 0, sizeof b);
  b.x = (int16_t)rx, b.y = (int16_t)ry, b.w = (uint16_t)rw, b.h = (uint16_t)rh;
  b.format = CHS_PIX_ARGB8888;
  b.pixels = rc;
  for (int i = 0; i < rw * rh; i++) rc[i] = 0xFFFFFFFFu;
  say("PHASE 2 white rectangle over it at %u ms: the rest should stay\n", now_ms());
  send_one(c, d, a, &b, "white rectangle");
  wait_s(c, d, a, step);
  for (int y = 0; y < rh; y++)
    for (int x = 0; x < rw; x++) rc[y * rw + x] = x < rw / 2 ? 0x00000000u : 0xFFFF00FFu;
  say("PHASE 3 same place, left half transparent, right half magenta at %u ms: does the left half keep the white?\n", now_ms());
  send_one(c, d, a, &b, "half transparent");
  wait_s(c, d, a, step);
  for (int i = 0; i < rw * rh; i++) rc[i] = 0xFF000000u;
  say("PHASE 4 same place, opaque black at %u ms: does black erase to the colours below or to nothing?\n", now_ms());
  send_one(c, d, a, &b, "black rectangle");
  wait_s(c, d, a, step);
  memset(&b, 0, sizeof b);
  b.w = (uint16_t)w, b.h = (uint16_t)h;
  b.format = CHS_PIX_ARGB8888;
  b.pixels = px;
  say("PHASE 5 whole picture again at %u ms\n", now_ms());
  send_one(c, d, a, &b, "whole again");
  wait_s(c, d, a, step);
  r = chs_release(c, d, a);
  say("release: %d %s\n", r, err(r));
  for (int i = 0; i < 5; i++) {
    pump(c, d, a);
    usleep(100000);
  }
  return 0;
}

/* alpha <w> <h> <rx> <ry> <hold s> [map|side]: the bits of transparency. A whole picture, then (over it, on the second surface with the
 * service's dev switches bmp_layer 1, bmp_noclear 1, bmp_keeprgb 1) a rectangle of six strips left to right, each 20 wide:
 *   1 alpha 0 white   2 alpha 0 red   3 alpha 0 green   4 alpha 0 almost black (0,0,8)   5 alpha 255 black   6 alpha 0 black
 * Which strips show the picture below, which show their own colour, which black? */
static int alpha(chs_t *c, const char *args)
{
  char t[16];
  const char *s = args;
  s = word(s, t, sizeof t); int w = num(t, 248);
  s = word(s, t, sizeof t); int h = num(t, 116);
  s = word(s, t, sizeof t); int rx = num(t, 64);
  s = word(s, t, sizeof t); int ry = num(t, 28);
  s = word(s, t, sizeof t); int hold = num(t, 15);
  s = word(s, t, sizeof t);
  uint8_t d = CHS_DISPLAY_HUD, a = same(t, "side") ? CHS_AREA_SIDE : CHS_AREA_MAP;
  int rw = 120, rh = 60;
  if (w < 4 || (w & 3) || h < 1 || rx < 0 || ry < 0 || rx + rw > w || ry + rh > h) { say("bad sizes\n"); return 1; }
  uint32_t *px = (uint32_t *)malloc((size_t)w * (size_t)h * 4u), *rc = (uint32_t *)malloc((size_t)rw * (size_t)rh * 4u);
  if (!px || !rc) { say("no memory\n"); return 1; }
  struct chs_caps k;
  int r = wait_caps(c, &k, 6000);
  if (r) { say("chs_caps: %d %s\n", r, err(r)); return 1; }
  r = chs_claim(c, d, a, CHS_KIND_BITMAP, 0);
  say("claim hud %s bitmap: %d %s\n", AREA[a], r, err(r));
  if (r) return 1;
  unsigned t0 = now_ms();
  while (now_ms() - t0 < 3000 && pump(c, d, a) <= 0) usleep(50000);
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++)
      px[y * w + x] = (x < 3 || y < 3 || x + 3 >= w || y + 3 >= h) ? 0xFFFFFFFFu
                    : (x < w / 2) ? (y < h / 2 ? 0xFFFF0000u : 0xFF00FF00u) : (y < h / 2 ? 0xFF0000FFu : 0xFFFFFF00u);
  struct chs_bitmap b;
  memset(&b, 0, sizeof b);
  b.w = (uint16_t)w, b.h = (uint16_t)h;
  b.format = CHS_PIX_ARGB8888;
  b.pixels = px;
  say("whole picture at %u ms\n", now_ms());
  if (send_one(c, d, a, &b, "whole")) return 1;
  wait_s(c, d, a, 4);
  static const uint32_t strip[6] = { 0x00FFFFFFu, 0x00FF0000u, 0x0000FF00u, 0x00000008u, 0xFF000000u, 0x00000000u };
  for (int y = 0; y < rh; y++)
    for (int x = 0; x < rw; x++) rc[y * rw + x] = strip[x / 20];
  memset(&b, 0, sizeof b);
  b.x = (int16_t)rx, b.y = (int16_t)ry, b.w = (uint16_t)rw, b.h = (uint16_t)rh;
  b.format = CHS_PIX_ARGB8888;
  b.pixels = rc;
  say("STRIPS at %u ms (left to right: alpha0 white, alpha0 red, alpha0 green, alpha0 almost black, alpha255 black, alpha0 black)\n", now_ms());
  send_one(c, d, a, &b, "strips");
  wait_s(c, d, a, hold);
  r = chs_release(c, d, a);
  say("release: %d %s\n", r, err(r));
  for (int i = 0; i < 5; i++) {
    pump(c, d, a);
    usleep(100000);
  }
  return 0;
}

__attribute__((constructor)) static void chs_tool_main(void)
{
  const char *cmd = getenv("CHS_TOOL");
  char w[16];
  g_out = open(OUT_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (!cmd || !*cmd) {
    say("CHS_TOOL=\"caps\" or \"bitmap <pattern|/file.bgra> <w> <h> [x] [y] [ext] [count] [hold s] [map|side]\" or \"part <w> <h> <rx> <ry> <rw> <rh> <step s> [map|side]\"\n");
    _exit(2);
  }
  const char *rest = word(cmd, w, sizeof w);
  chs_t *c = chs_open("chs-tool", CHS_ABI);
  if (!c) { say("chs_open failed\n"); _exit(1); }
  int r = same(w, "caps") ? caps(c) : same(w, "bitmap") ? bitmap(c, rest) : same(w, "part") ? part(c, rest) : same(w, "alpha") ? alpha(c, rest) : (say("unknown command %s\n", w), 2);
  chs_close(c);
  if (g_out >= 0) close(g_out);
  _exit(r);
}
