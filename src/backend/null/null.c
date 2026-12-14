/* null.c - the "null" back end. Draws nothing and records every call, so host
 * tests can play any car and assert on what the core asked for.
 *
 * Environment (read once in open()):
 *   CHS_NULL_FAMILY       profile name, default "mini-f5x-hud"
 *   CHS_NULL_FACTORY      initial factory flag: cluster | hud | both
 *   CHS_NULL_NOT_ALLOWED  displays whose areas are installed but not allowed
 *   CHS_NULL_OFF          displays whose areas are allowed but not available
 *   CHS_NULL_MEASURE=1    bitmap_probe answers 0 first, then MEASURED on a later tick
 *   CHS_NULL_DRAW_POLYS=n show_drawing refuses a drawing with more than n polygons (CHS_LIM_POLYS), as a unit
 *                         that counts differently from the profile would
 * The kinds an area offers are the profile's: a MOST-like family takes drawings (GUIDANCE and SIDE), a SOME/IP-like one
 * takes guidance data (GUIDANCE) and refuses drawings.
 * Files in $CHS_SHM_DIR (default /dev/shmem), read at every tick so a test can
 * change them while the service runs:
 *   clusterhud-null-factory   cluster | hud | both | absent  -> CHS_CHG_FACTORY
 *   clusterhud-null-off       same content, "available" off -> CHS_CHG_CAPS
 *   clusterhud-null-night     day | night | absent (not known) -> chs_caps.night, CHS_CHG_NIGHT; the show_drawing line names the
 *                             palette index each polygon's tone maps to then (tone_night while not known, as the MOST back end)
 *   clusterhud-null.log       the call log, appended
 * Area descriptions are the profile's (chs_profile_area_info, src/profile/profile_area.c): the same figures the MOST back end reports
 * for a MOST family before it has measured or learnt anything.
 *
 * No float, no variable division (docs/BUILD_RULES.md). Stdio is used for the
 * log and the files only, which is why the whole file is host-only.
 */
#include "null.h"
#include "../../profile/profile_area.h"

#ifdef CHS_HOST

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NULL_DEFAULT_FAMILY "mini-f5x-hud"

struct null_ctx {
  struct chs_env env;
  const struct chs_profile *prof;
  char     dir[200];
  uint8_t  factory[CHS_DISPLAYS];   /* current flag per display */
  uint8_t  off[CHS_DISPLAYS];       /* clusterhud-null-off */
  uint8_t  not_allowed[CHS_DISPLAYS];
  uint8_t  env_off[CHS_DISPLAYS];
  uint8_t  env_factory[CHS_DISPLAYS];
  int8_t   night;                   /* clusterhud-null-night: -1 not known, 0 day, 1 night */
  uint8_t  measure;
  uint16_t draw_polys;              /* CHS_NULL_DRAW_POLYS, 0 = no extra limit */
  uint8_t  probe_state[CHS_DISPLAYS][CHS_AREAS]; /* 0 idle, 1 asked, 2 measured */
  uint8_t  probe_ticks[CHS_DISPLAYS][CHS_AREAS];
};

static struct null_ctx g_null;

/* ---- helpers ------------------------------------------------------------ */

static void nlog(struct null_ctx *n, const char *fmt, ...) {
  char path[256], line[512];
  va_list ap;
  FILE *f;
  int len;
  snprintf(path, sizeof path, "%s/clusterhud-null.log", n->dir);
  va_start(ap, fmt);
  len = vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  if (len < 0) return;
  if (len > (int)sizeof line - 2) len = (int)sizeof line - 2;
  line[len++] = '\n';
  f = fopen(path, "a");
  if (!f) return;
  fwrite(line, 1, (size_t)len, f);
  fclose(f);
}

/* Does a display list ("hud", "cluster", "hud,cluster", "both", "all") name d? */
static int listed(const char *s, int d) {
  if (!s || !*s) return 0;
  if (strstr(s, "both") || strstr(s, "all")) return 1;
  return strstr(s, d == CHS_DISPLAY_HUD ? "hud" : "cluster") != NULL;
}

static void parse_list(const char *s, uint8_t out[CHS_DISPLAYS]) {
  int d;
  for (d = 0; d < CHS_DISPLAYS; d++) out[d] = (uint8_t)listed(s, d);
}

