/* most_int.h - internals of the most-hudterm back end (package D).
 *
 * MOST FBlock 0x82 HUDTerminal, instances 0x00 and 0x02. Moved from
 * nbtevo-carplay-advanced src/hud.h (DSI client, calls, set-up, layout
 * detection, factory watch, drawing), src/hudhandles.h (handle learner) and
 * the clear path of the installer (probe.cpp), written again in C for the
 * service. Car-learnt rules keep the comment that says where they came from.
 *
 * Not a contract: only most.c's chs_backend_most is seen from outside, plus
 * chs_most_use_link() for the tests and tools.
 */
#ifndef MOST_INT_H
#define MOST_INT_H

#include "../../port/chs_port.h"
#include "backend.h"
#include "util.h"
#include "../../render/render.h"
#include "../../profile/profile_area.h"

/* ---- MOST numbers ------------------------------------------------------------------------------------------------------ */

#define MOST_FB_HUD 0x82
#define MOST_FB_KOMBI 0xE0  /* KombiInterface (the cluster's own FBlock) */
#define F_KOMBISEL 0x702    /* its KombiSelection, Set: u16 big-endian (CHS_QUIRK_KOMBI_NAV) */
enum {
  MOST_OP_SET = 0x0,
  MOST_OP_START_RA = 0x6, /* StartResultAck: every HUDTerminal call */
  MOST_OP_ERRORACK = 0x9,
  MOST_OP_STATUS = 0xC,
  MOST_OP_RESULTACK = 0xD,
  MOST_OP_ERROR = 0xF
};
enum {
  F_CREATE = 0x200,     /* CreateInstance (BMW navigation's set-up) */
  F_SETVIS = 0x204,     /* SetVisibility [h][0|1] */
  F_SWITCHVIS = 0x20E,  /* SwitchVisibility [hide][show] */
  F_SETTEXT = 0x210,    /* SetText [h][coding][text][end] */
  F_LINECOLOR = 0x218,  /* ImageSetLineColor [h][index]: the colour of the kind-2 polygons that follow */
  F_LINEWIDTH = 0x219,
  F_FILLCOLOR = 0x21B,
  F_POLYGON = 0x21D,    /* AddPolygon [h][idx][kind][k][x,y s16...] */
  F_REMOVEALL = 0x220,
  F_BARVALUE = 0x227,   /* PotentiometerSetValue [h][i32 value][02]: the distance bar */
  F_FRAMEADD = 0x22B,   /* FrameAddItem (set-up) */
  F_BATCH = 0x300,      /* packetizer container (type 4) */
  F_HUDSEL = 0xC01,     /* HUDSelection status */
  F_GETSIZE = 0xC04,    /* ImageGetSize [h] or [h][01] */
  F_BITMAP = 0xC05      /* ImageAddBitmap */
};
#define MOST_ERR_BUSY 0x40

/* Type 4 framing (docs/families bmw-6wb 8.8, HMIEmu mhp_peer.py): a record is
 * [FktID>>4][(FktID&15)<<4 | op][length u16 BE][data]; a MOST High block is
 * [length of the records u16][records]. */
#define MOST_BATCH_MAX 1000    /* FAMILIES "Batch size about 1000 bytes" */
#define MOST_REC_MAX 400       /* one record's data at most (packetizer, emu) */
#define MOST_TX4_SILENT_MS 8000 /* type 4 on probation over DSI: no answer in this long, none taken = failed (issue #46 branch) */
#define MOST_TXC_FLUSH 0x100   /* TXControl value of the packetizer flush */
#define MOST_CTRL_SET_MAX 50   /* FAMILIES "Control-channel Set size 50 bytes" */
#define MOST_PACE_MS 100        /* single calls a profile gives no pacing for (0.5.11; was 300): FAMILIES "Pacing" */
#define MOST_SEG_MAX_MIN 64      /* bmp_seg_max: the smallest limit taken (a 248 x 72 strip of ~3 KB then needs ~50 calls) */
#define MOST_SEG_HIGH_MAX 57344 /* picture bytes in one type-1 C05 call: one MOST High block of up to 61 frames of 1006 (HMIEmu 2026-12-11) */
#define MOST_TX_TERM 0xFF      /* a call that goes with the terminal's type */
/* Types 1..3 are the head unit's "async" types (libimp_sys_most_base DSYSMOSTTypes::isAsyncMsg; isCtrlMsg = 0 and 4): all three go
 * to MOST High. 1 is what CHBFunctionBase::setUseAsynchChannel(true) sets; 2 and 3 only by the switch most_tx (car test, untried). */
