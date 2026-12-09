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
  F_BARRANGE = 0x229,   /* PotentiometerSetRange [h][u8][min i32][i8][max i32][i8][i32][i8] (bmw-6wb: 0..500, seen in one F33 LCI) */
  F_FRAMEADD = 0x22B,   /* FrameAddItem (set-up) */
  F_BATCH = 0x300,      /* packetizer container (type 4) */
  F_HUDSEL = 0xC01,     /* HUDSelection status */
  F_GETSIZE = 0xC04,    /* ImageGetSize [h] or [h][01] */
  F_SCREEN = 0xC07,     /* bmw-6wb HUD: 00 26 00 17 02 puts its distance and unit texts back in place (seen in one F33 LCI) */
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
 * to MOST High. 1 is what CHBFunctionBase::setUseAsynchChannel(true) sets. Every MOST High call goes as type 2 (MOST_TX_ASYNC): on
 * a 6WB with HUD (nbtevo-carplay-advanced issue 89) a 10 KB C05 took 150-174 ms as type 2 against 546-561 ms as type 1 and
 * 535-586 ms as type 3, every one taken and shown. A switch or kept state that names 1 or 3 is taken as 2. */
#define MOST_TX_HIGH(x) ((x) >= 1 && (x) <= 3)
#define MOST_TX_ASYNC 2
/* A picture (C05 ImageAddBitmap, every format: 0x81, 0x83) never goes as type 0, the control channel (0.5.17, the user's rule): it goes
 * as type 2, or as a record of a type 4 batch where the family takes C05 in a batch. term_c05_tx() is the rule, most_send() applies it
 * to every message the back end sends; a picture that type 2 cannot carry is refused (MOST_SEND_REFUSED), never sent as type 0. */
#define MOST_SEND_REFUSED (-2)
enum { C05H_UNTRIED = 0, C05H_OK = 1, C05H_FAILED = 2 }; /* most_term.c05_high: MOST High (type 2) and pictures on this terminal */
#define MOST_C05_PROBE_MS 3000 /* the first picture on type 2 of a terminal on type 0: no answer in this long = type 2 does not carry them */
/* bmp_gate: how long a picture's last segment waits, once the earlier ones are out, for their answers: on a unit seen answering every
 * segment (then a missing answer is a lost segment: the picture again from segment 1; in a type 4 batch the answers may come seconds
 * late), and on a unit not known yet (then the last segment goes all the same) */
#define MOST_C05_GATE_MS 3000
#define MOST_C05_GATE_BATCH_MS 10000
#define MOST_C05_GATE_NEW_MS 1500

/* ---- the link: DSI on the unit, UDP to HMIEmu on the computer, scripted in tests ---------------------------------------- */

struct most_rx {
  uint16_t src, dst;
  uint8_t fb, inst, op, normal; /* normal: not the send status of a message of ours (DSI varTag 2, value not 4..9) */
  uint16_t fkt;
  uint16_t n;                   /* bytes in d (may be cut, see hash) */
  uint32_t full;                /* bytes of the message */
  uint32_t hash;                /* FNV-1a over the whole data */
  uint32_t ms;                  /* the core's clock when the DSI thread had it (0 if the link does not say) */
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
  uint8_t c05_probe;               /* a single C05 on type 2 that decides most_term.c05_high (term_pump) */
  uint16_t fkt, expect, got;
  uint32_t sent_ms, ans_ms;
  uint16_t fk[64];
  uint8_t rk[64];                  /* their entries in recent[] (a batch that did not go out: unnote) */
};