/* Reads $dir/<name> into out as a display set. Returns 1 if the file exists. */
static int read_flag_file(struct null_ctx *n, const char *name, uint8_t out[CHS_DISPLAYS]) {
  char path[256], buf[32];
  FILE *f;
  size_t got;
  snprintf(path, sizeof path, "%s/%s", n->dir, name);
  f = fopen(path, "r");
  if (!f) { out[0] = out[1] = 0; return 0; }
  got = fread(buf, 1, sizeof buf - 1, f);
  fclose(f);
  buf[got] = 0;
  parse_list(buf, out);
  return 1;
}

static void changed(struct null_ctx *n, uint32_t what) {
  if (n->env.changed) n->env.changed(n->env.core, what);
}

static int valid(uint8_t d, uint8_t a) { return d < CHS_DISPLAYS && a < CHS_AREAS; }

static uint8_t area_allowed_kinds(const struct null_ctx *n, uint8_t d, uint8_t a) {
  uint8_t k = n->prof->display[d].area[a].kinds;
  return n->not_allowed[d] ? 0 : k;
}

static uint8_t area_available_kinds(const struct null_ctx *n, uint8_t d, uint8_t a) {
  uint8_t k = area_allowed_kinds(n, d, a);
  return (n->env_off[d] || n->off[d]) ? 0 : k;
}

/* clusterhud-null-night: 0 day, 1 night, -1 absent or neither */
static int8_t read_night(struct null_ctx *n) {
  char path[256], buf[16];
  FILE *f;
  size_t got;
  snprintf(path, sizeof path, "%s/clusterhud-null-night", n->dir);
  f = fopen(path, "r");
  if (!f) return -1;
  got = fread(buf, 1, sizeof buf - 1, f);
  fclose(f);
  buf[got] = 0;
  if (strstr(buf, "night")) return 1;
  if (strstr(buf, "day")) return 0;
  return -1;
}

/* ---- open / close / tick ------------------------------------------------- */

static int null_open(const struct chs_env *env, void **ctx) {
  struct null_ctx *n = &g_null;
  const char *s;
  const char *family;
  memset(n, 0, sizeof *n);
  if (env) n->env = *env;
  s = getenv("CHS_SHM_DIR");
  snprintf(n->dir, sizeof n->dir, "%s", (s && *s) ? s : "/dev/shmem");
  family = getenv("CHS_NULL_FAMILY");
  if (!family || !*family) family = NULL_DEFAULT_FAMILY;
  n->night = -1;
  n->prof = chs_profile_find(family);
  if (!n->prof) n->prof = chs_profile_generic(CHS_TRANSPORT_MOST);
  if (!n->prof) return -1;
  parse_list(getenv("CHS_NULL_NOT_ALLOWED"), n->not_allowed);
  parse_list(getenv("CHS_NULL_OFF"), n->env_off);
  parse_list(getenv("CHS_NULL_FACTORY"), n->env_factory);
  s = getenv("CHS_NULL_MEASURE");
  n->measure = (uint8_t)(s && s[0] == '1');
  s = getenv("CHS_NULL_DRAW_POLYS");
  n->draw_polys = (uint16_t)((s && *s) ? atoi(s) : 0);
  if (!read_flag_file(n, "clusterhud-null-factory", n->factory))
    memcpy(n->factory, n->env_factory, sizeof n->factory);
  read_flag_file(n, "clusterhud-null-off", n->off);
  n->night = read_night(n);
  nlog(n, "open family=%s", n->prof->family);
  *ctx = n;
  return 0;
}

static void null_close(void *ctx) {
  nlog((struct null_ctx *)ctx, "close");
}