#define MOST_TX_HIGH(x) ((x) >= 1 && (x) <= 3)

/* ---- the link: DSI on the unit, UDP to HMIEmu on the computer, scripted in tests ---------------------------------------- */

struct most_rx {
  uint16_t src, dst;
  uint8_t fb, inst, op, normal; /* normal: not the send status of a message of ours (DSI varTag 2, value not 4..9) */
  uint16_t fkt;
  uint16_t n;                   /* bytes in d (may be cut, see hash) */
  uint32_t full;                /* bytes of the message */
  uint32_t hash;                /* FNV-1a over the whole data */
  const uint8_t *d;
};

struct most_link {
  const char *name;
  int (*open)(struct most_link *l, const struct chs_env *env);
  void (*close)(struct most_link *l);
  /* one call; tx = DSI transmission type (0 control channel, 1..3 MOST High single, 4 packetizer) */
  int (*send)(struct most_link *l, uint16_t dst, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, const uint8_t *d,
              uint32_t n, uint8_t tx);
  /* records of one picture, already framed (see above), for one type 4 block */
  int (*send_batch)(struct most_link *l, uint16_t dst, uint8_t inst, const uint8_t *rec, uint32_t n);
  /* 1 and *rx filled when a message came; rx->d stays valid until the next poll */
  int (*poll)(struct most_link *l, struct most_rx *rx);
  volatile uint16_t self;        /* our MOST address */
  volatile uint8_t attached, registered, registry; /* registry: a registry was seen */
  volatile uint16_t host_of[2];  /* device of 82/00 and 82/02, 0 = not in the registry */
  void *priv;
  /* The head unit's packetizer flush after a type 4 batch (DSI: the J5 collects type 4 calls into 0x300 blocks and sends them by its
   * own timer; CHBFunctionBase::sendPacketizerFlush says "send now"): the function of the batch's last call, type 4, TXControl 0x100,
   * OpType 0xC, no data. 0 = the link has none (UDP, tests without it). From nbtevo-carplay-advanced fix-issue46-straight-first-point. */
  int (*flush)(struct most_link *l, uint16_t dst, uint8_t inst, uint16_t fkt);
  /* batch_async: a batch is not one message the unit answers as one (DSI type 4: separate messages, the answers come when the J5
   * sends them): the next batch goes without waiting, and the type is decided by the answers as they come (term.c, tx4_*). */
  uint8_t batch_async;
  /* batch_tx1 (switch batch_tx1): a batch goes as our own 0x300 block in one type 1 message (OpType 0 Set: length u16, records),
   * the J5's batching and its timer left out; the unit answers with a 0x300 block of answers (split in term.c). Untested in a car. */
  uint8_t batch_tx1;
};

struct most_link *most_link_default(void);       /* link_dsi.c (unit) or link_udp.c (CHS_HOST) */
void chs_most_use_link(struct most_link *l);     /* tests and tools: used by the next open() */
uint32_t most_hash(const uint8_t *d, uint32_t n);

/* ---- handles ---------------------------------------------------------------------------------------------------------- */

struct most_map { uint16_t frame, street, dist, unit, bufA, bufB, bar; };

/* hudhandles.h Learner: roles from the navigation's 200 / 22B answers */
struct most_learner {
  struct most_map m;
  uint8_t pics, have, done, text_first;
  uint8_t text_first_known; /* CHS_QUIRK_TEXT_FIRST: the family's frames 11-13 layout, text_first from the start */
};
void most_learner_reset(struct most_learner *L);
void most_learner_created(struct most_learner *L, const uint8_t *d, uint32_t n);
int most_learner_added(struct most_learner *L, const uint8_t *d, uint32_t n); /* 1 once: complete now */
unsigned most_map_format(const struct most_map *m, char *o, unsigned cap);
int most_map_parse(const char *s, struct most_map *m);
void most_map_defaults(struct most_map *m, const struct chs_profile_handles *h);
int most_map_same(const struct most_map *a, const struct most_map *b);
/* the instances besides the guidance's, by name set (frame 1 = F54 numbering, frame 0x17 = 6WB numbering) */
struct most_names { uint16_t frame3, jv[2], side[2]; };
void most_names_of(const struct most_map *m, const struct chs_profile_handles *h, struct most_names *n);