struct most_bmpstream {
  uint8_t active, area, fmt, segs, next, tx, show, flags; /* tx: MOST_TX_TERM or MOST_TX_ASYNC; flags 1 layer, 2 swap */
  uint8_t tail;                                              /* bmp_delta: after the last segment, an empty picture on the second surface (the layer goes) */
  uint8_t show_wait;                                         /* show_answered: the show calls wait for the last segment's answer */
  uint16_t surf, other;
  int16_t x, y;
  uint32_t len, seg, start_ms, calls;
  uint8_t *buf;
  /* the unit's answers to this picture's C05 calls: taken (ResultAck), and whether one was refused, or still busy after its retries.
   * The unit draws a picture at its last segment from what it holds, a hole too, and its decoder reads on across the hole (MINI F54 HUD,
   * HMIEmu: the rows after it wrong, then the HUD's application stopped). So the last segment waits until every earlier one is taken
   * (bmp_gate, since gate_ms); a lost one starts the picture again from segment 1, which clears what the unit holds. `again`: restarts
   * and resends of this picture so far (2 at most). */
  uint16_t taken;
  uint8_t lost, again;
  uint32_t gate_ms;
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
  /* C05H_*: whether type 2 carries this terminal's pictures. FAILED: a type 2 call refused or unanswered on probation (the terminal fell
   * back to type 0), or the first picture on type 2 of a terminal on type 0 refused or unanswered; then no picture goes at all (none
   * goes as type 0) until the service starts again. OK: type 2 taken (decided, or a picture on it answered). */
  uint8_t c05_high;
  uint8_t c05_logged;               /* a picture refused for it was logged (draw.c bmp_refused: once at level 0) */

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
  uint8_t box_user;                 /* the box is the user's (switch hud_box / hud_box_2): a measurement leaves it alone */
  uint16_t ubuf_w, ubuf_h;          /* the buffer that goes with it (hud_box mini / 6wa), 0 = none of its own */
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
  uint8_t layer_shown;              /* dev switch bmp_layer: the second picture surface is shown over the first */
  uint16_t swap_up;                 /* bmp_swap: the surface whose picture is shown, 0 none */
  uint8_t f3_switched;              /* CHS_QUIRK_FRAME_SWITCH: frame 1 switched to frame 3 */
  uint8_t swap_texts;               /* bmp_swap: the frame's own texts emptied since the terminal was last forgotten */
  uint8_t street_off;               /* covers_street: the GUIDANCE street emptied for a picture on the strip, written again after it */
  uint8_t bmp_redo;                 /* area + 1 of a picture to send again (after a transmission-type fallback, or a segment lost) */
  uint8_t bmp_redo_lost;            /* that resend is for a lost segment (the log says which) */
  uint8_t c05_each;                 /* this unit answered every C05 call of a picture: one left unanswered later counts as lost */
  uint8_t c05_silent;               /* it answered none of a picture's C05 calls: its last segment does not wait for answers */

  /* texts: coding fallback (1.3.9 #26), Hangul (1.3.11 #27), the navigation's text handles (1.5.0 #28) */
  int8_t enc_step, enc_fixed;
  uint8_t roman, text_redo;
  uint8_t icons_said; /* draw_full: the 6WB road-icon slots hidden, logged once */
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
  /* bmw-6wb HUD (82/02), a speed camera warning (factory.c, seen in one F33 LCI): the warning's own bar (0x227 on 0x35 from another
   * client, ending 00) seen in this cover, its last value, when it came, the odometer then (GPS), the warning's last text */
  uint8_t wb_bar;
  uint32_t wb_val, wb_val_ms, wb_odo, wb_text_ms, wb_from;
  uint8_t c07_sent;                 /* bmw-6wb HUD: the C07 of this connection went (draw.c, before the first text) */
  uint16_t lane_vis;                /* lane_cells: the lane cell (0x23 / 0x24) shown now, 0 none */
  uint8_t lane_n;                   /* lane_cells: polygons in it */