static void null_tick(void *ctx) {
  struct null_ctx *n = (struct null_ctx *)ctx;
  uint8_t f[CHS_DISPLAYS], o[CHS_DISPLAYS];
  uint32_t what = 0;
  int d, a;
  if (!read_flag_file(n, "clusterhud-null-factory", f)) memcpy(f, n->env_factory, sizeof f);
  if (memcmp(f, n->factory, sizeof f) != 0) {
    memcpy(n->factory, f, sizeof f);
    nlog(n, "factory cluster=%d hud=%d", f[CHS_DISPLAY_CLUSTER], f[CHS_DISPLAY_HUD]);
    what |= CHS_CHG_FACTORY;
  }
  read_flag_file(n, "clusterhud-null-off", o);
  if (memcmp(o, n->off, sizeof o) != 0) {
    memcpy(n->off, o, sizeof o);
    nlog(n, "off cluster=%d hud=%d", o[CHS_DISPLAY_CLUSTER], o[CHS_DISPLAY_HUD]);
    what |= CHS_CHG_CAPS;
  }
  {
    int8_t nt = read_night(n);
    if (nt != n->night) {
      n->night = nt;
      nlog(n, "night %s", nt < 0 ? "unknown" : nt ? "night" : "day");
      what |= CHS_CHG_NIGHT | CHS_CHG_CAPS;
    }
  }
  for (d = 0; d < CHS_DISPLAYS; d++)
    for (a = 0; a < CHS_AREAS; a++) {
      if (n->probe_state[d][a] != 1) continue;
      /* a measured answer comes on the second tick after the question */
      if (++n->probe_ticks[d][a] >= 2) {
        n->probe_state[d][a] = 2;
        what |= CHS_CHG_PROBE;
      }
    }
  if (what) changed(n, what);
}

/* ---- capabilities ----------------------------------------------------------- */

static void null_caps(void *ctx, struct chs_caps *caps) {
  struct null_ctx *n = (struct null_ctx *)ctx;
  int d, a;
  snprintf(caps->family, sizeof caps->family, "%s", n->prof->family);
  if (n->night >= 0) caps->night = (uint8_t)n->night;
  for (d = 0; d < CHS_DISPLAYS; d++) {
    const struct chs_profile_display *pd = &n->prof->display[d];
    struct chs_display_caps *dc = &caps->display[d];
    uint8_t any_inst = 0, any_allowed = 0, any_avail = 0;
    for (a = 0; a < CHS_AREAS; a++) {
      struct chs_area_caps *ac = &dc->area[a];
      ac->installed = pd->area[a].kinds;
      ac->allowed = area_allowed_kinds(n, (uint8_t)d, (uint8_t)a);
      ac->available = area_available_kinds(n, (uint8_t)d, (uint8_t)a);
      ac->shares = pd->area[a].shares;
      any_inst |= ac->installed;
      any_allowed |= ac->allowed;
      any_avail |= ac->available;
    }
    dc->installed = (uint8_t)(pd->transport != CHS_TRANSPORT_NONE && any_inst != 0);
    dc->allowed = (uint8_t)(dc->installed && any_allowed != 0);
    dc->available = (uint8_t)(dc->allowed && any_avail != 0);
    dc->transport = pd->transport;
    dc->most_tx = pd->transport == CHS_TRANSPORT_MOST ? pd->most_tx : 0xFF;
    dc->factory = n->factory[d];
    dc->source = CHS_SRC_PROFILE;
    dc->either_or = pd->either_or;
    dc->width = pd->width;
    dc->height = pd->height;
  }
}

static const struct chs_profile *null_profile(void *ctx) {
  return ((struct null_ctx *)ctx)->prof;
}

static int null_area_info(void *ctx, uint8_t d, uint8_t a, struct chs_area_info *out) {
  struct null_ctx *n = (struct null_ctx *)ctx;
  if (!valid(d, a)) return CHS_E_ARG;
  /* the profile's description, shared with the MOST back end (which may then refine it by measuring) */
  chs_profile_area_info(n->prof, d, a, out);
  out->installed = n->prof->display[d].area[a].kinds;
  out->allowed = area_allowed_kinds(n, d, a);
  out->available = area_available_kinds(n, d, a);
  return CHS_OK;
}