/* ---- terminal ---------------------------------------------------------------------------------------------------------- */

#define MOST_CALL_DATA 416
#define MOST_QUEUE 192
#define CALL_END 0x01    /* last call of a picture: a type 4 batch ends here */
#define CALL_SINGLE 0x02 /* never in a batch (explicit transmission type) */
#define CALL_BMP 0x04    /* a C05 segment of the bitmap stream */

struct most_call {
  uint16_t fkt, n;      /* n: bytes in d */
  uint8_t tx, flags, area, reserved;
  uint32_t ext_n;       /* bytes from ext appended to d (C05 picture data) */
  const uint8_t *ext;
  uint8_t d[MOST_CALL_DATA];
};

enum { TXS_PROBE = 0, TXS_OK = 1, TXS_FAILED = 2 };
enum { INF_NONE = 0, INF_SINGLE = 1, INF_BATCH = 2 };

struct most_inflight {
  uint8_t kind, tx, retries, answered, busy, refused, err; /* err: an error answer other than busy */
  uint16_t fkt, expect, got;
  uint32_t sent_ms, ans_ms;
  uint16_t fk[64];
  uint8_t rk[64];                  /* their entries in recent[] (a batch that did not go out: unnote) */
};

struct most_bmpstream {
  uint8_t active, area, fmt, segs, next, tx, show, flags; /* tx: MOST_TX_TERM or 1 */
  uint16_t surf, other;
  int16_t x, y;
  uint32_t len, seg, start_ms, calls;
  uint8_t *buf;
};

struct most_term {
  uint8_t slot, inst, used, disp;   /* disp: the display it serves now (0xFF none) */
  uint16_t host;

  /* transmission type */
  uint8_t tx, tx_state, tx_forced, tx_kept;
  uint32_t tx_fail_ms;
  /* type 4 on probation over a batch_async link (issue #46 branch, txSwitch): the first picture call sent since the type changed,
   * picture calls taken (ResultAck) and refused as not available (0x41). 3 refused or 8 s without an answer, none taken: failed. */
  uint32_t tx4_first_ms;
  uint16_t tx4_taken, tx4_na;

  /* queue and pacing */
  struct most_call *q;
  uint16_t qh, qn;
  struct most_inflight inf;
  uint16_t pace_ms;
  uint32_t sent, answers, refused;

  /* handles */
  struct most_map map;
  struct most_names names;
  uint8_t map_known;                /* 0 defaults, 1 kept, 2 learnt */
  struct most_learner learn;
  uint8_t learnt_due;
  uint8_t text_fixed, texts_learnt;
  uint16_t hide[8];
  uint8_t n_hide;

  /* the picture buffer (what a GUIDANCE drawing may use) and where BMW's own arrow sits in it, and their measurement */
  struct chs_box box;               /* BMW's arrow box: chs_area_info.arrow */
  uint8_t box_src;                  /* CHS_SRC_* */
  uint16_t buf_w, buf_h;            /* the buffer as measured (C04 on buffer A), 0 = not measured */
  uint8_t measure_due, measuring;
  uint16_t meas_h, meas_w, meas_ht;
  uint8_t meas_ok, meas_err;
  uint32_t meas_ms;
  uint8_t meas_tries, meas_listen; /* the size series (PR #37): asks so far; a late answer still taken for meas_h */
  uint32_t meas_next;              /* when the next ask of the series goes */
  uint32_t pic5;                    /* buffer 5's size answer, w << 16 | h (compact bars, PR #39) */

  /* what is believed to be on screen */
  uint16_t visible;
  uint8_t shown, fresh, dirty, have_d, redraw_due, draw_due;
  int8_t drawn_night;               /* c->night when the picture went out (tones are day / night colours) */
  uint32_t last_key;                /* the fitted polygons and their palette indexes of the picture shown */
  char last_text[3][97];            /* ROAD, DISTANCE, UNIT as sent */
  int16_t last_bar;                 /* the bar value sent, -1 hidden, -2 not known (draw.c set_bar) */
  uint8_t bars_hid;                 /* the frame's own / compact bars hidden once (set_bar); 0 after a forget */
  uint8_t side_shown, side_n;
  char side_line[2][97];
  uint8_t bmp_shown[CHS_AREAS];
  uint8_t bmp_redo;                 /* area + 1 of a picture to send again (after a transmission-type fallback) */