  /* bitmaps */
  struct most_bmpstream bs;
  uint8_t bmp_out;                  /* C05 calls sent and not answered yet (0.5.14): the unit stalled for ~18 s when a second picture came before the first one's answer */
  uint32_t bmp_out_ms;
  uint8_t bmp_clear_due;            /* area + 1 of a clear held back until the unit has answered the pictures sent (0.5.14) */
  uint8_t bmp_clear_again;          /* area + 1 of a clear sent once more shortly after (the unit may redraw a queued picture over it) */
  uint32_t bmp_clear_ms;            /* when that clear went */
  uint16_t bmp_w, bmp_h;            /* measured nominal (C04 on the surface) */
  uint8_t bmp_meas, bmp_err;        /* 0 not asked, 1 asked, 2 answered, 3 refused */
  uint16_t bmp_calls, bmp_ms;       /* the last picture sent */
  /* bmp_delta: the base picture the next ones are sent as a layer over (0x81 pictures of the SIDE area) */
  uint8_t dl_ok, dl_area;           /* a base is on the first surface / its area */
  int16_t dl_x, dl_y;
  uint16_t dl_w, dl_h;
  uint32_t dl_len;                  /* the base's size as sent */
  uint32_t dl_ms;                   /* when the base was sent (bmp_delta's third number: a new one at least that often) */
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
  struct chs_box ubox[2];           /* hud_box (k 0) and hud_box_2 (k 1) as switches give them, w == 0 = unset */
  uint16_t ubuf_w[2], ubuf_h[2];    /* hud_box mini / 6wa: their buffer */
  uint8_t ubox2_full;               /* hud_box_2 full: the 82/02 copies take the 82/00 terminal's box unchanged */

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
  uint8_t no_tx0_said;              /* most_send moved a type 0 message to another type on a CHS_QUIRK_NO_TX0 family (logged once) */
  uint8_t knav_off;                 /* switch kombi_nav 0: no KombiSelection Set before pictures (CHS_QUIRK_KOMBI_NAV) */
  uint8_t pref_smooth;              /* switch bmp_smooth: 0 = the profile's, 1 off, 2 on */
  uint16_t pref_bits;               /* switch bmp_bits: 0xRGB bits kept a channel of 0x81 pictures, 0x888 none; 0 = the profile's */
  uint8_t pref_col;                 /* switch bmp_colours: colours of a bitmap after the cut (2..255), 1 no cut, a tester's override; 0 = the profile's (0 = none) */
  uint32_t trace_left;              /* switch most_trace N: the next N calls and answers of the HUD terminal go to the log (a test) */
  uint32_t pref_delta;              /* bmp_delta: 0x81 pictures go as a layer of the changed pixels over the last whole one while the layer is at most this many bytes (default 4 * 1006, 0 = off) */
  uint8_t delta_map;                /* bmp_delta "<bytes> 0": the MAP area (video) left out; default 1 = included */
  uint16_t delta_base_s;            /* bmp_delta "<bytes> <map> <seconds>": a whole picture (a new base) at least this often, 0 = only when needed; default 10 */
  uint32_t *dl_base;                /* the base, a tight ARGB copy (allocated with the first one) */
  uint32_t pref_delta16;            /* bmp_delta16: the same for 0x83 pictures of profiles with layer16 (default 0 = off until a car test) */
  uint8_t *dl_lay;                  /* the layer's pixels (0x83) */
  uint8_t empty16[96];              /* the base's top-left 4 x 4 pixels as a 0x83 picture: takes a 0x83 layer away without changing a pixel */
  uint16_t empty16_n;
  uint8_t empty32[48];              /* an empty 4 x 4 0x81 picture: takes a layer away */
  uint16_t empty_n;
  uint8_t pref_layer;               /* dev switch bmp_layer 1 (a test: can two picture surfaces be shown over each other?): a picture smaller than the box goes to the second surface */
  uint8_t pref_noclear;             /* switch bmp_noclear 1: no RemoveAll before a C05 once the slot has shown one (C05 replaces it) */
  int8_t pref_swap;                 /* switch bmp_swap: 0 off, 1 on for any family with two surfaces, -1 (no switch) the profile's CHS_QUIRK_BMP_SWAP */
  uint8_t pref_b2b;                 /* a bitmap's RemoveAll not waited for, its C05 right after (default; switch bmp_b2b 0 = off) */
  uint8_t pref_bmp_tx4;             /* switch bmp_tx 4: a profile's bmp.most_tx 1 ignored, bitmaps in the type 4 batches (not BATCH_NO_C05) */
  uint16_t pref_seg;                /* switch bmp_seg: type-1 bitmap segment bytes, a test of the real unit; 0 = the rule */
  uint16_t pref_seg_max;            /* switch bmp_seg_max: no C05 segment longer than this (emulators); 0 = the rule alone */
  uint16_t pref_wait;               /* switch call_wait: a single call waits for its answer at most this many ms (1..1000), a test of
                                     * the real unit; 0 = the display's pace_ms (MOST_PACE_MS if none) */
  uint8_t tx_mix;                   /* switch most_mix (1 by default; 0 = off): on MOST High only the bitmap goes MOST High, the rest type 0, but every call goes with the pictures' type while one is up (term_pic_tx); 2: type 0 beside the pictures too (up to 0.5.18) */
  uint8_t direct_foreign;           /* our link delivered another client's drawing call: forwarded messages (SEEN) are not used */
  uint8_t seen_any;                 /* a forwarded message came (logged once) */
  /* bmw-6wb: the driver's HUD button (C01 status on 82/00, first byte bit 0x40; seen in one F33 LCI): -1 not seen, 0 off, 1 on;
   * when it came back (the HUD is drawn again 1.5 s later); whether it went off after being seen on */
  int8_t hud_btn;
  uint8_t hud_btn_off;
  uint32_t hud_back_ms;
  /* the BMW navigation's GPS (Vehicle 52/00 C17 status, about once a second; seen in one F33 LCI): the last one, its fix and speed,
   * and the centimetres driven since the service started (the speeds summed over the time between two of them) */
  uint32_t gps_ms, odo_cm;
  uint16_t gps_spd;
  uint8_t gps_fix;
  int8_t pref_ctab;                 /* switch navi_color_table (bmw-6wb), as a table index 0..2; -1 none (the profile's table 0) */
  uint8_t lane_cells;               /* switch lane_cells 1 (bmw-6wb, mini-f5x-hud; off by default): lanes into the unit's lane cells */
  uint8_t mini_bar;                 /* switch mini_bar 1 (mini-f5x-hud, off by default): the distance bar 0x16 with its range 0..500 */
  uint8_t mini;                     /* the family is mini-f5x-hud */
  struct { uint16_t dst, n; uint8_t inst; uint32_t h, t; } txt_recent[24]; /* our last texts, 60 s (mini-f5x-hud, is_ours) */
  uint32_t txt_recent_n;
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
uint8_t most_tone(const struct most_ctx *c, const struct chs_profile_display *pd, uint8_t tone, int night); /* bmw-6wb table 2: HUD effect */
uint8_t most_text_roles(struct most_ctx *c, struct most_term *t, uint8_t area);
uint16_t most_bar_handle(struct most_ctx *c, struct most_term *t);
uint8_t most_lane_rows(struct most_ctx *c, struct most_term *t); /* switch lane_cells: rows of the lane band, 0 none */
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
unsigned term_drop_bitmaps(struct most_term *t);
void term_bmp_answer(struct most_term *t, const struct most_rx *rx);
void term_pump(struct most_ctx *c, struct most_term *t);
/* ms until term_pump may send the next single call (call_wait), -1 when nothing waits on the time */
int term_wait_left(struct most_ctx *c, struct most_term *t);
int term_idle(const struct most_term *t);
void term_on_rx(struct most_ctx *c, const struct most_rx *rx);
void term_on_seen(struct most_ctx *c, const struct most_rx *rx); /* CHS_M_SEEN: what another process saw (factory signs) */
uint8_t term_tx(const struct most_ctx *c, const struct most_term *t); /* type the terminal's calls go with */
uint8_t term_call_tx(const struct most_ctx *c, const struct most_term *t, uint8_t tx, uint8_t flags); /* most_mix applied */
/* the type a C05 asked to go with `tx` goes with on this terminal: 2 or 4, never 0; -1 = it cannot go (type 2 does not carry pictures here) */
int term_c05_tx(const struct most_term *t, uint8_t tx);
int term_pics_up(const struct most_ctx *c, const struct most_term *t);                                    /* a C05 picture shown, going out or unanswered */
uint8_t term_pic_tx(const struct most_ctx *c, const struct most_term *t, uint8_t tx); /* tx, or the pictures' type while one is up */
/* every MOST message of the back end leaves through here; a C05 to 82/xx with term_c05_tx() applied (*tx: the type it went with).
 * MOST_SEND_REFUSED when the rule stops it, else the link's result. */
int most_send(struct most_ctx *c, uint16_t dst, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, const uint8_t *d, uint32_t n,
              uint8_t *tx);
void term_load_state(struct most_ctx *c, struct most_term *t);
void term_take_learnt(struct most_ctx *c, struct most_term *t);
int term_is_6wb_hud(const struct most_ctx *c, const struct most_term *t); /* bmw-6wb and the HUD's terminal 82/02 */
/* factory.c: the driver's HUD button (bmw-6wb), the GPS for a warning's end */
void factory_on_hud_button(struct most_ctx *c, uint8_t b0);
void factory_on_gps(struct most_ctx *c, const uint8_t *d, uint32_t n);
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
uint32_t bmp_seg_bytes(struct most_ctx *c, struct most_term *t, const struct chs_profile_bitmap *b, uint8_t *tx); /* 0: cannot go */
int draw_bmp_ok(struct most_ctx *c, struct most_term *t, uint8_t area);

/* clear.c: the helper's path (tools/most_clear) */
extern int g_most_clear_mode;
extern const struct chs_backend chs_backend_most;
int most_clear_run(struct most_link *l, const struct chs_env *env, uint32_t wait_reg_ms);

#endif