static void fill_probe(const struct chs_profile *pr, const struct chs_profile_bitmap *b, uint8_t source, struct chs_bitmap_info *out) {
  memset(out, 0, sizeof *out);
  if (!b->supported) return;
  out->supported = 1;
  out->source = source;
  out->native_format = b->native_format;
  out->colours = b->colours;
  out->transparency = b->transparency;
  out->replaces = b->replaces;
  out->most_tx = b->most_tx;
  out->slots = b->slots;
  out->nominal = b->nominal;
  out->x_min = b->x_min; out->y_min = b->y_min;
  out->x_max = b->x_max; out->y_max = b->y_max;
  out->extended = b->extended;
  out->nominal_covers = b->nominal_covers;
  out->extended_covers = b->extended_covers;
  out->max_segment_bytes = b->max_segment_bytes;
  /* the MOST back end's rule on its default type 4 (draw.c bmp_seg_rule), so the same family reports the same figures on both:
   * bitmaps that never go in a batch (BATCH_NO_C05, or bmp.most_tx 1) go as type 1 in segments of max_segment_high_bytes, else 2002;
   * the others in the batch, 390 bytes a record. Up to 0.5.10 the profile's max_segment_bytes (the 6WB's 2002 against 57344). */
  if (pr && b->c05_format) {
    uint32_t big = b->max_segment_high_bytes ? b->max_segment_high_bytes : 2002;
    if ((pr->quirks & CHS_QUIRK_BATCH_NO_C05) || b->most_tx == 1) {
      out->most_tx = 1;
      out->max_segment_bytes = big;
    } else {
      out->most_tx = 4;
      out->max_segment_bytes = 390;
    }
  }
  out->max_picture_bytes = b->max_picture_bytes;
  /* calls_per_picture / ms_per_picture stay 0: nothing is sent, nothing is timed */
  out->video = b->video;
  out->video_codecs = b->video_codecs;
  out->video_decode = b->video_decode;
  out->video_w = b->video_w;
  out->video_h = b->video_h;
}

static int null_bitmap_probe(void *ctx, uint8_t d, uint8_t a, struct chs_bitmap_info *out) {
  struct null_ctx *n = (struct null_ctx *)ctx;
  const struct chs_profile_bitmap *b;
  if (!valid(d, a)) return CHS_E_ARG;
  b = &n->prof->display[d].area[a].bmp;
  if (n->measure) {
    if (n->probe_state[d][a] == 2) { fill_probe(n->prof, b, CHS_SRC_MEASURED, out); return 1; }
    fill_probe(n->prof, b, CHS_SRC_PROFILE, out);
    if (n->probe_state[d][a] == 0) {
      n->probe_state[d][a] = 1;
      n->probe_ticks[d][a] = 0;
      nlog(n, "probe d=%u a=%u measuring", d, a);
    }
    return 0;
  }
  fill_probe(n->prof, b, CHS_SRC_PROFILE, out);
  return 1;
}

static int null_factory_active(void *ctx, uint8_t d) {
  struct null_ctx *n = (struct null_ctx *)ctx;
  return d < CHS_DISPLAYS ? n->factory[d] : 0;
}

/* ---- content ------------------------------------------------------------ */

static const char *unit_name(uint8_t u) {
  static const char *const names[] = {"none", "m", "km", "ft", "mi", "yd"};
  return u < sizeof names / sizeof names[0] ? names[u] : "?";
}

static int null_show_guidance(void *ctx, uint8_t d, const struct chs_guidance *g) {
  struct null_ctx *n = (struct null_ctx *)ctx;
  if (d >= CHS_DISPLAYS) return CHS_E_ARG;
  if (!(n->prof->display[d].area[CHS_AREA_GUIDANCE].kinds & CHS_KIND_GUIDANCE)) return CHS_E_UNSUPPORTED;
  /* one line per change; the back end is not told which app owns the area, so there is no owner field */
  nlog(n, "show_guidance d=%u a=%u state=%u man=%u dir=%u dist=%u text=\"%s\" unit=%s road=\"%s\" lanes=%u", d,
       (unsigned)CHS_AREA_GUIDANCE, (unsigned)g->state, (unsigned)g->maneuver, (unsigned)g->direction,
       (unsigned)g->distance_m, g->dist_text, unit_name(g->dist_unit), g->road, (unsigned)g->n_lanes);
  return CHS_OK;
}