  /* texts: coding fallback (1.3.9 #26), Hangul (1.3.11 #27), the navigation's text handles (1.5.0 #28) */
  int8_t enc_step, enc_fixed;
  uint8_t roman, text_redo;
  uint32_t wide_ms, hangul_ms, text_no;
  uint16_t ts_h[8], ts_last[3], ts_order[3];
  uint32_t ts_cnt[8], ts_k, ts_last_ms[3], ts_last_n;
  uint8_t ts_burst, ts_said;
  uint32_t pic_taken, pic_refused;

  /* factory: navSeen (1.3.2), cover (1.4.5), HUDSelection (hud-cc-recover) */
  uint32_t nav_ms, burst_ms, burst_n, cover_ms, cover_from;
  uint8_t cover_off, foreign_logged;
  uint8_t sel_known, sel_tries;
  uint16_t sel_val;
  uint32_t sel_lost_ms, sel_rel_ms;
  uint32_t sel_poll_ms;             /* last HUDSelection Get of our own (factory.c) */
  uint32_t knav_ms;                 /* last KombiSelection Set of ours (CHS_QUIRK_KOMBI_NAV, term.c) */
  uint8_t factory_last;

  /* bitmaps */
  struct most_bmpstream bs;
  uint16_t bmp_w, bmp_h;            /* measured nominal (C04 on the surface) */
  uint8_t bmp_meas, bmp_err;        /* 0 not asked, 1 asked, 2 answered, 3 refused */
  uint16_t bmp_calls, bmp_ms;       /* the last picture sent */
};

/* ---- the back end's context ------------------------------------------------------------------------------------------- */

enum { DET_WAIT = 0, DET_ASK, DET_GUESS, DET_DONE };

struct most_ctx {
  struct chs_env env;
  struct most_link *link;
  char home[160];
  /* factory sign 4: the flag file "BMW navigation guides" (factory.c, svc/navwatch.h) */
  char nav_path[CHS_SHM_PATH_MAX];
  uint8_t nav_bits;
  uint32_t nav_read_ms;

  const struct chs_profile *prof;
  struct chs_profile gen;           /* the generic profile with measured figures */
  uint8_t source, family_fixed, set6wb;
  uint8_t det, det_reprobes;
  uint32_t det_ms, det_reprobe_ms;
  uint8_t size5, size1f, plane1f, seen6wb, err41, c04_tx0;
  uint16_t w5, h5, w1f, h1f;

  struct most_term term[2];         /* slot 0 = 82/00, slot 1 = 82/02 */
  int8_t night;                     /* -1 unknown, 0 day, 1 night (24/70 CD7) */

  struct { uint16_t fkt, n, dst; uint8_t inst; uint32_t h, t; } recent[256]; /* isOurs (1.3.2: 256) */
  uint32_t recent_n;

  /* switches: about the unit only (looks are the apps') */
  int8_t pref_tx;                   /* -1 none */
  uint8_t comma;                    /* hud_comma: the distance's comma stays a comma */
  uint16_t pts_pref;                /* hud_points: points per polygon instead of the profile's (test switch), 0 = the profile's */