static int null_show_drawing(void *ctx, uint8_t d, uint8_t a, const struct chs_drawing *dr, struct chs_limit *lim) {
  struct null_ctx *n = (struct null_ctx *)ctx;
  char line[900];
  size_t off;
  unsigned i;
  if (!valid(d, a)) return CHS_E_ARG;
  if (!(n->prof->display[d].area[a].kinds & CHS_KIND_DRAWING)) return CHS_E_UNSUPPORTED;
  if (n->draw_polys && dr->n_poly > n->draw_polys) {
    if (lim) {
      memset(lim, 0, sizeof *lim);
      lim->what = CHS_LIM_POLYS;
      lim->limit = n->draw_polys;
      lim->asked = dr->n_poly;
    }
    nlog(n, "drawing_refused d=%u a=%u polys=%u limit=%u", d, a, (unsigned)dr->n_poly, (unsigned)n->draw_polys);
    return CHS_E_TOO_BIG;
  }
  off = (size_t)snprintf(line, sizeof line, "show_drawing d=%u a=%u polys=%u points=%u texts=%u", d, a,
                         (unsigned)dr->n_poly, (unsigned)dr->n_pt, (unsigned)dr->n_text);
  for (i = 0; i < dr->n_text && i < CHS_DRAW_TEXTS && off < sizeof line - 140; i++)
    off += (size_t)snprintf(line + off, sizeof line - off, " text%u=\"%.96s\"", (unsigned)dr->text[i].role, dr->text[i].text);
  off += (size_t)snprintf(line + off, sizeof line - off, " bar=%u urgent=%u", (unsigned)dr->bar, (unsigned)dr->urgent);
  /* the tones (after the fields older greps match): how many polygons in each tone (R route, C context, E effect, X a palette
   * colour named by the app), and for up to 16 polygons each one's tone with the palette index it is drawn in now (day / night as
   * clusterhud-null-night says) and "o" for an outline; an app's effect phases show here */
  {
    unsigned cnt[4] = {0, 0, 0, 0};
    const struct chs_profile_display *pd = &n->prof->display[d];
    for (i = 0; i < dr->n_poly && i < CHS_DRAW_POLYS; i++) {
      const struct chs_draw_poly *p = &dr->poly[i];
      cnt[p->colour ? 3 : p->tone <= CHS_TONE_EFFECT ? p->tone : 3]++;
    }
    if (off < sizeof line - 40)
      off += (size_t)snprintf(line + off, sizeof line - off, " tones=R%uC%uE%uX%u", cnt[0], cnt[1], cnt[2], cnt[3]);
    if (dr->n_poly && dr->n_poly <= 16 && off < sizeof line - 16 * 6 - 8) {
      off += (size_t)snprintf(line + off, sizeof line - off, " each=");
      for (i = 0; i < dr->n_poly; i++) {
        const struct chs_draw_poly *p = &dr->poly[i];
        char tl = p->colour ? 'X' : p->tone == CHS_TONE_CONTEXT ? 'C' : p->tone == CHS_TONE_EFFECT ? 'E' : 'R';
        unsigned idx = p->colour ? (unsigned)(p->colour - 1) : chs_profile_tone(pd, p->tone, n->night);
        off += (size_t)snprintf(line + off, sizeof line - off, "%s%c%u%s", i ? "," : "", tl, idx,
                                (p->flags & CHS_DRAW_FILLED) ? "" : "o");
      }
    }
  }
  nlog(n, "%s", line);
  return CHS_OK;
}