  uint32_t pending_chg;
  uint8_t opened, attached_logged, loaded, clear_only;
  uint8_t *comp;                    /* compressed picture, per stream (one stream at a time per terminal) */
  uint32_t comp_n;
  uint8_t *scratch;
  uint32_t scratch_n;
  struct chs_drawing drawing;      /* a drawing fitted to the unit, while it is sent */
  struct chs_drawing kept[2];       /* per terminal: the app's GUIDANCE drawing */
  uint8_t tmp[MOST_SEG_HIGH_MAX + 200]; /* one call assembled for the link (a type-1 C05 of up to 56 KB + header) */
  uint8_t sel_poll;                 /* switch hud_sel_poll: ask HUDSelection every 2 s (factory.c) */
  uint8_t knav_off;                 /* switch kombi_nav 0: no KombiSelection Set before pictures (CHS_QUIRK_KOMBI_NAV) */
  uint8_t pref_smooth;              /* switch bmp_smooth: 0 = the profile's, 1 off, 2 on */
  uint16_t pref_bits;               /* switch bmp_bits: 0xRGB bits kept a channel of 0x81 pictures, 0x888 none; 0 = the profile's */
  uint8_t pref_col;                 /* switch bmp_colours: colours of a bitmap after the cut (2..255), 1 no cut, a tester's override; 0 = the profile's (0 = none) */
  uint8_t pref_noclear;             /* switch bmp_noclear 1: no RemoveAll before a C05 once the slot has shown one (C05 replaces it) */
  uint8_t pref_b2b;                 /* a bitmap's RemoveAll not waited for, its C05 right after (default; switch bmp_b2b 0 = off) */
  uint8_t pref_bmp_tx4;             /* switch bmp_tx 4: a profile's bmp.most_tx 1 ignored, bitmaps in the type 4 batches (not BATCH_NO_C05) */
  uint16_t pref_seg;                /* switch bmp_seg: type-1 bitmap segment bytes, a test of the real unit; 0 = the rule */
  uint16_t pref_seg_max;            /* switch bmp_seg_max: no C05 segment longer than this (emulators); 0 = the rule alone */
  uint16_t pref_wait;               /* switch call_wait: a single call waits for its answer at most this many ms (1..1000), a test of
                                     * the real unit; 0 = the display's pace_ms (MOST_PACE_MS if none) */
  uint8_t tx_mix;                   /* switch most_mix (on by default; 0 = off): on MOST High only the bitmap goes MOST High, the rest type 0 */
  uint8_t direct_foreign;           /* our link delivered another client's drawing call: forwarded messages (SEEN) are not used */
  uint8_t seen_any;                 /* a forwarded message came (logged once) */
};

/* most.c */
/* the core's log, called directly (no vsnprintf of our own: an unverified import on the unit) */
#define most_log(c, level, ...)                                  \
  do {                                                           \
    if ((c)->env.log) (c)->env.log((level), __VA_ARGS__);        \
  } while (0)
void most_changed(struct most_ctx *c, uint32_t what);
uint32_t most_now(struct most_ctx *c);
struct most_term *most_term_of_display(struct most_ctx *c, uint8_t d);
const struct chs_profile_display *most_pd(struct most_ctx *c, const struct most_term *t);
const struct chs_profile_handles *most_handles(struct most_ctx *c, const struct most_term *t);
void most_term_defaults(struct most_ctx *c, struct most_term *t);
void term_text_override(struct most_ctx *c, struct most_term *t);
uint16_t most_poly_points(struct most_ctx *c, struct most_term *t);
uint16_t most_poly_count(struct most_ctx *c, struct most_term *t, uint8_t area);
uint8_t most_poly_flags(struct most_ctx *c, struct most_term *t, uint8_t area);
/* colours a bitmap is cut to before coding, 0 = none: the pref bmp_colours (a tester's override, 1 = none), else the client's
 * chs_bitmap.colours (2..255; p NULL: none), else the profile's (0 everywhere since 0.5.9); the same for format 0x81 since 0.5.11.
 * With p NULL it is what chs_bitmap_info.colours reports: the cut forced whatever the client asks */
uint8_t most_bmp_colours(const struct most_ctx *c, const struct chs_profile_bitmap *b, const struct chs_picture *p);
/* bits kept of each channel (0xRGB) of a format 0x81 picture that no count cuts: the pref bmp_bits (888 = none), else the profile's
 * rgb_bits; 0 = all, and always 0 for other formats */
uint16_t most_bmp_bits(const struct most_ctx *c, const struct chs_profile_bitmap *b);
uint8_t most_text_roles(struct most_ctx *c, struct most_term *t, uint8_t area);
uint16_t most_bar_handle(struct most_ctx *c, struct most_term *t);
void most_buffer(struct most_ctx *c, struct most_term *t, uint16_t *w, uint16_t *h, uint8_t *src);
int most_pref_num(struct most_ctx *c, const char *key, uint32_t *v, unsigned max);
uint8_t most_bmp_smooth(const struct most_ctx *c, const struct chs_profile_bitmap *b);
int most_pref_word(struct most_ctx *c, const char *key, char *w, unsigned n);
void most_set_profile(struct most_ctx *c, const struct chs_profile *p, uint8_t source, const char *why);
void most_bind_terms(struct most_ctx *c);