static int null_show_bitmap(void *ctx, uint8_t d, uint8_t a, const struct chs_picture *p, struct chs_limit *lim) {
  struct null_ctx *n = (struct null_ctx *)ctx;
  const struct chs_profile_bitmap *b;
  struct chs_limit L;
  int ext, bx, by, bw, bh;
  if (!valid(d, a)) return CHS_E_ARG;
  b = &n->prof->display[d].area[a].bmp;
  if (!b->supported) return CHS_E_UNSUPPORTED;
  ext = (p->flags & CHS_BMP_EXTENDED) != 0;
  memset(&L, 0, sizeof L);
  /* the box the picture has to sit in: nominal, or the extended one */
  bx = ext ? b->extended.x : b->nominal.x;
  by = ext ? b->extended.y : b->nominal.y;
  bw = ext ? b->extended.w : b->nominal.w;
  bh = ext ? b->extended.h : b->nominal.h;
  if (ext && p->x < b->x_min) { L.what = CHS_LIM_X; L.limit = b->x_min; L.asked = p->x; }
  else if (ext && p->x > b->x_max) { L.what = CHS_LIM_X; L.limit = b->x_max; L.asked = p->x; }
  else if (ext && p->y < b->y_min) { L.what = CHS_LIM_Y; L.limit = b->y_min; L.asked = p->y; }
  else if (ext && p->y > b->y_max) { L.what = CHS_LIM_Y; L.limit = b->y_max; L.asked = p->y; }
  else if ((int)p->w > bw) { L.what = CHS_LIM_WIDTH; L.limit = bw; L.asked = p->w; }
  else if ((int)p->h > bh) { L.what = CHS_LIM_HEIGHT; L.limit = bh; L.asked = p->h; }
  else if (p->x < bx) { L.what = CHS_LIM_X; L.limit = bx; L.asked = p->x; }
  else if (p->y < by) { L.what = CHS_LIM_Y; L.limit = by; L.asked = p->y; }
  else if ((int)p->x + (int)p->w > bx + bw) { L.what = CHS_LIM_WIDTH; L.limit = bx + bw - p->x; L.asked = p->w; }
  else if ((int)p->y + (int)p->h > by + bh) { L.what = CHS_LIM_HEIGHT; L.limit = by + bh - p->y; L.asked = p->h; }
  if (L.what) {
    if (lim) *lim = L;
    nlog(n, "bitmap_refused d=%u a=%u x=%d y=%d w=%u h=%u ext=%d limit=%u:%d asked=%d", d, a, p->x, p->y, p->w,
         p->h, ext, (unsigned)L.what, (int)L.limit, (int)L.asked);
    return CHS_E_TOO_BIG;
  }
  nlog(n, "show_bitmap d=%u a=%u x=%d y=%d w=%u h=%u flags=%u bytes=%u ext=%d colours=%u", d, a, p->x, p->y, p->w, p->h,
       (unsigned)p->flags, (unsigned)(p->stride * (uint32_t)p->h), ext, (unsigned)p->colours);
  return CHS_OK;
}

static int null_video_start(void *ctx, uint8_t d, uint8_t a, const struct chs_video *v) {
  if (!valid(d, a)) return CHS_E_ARG;
  nlog((struct null_ctx *)ctx, "video_start d=%u a=%u codec=%u w=%u h=%u flags=%u", d, a, (unsigned)v->codec,
       (unsigned)v->w, (unsigned)v->h, (unsigned)v->flags);
  return CHS_OK;
}

static int null_video_push(void *ctx, uint8_t d, uint8_t a, const struct chs_video *v) {
  if (!valid(d, a)) return CHS_E_ARG;
  nlog((struct null_ctx *)ctx, "video_push d=%u a=%u codec=%u w=%u h=%u flags=%u bytes=%u pts=%u", d, a,
       (unsigned)v->codec, (unsigned)v->w, (unsigned)v->h, (unsigned)v->flags, (unsigned)v->bytes, (unsigned)v->pts_ms);
  return CHS_OK;
}

static void null_video_stop(void *ctx, uint8_t d, uint8_t a) {
  nlog((struct null_ctx *)ctx, "video_stop d=%u a=%u", d, a);
}

static int null_busy(void *ctx, uint8_t d, uint8_t a) {
  (void)ctx; (void)d; (void)a;
  return 0;
}

static void null_clear(void *ctx, uint8_t d, uint8_t a) {
  nlog((struct null_ctx *)ctx, "clear d=%u a=%u", d, a);
}

static void null_forget(void *ctx, uint8_t d) {
  nlog((struct null_ctx *)ctx, "forget d=%u", d);
}

static void null_leave_marker(void *ctx) {
  nlog((struct null_ctx *)ctx, "leave_marker");
}

/* CHS_M_SEEN records, logged as they came (the tests of an HMI plugin's forwarder read them) */
static void null_seen(void *ctx, const struct chs_seen *m) {
  nlog((struct null_ctx *)ctx, "seen %04x>%04x %02x/%02x fkt %03x op %x n %u full %u hash %08x d0 %02x", m->src, m->dst, m->fb,
       m->inst, m->fkt, m->op, m->n, (unsigned)m->full, (unsigned)m->hash, m->n ? m->d[0] : 0);
}

const struct chs_backend chs_backend_null = {
  "null",
  null_open, null_close, null_tick,
  null_caps, null_profile, null_area_info, null_bitmap_probe,
  null_factory_active,
  null_show_guidance, null_show_drawing, null_show_bitmap,
  null_video_start, null_video_push, null_video_stop,
  null_busy,
  null_clear, null_forget,
  0, /* navi_here: not known, the core falls back to what the caps say */
  null_leave_marker,
  null_seen,
};

#else /* not CHS_HOST: the unit never has the null back end */

typedef int chs_null_unused;

#endif