/* term.c */
void term_init(struct most_ctx *c, struct most_term *t, uint8_t slot);
int term_call(struct most_ctx *c, struct most_term *t, uint16_t fkt, const uint8_t *d, uint32_t n, uint8_t tx, uint8_t flags);
int term_call_ext(struct most_ctx *c, struct most_term *t, uint16_t fkt, const uint8_t *d, uint32_t n, const uint8_t *ext,
                  uint32_t ext_n, uint8_t tx, uint8_t flags);
void term_end_group(struct most_term *t);
void term_drop_queue(struct most_term *t);
void term_pump(struct most_ctx *c, struct most_term *t);
/* ms until term_pump may send the next single call (call_wait), -1 when nothing waits on the time */
int term_wait_left(struct most_ctx *c, struct most_term *t);
int term_idle(const struct most_term *t);
void term_on_rx(struct most_ctx *c, const struct most_rx *rx);
void term_on_seen(struct most_ctx *c, const struct most_rx *rx); /* CHS_M_SEEN: what another process saw (factory signs) */
uint8_t term_tx(const struct most_ctx *c, const struct most_term *t); /* type the next picture goes with */
uint8_t term_call_tx(const struct most_ctx *c, const struct most_term *t, uint8_t tx, uint8_t flags); /* most_mix applied */
void term_load_state(struct most_ctx *c, struct most_term *t);
void term_take_learnt(struct most_ctx *c, struct most_term *t);
void term_use_map(struct most_ctx *c, struct most_term *t, const struct most_map *m, uint8_t how, const char *why);

/* state files under $CLUSTERHUD_HOME/state */
int most_state_read(struct most_ctx *c, const char *name, char *buf, unsigned n);
int most_state_write(struct most_ctx *c, const char *name, const char *text);
void most_state_unlink(struct most_ctx *c, const char *name);

/* detect.c */
void detect_start(struct most_ctx *c);
void detect_step(struct most_ctx *c);
void detect_on_size(struct most_ctx *c, struct most_term *t, uint16_t h, uint16_t w, uint16_t ht);
void detect_on_size_error(struct most_ctx *c, struct most_term *t, uint8_t code);
void measure_start(struct most_ctx *c, struct most_term *t);
void measure_step(struct most_ctx *c, struct most_term *t);
void fit_box(struct most_ctx *c, struct most_term *t, uint32_t w, uint32_t h);

/* factory.c */
void factory_on_foreign(struct most_ctx *c, struct most_term *t, const struct most_rx *rx);
void factory_on_hudsel(struct most_ctx *c, struct most_term *t, uint16_t v);
int factory_of(struct most_ctx *c, struct most_term *t);
void factory_step(struct most_ctx *c);

/* draw.c */
int draw_show(struct most_ctx *c, struct most_term *t, uint8_t area, const struct chs_drawing *d, struct chs_limit *lim);
int draw_busy(struct most_ctx *c, struct most_term *t, uint8_t area);
uint16_t draw_refresh_ms(struct most_ctx *c, struct most_term *t, uint8_t area);
void draw_step(struct most_ctx *c, struct most_term *t);
void draw_clear(struct most_ctx *c, struct most_term *t);
void draw_forget(struct most_ctx *c, struct most_term *t);
void draw_side_clear(struct most_ctx *c, struct most_term *t);
int draw_bitmap(struct most_ctx *c, struct most_term *t, uint8_t area, const struct chs_picture *p, struct chs_limit *lim);
void draw_bitmap_clear(struct most_ctx *c, struct most_term *t, uint8_t area);
void draw_bitmap_feed(struct most_ctx *c, struct most_term *t);
void draw_bitmap_again(struct most_ctx *c, struct most_term *t, uint8_t area);
void text_refused(struct most_ctx *c, struct most_term *t, uint32_t now);
void text_seen(struct most_term *t, uint16_t h, uint32_t now);
int learn_texts(struct most_ctx *c, struct most_term *t);
uint32_t bmp_seg_bytes(struct most_ctx *c, struct most_term *t, const struct chs_profile_bitmap *b, uint8_t *tx);

/* clear.c: the helper's path (tools/most_clear) */
extern int g_most_clear_mode;
extern const struct chs_backend chs_backend_most;
int most_clear_run(struct most_link *l, const struct chs_env *env, uint32_t wait_reg_ms);

#endif
