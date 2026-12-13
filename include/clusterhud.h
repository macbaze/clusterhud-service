/* clusterhud.h - public interface of the cluster/HUD service.
 *
 * One process on the head unit (the service) owns every output to the
 * instrument cluster and the head-up display. Apps link this library, say what
 * they want shown, and the service decides who is shown where.
 *
 * Rules that hold for every call:
 *  - Plain C99. No C++ types, no callbacks, no threads started by the library.
 *  - A session (chs_t) is not locked: use it from one thread, or put your own
 *    lock round every call. Different sessions are independent. An app made of
 *    several processes opens one session per process with the same app_id;
 *    widget slots are per session, so such an app gives each process its own
 *    slot numbers or sends all widgets from one process.
 *  - No call blocks. A call that needs an answer from the service returns
 *    CHS_E_PENDING until the answer is in; call chs_poll() and ask again.
 *  - Content calls keep only the latest state. Sending the same thing twice is
 *    free; sending faster than the display can draw drops the older state.
 *  - Every struct below is also the wire payload (docs/PROTOCOL.md): fixed
 *    width, little endian, naturally aligned, padding written out. Strings are
 *    UTF-8, NUL terminated, cut at a character boundary by the library.
 *
 * MIT licence. See docs/ARCHITECTURE.md for the model, docs/PROTOCOL.md for the
 * messages.
 */
#ifndef CLUSTERHUD_H
#define CLUSTERHUD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CHS_ABI 1u

/* ---- where ------------------------------------------------------------- */

enum { CHS_DISPLAY_CLUSTER = 0, CHS_DISPLAY_HUD = 1, CHS_DISPLAYS = 2 };

/* GUIDANCE: arrow, street, distance, lanes.
 * SIDE:     widgets, idle text, small pictures (junction-view surface).
 * MAP:      large bitmap or video. */
enum { CHS_AREA_GUIDANCE = 0, CHS_AREA_SIDE = 1, CHS_AREA_MAP = 2, CHS_AREAS = 3 };

/* ---- what -------------------------------------------------------------- */

/* Content kinds, a bit set. Most portable first. */
/* The service never decides how anything looks. It shows what it is given:
 * where the unit takes drawings (MOST) the app sends a drawing; where the unit
 * draws by itself from data (SOME/IP clusters) the app sends that data. */
#define CHS_KIND_GUIDANCE 0x01u /* turn-by-turn as data, for units that draw guidance themselves */
/* 0x02 and 0x04 are not used (were service-drawn widgets and text). */
#define CHS_KIND_DRAWING  0x20u /* the app's own polygons and text lines */
#define CHS_KIND_BITMAP   0x08u /* the app's own picture */
#define CHS_KIND_VIDEO    0x10u /* a stream of pictures */

/* ---- results ----------------------------------------------------------- */

#define CHS_OK             0
#define CHS_E_PENDING     -1 /* answer not in yet: chs_poll() and ask again */
#define CHS_E_ARG         -2
#define CHS_E_NOSVC       -3 /* service not running and could not be started */
#define CHS_E_UNSUPPORTED -4 /* this car cannot show that kind in that area */
#define CHS_E_NOT_ALLOWED -5 /* fitted, but coding or a setting forbids it */
#define CHS_E_NO_CLAIM    -6 /* content sent for an area never claimed */
#define CHS_E_TOO_BIG     -7 /* over a limit; chs_last_limit() names it */
#define CHS_E_BUSY        -8 /* previous bitmap/video unit not taken yet */
#define CHS_E_ABI         -9 /* library and service disagree on the version */
#define CHS_E_OFF        -10 /* the user switched this app or display off */

/* ---- session ----------------------------------------------------------- */

typedef struct chs chs_t;

/* app_id: short lower-case name, at most 15 characters, the same in every
 * release of the app ("carplay", "nbt-aad", "idrivedeck"). It is what the user
 * orders in the priority switches. Starts the service if none answers.
 * Returns NULL only for a bad argument or no memory. */
chs_t *chs_open(const char *app_id, uint32_t abi);
void   chs_close(chs_t *c); /* releases every claim of this session */

/* File descriptor that becomes readable when chs_poll() has work. Optional:
 * an app without an event loop just calls chs_poll() a few times a second. */
int chs_fd(chs_t *c);

enum {
  CHS_EV_NONE = 0,
  CHS_EV_OWNED,        /* this session's content is now shown in display/area */
  CHS_EV_PREEMPTED,    /* another app (ev.app) took the area; state is kept */
  CHS_EV_RESUMED,      /* shown again after PREEMPTED or FACTORY */
  CHS_EV_FACTORY,      /* BMW's own output holds the display; detail 1 = begin, 0 = end */
  CHS_EV_CAPS_CHANGED, /* ask chs_caps() again */
  CHS_EV_RESTARTED,    /* service came back; the library has resent the state */
  CHS_EV_REFUSED       /* a content call was refused later; detail = -(CHS_E_*) */
};

struct chs_event {
  uint8_t type, display, area, detail;
  char    app[16];  /* PREEMPTED: the app that took the area. REFUSED: the call that
                       was refused: "claim", "guidance", "draw", "bitmap" or "video" */
};

/* Receives answers, sends the heartbeat, resends after a restart. Returns 1
 * with *ev filled, 0 when nothing is waiting, or a CHS_E_* code. Call it at
 * least once a second: 3 s of silence releases the session's areas. */
int chs_poll(chs_t *c, struct chs_event *ev);

/* ---- what this car has and allows right now ---------------------------- */

enum { CHS_SRC_MEASURED = 1, CHS_SRC_PROFILE = 2, CHS_SRC_GUESSED = 3 };
enum { CHS_TRANSPORT_NONE = 0, CHS_TRANSPORT_MOST = 1, CHS_TRANSPORT_SOMEIP = 2 };

struct chs_area_caps {
  uint8_t installed;   /* kinds the fitted unit can show here */
  uint8_t allowed;     /* ... that coding and settings permit */
  uint8_t available;   /* ... that can be drawn this moment */
  uint8_t owner_level; /* 0 factory, 1 an app, 255 nobody */
  uint8_t shares;      /* bit set of areas (1 << area) on this display that cannot be shown together with this one */
  uint8_t reserved[3];
  char    owner[16];   /* app id of the current owner, "" if none */
};

struct chs_display_caps {
  uint8_t  installed;  /* 1: the unit is there */
  uint8_t  allowed;    /* 1: coded and not switched off */
  uint8_t  available;  /* 1: on and set up now */
  uint8_t  transport;  /* CHS_TRANSPORT_* */
  uint8_t  most_tx;    /* MOST transmission type in use (4 by default), 0xFF on other transports */
  uint8_t  factory;    /* 1: BMW's own output holds it now */
  uint8_t  source;     /* CHS_SRC_*: how the profile was found */
  uint8_t  either_or;  /* 1: guidance shows on this display or the other, never both (G30 High) */
  uint16_t width, height; /* panel pixels, 0 if unknown */
  struct chs_area_caps area[CHS_AREAS];
};

struct chs_caps {
  uint32_t size;        /* sizeof(struct chs_caps) as the service filled it */
  uint32_t generation;  /* changes with every CHS_EV_CAPS_CHANGED */
  char     family[24];  /* e.g. "mini-f5x-hud", "bmw-6wb", "g30-high", "generic-most" */
  char     firmware[24];/* head unit build as far as known, "" otherwise */
  uint8_t  night;       /* 1 night colours, 0 day, 255 unknown */
  uint8_t  reserved[7];
  struct chs_display_caps display[CHS_DISPLAYS];
};

/* Whole car. Cheap: answered from the library's copy once it has one. */
int chs_caps(chs_t *c, struct chs_caps *out);

#define CHS_POLY_FILLED  0x01u
#define CHS_POLY_OUTLINE 0x02u
#define CHS_POLY_CONCAVE 0x04u /* unit takes concave polygons as they are; without it the service splits filled ones
                                  into convex pieces (same pixels) and refuses concave outlines */

struct chs_box { int16_t x, y; uint16_t w, h; };

#define CHS_COLOUR_TRANSPARENT 0x01000000u /* this index draws nothing (the RGB part is 0) */
#define CHS_COLOUR_UNKNOWN     0x02000000u /* the index exists but its colour was never measured */

struct chs_area_info {
  uint8_t  installed, allowed, available; /* kinds, as in chs_area_caps */
  uint8_t  source;          /* CHS_SRC_* */
  uint16_t width, height;   /* the whole picture a drawing may use, in the area's own units, origin top left;
                               0 x 0: the area has text lines only, a drawing with polygons is refused */
  uint8_t  text_slots;      /* lines of text the area has */
  uint8_t  text_chars;      /* characters that fit in the narrowest line, 0 unknown */
  uint8_t  text_roles;      /* bit set (1 << CHS_TEXT_*) of the text lines a drawing may fill here */
  uint8_t  bar;             /* 1: the unit has a distance bar that shows chs_drawing.bar */
  uint8_t  lanes;           /* with GUIDANCE: lane pictures the unit draws, 0 none, else how many */
  uint8_t  poly_flags;      /* CHS_POLY_* */
  uint16_t poly_points;     /* points in one polygon */
  uint16_t poly_count;      /* polygons in one picture */
  uint16_t refresh_ms;      /* time one average drawing takes to go out; a faster sender only loses drawings */
  uint8_t  colours;         /* entries used in palette[]: the unit's colour table for polygons (and
                               text where it colours text), index = chs_draw_poly.colour - 1 */
  uint8_t  reserved[3];
  uint32_t palette_day[12];   /* 0x00RRGGBB per colour index, or with a CHS_COLOUR_* flag in the top byte */
  uint32_t palette_night[12];
  uint8_t  tone_day[3];     /* palette index each CHS_TONE_* maps to by day ... */
  uint8_t  tone_night[3];   /* ... and by night (chs_caps.night says which applies) */
  uint8_t  reserved2[2];
  struct chs_box arrow;     /* inside width x height: where BMW's own arrow sits; a hint for layout, w == 0 unknown */
};

int chs_area_info(chs_t *c, uint8_t display, uint8_t area, struct chs_area_info *out);


enum { CHS_PIX_ARGB8888 = 1, CHS_PIX_ARGB1555 = 2, CHS_PIX_ABGR8888 = 3 };
enum { CHS_CODEC_H264_ANNEXB = 1, CHS_CODEC_H264_AVCC = 2, CHS_CODEC_RAW_BGRA = 3 };

/* Everything needed to size a picture before sending it. */
struct chs_bitmap_info {
  uint8_t  supported;        /* 0: no bitmaps here, the rest is zero */
  uint8_t  source;           /* CHS_SRC_* of the boxes below */
  uint8_t  native_format;    /* CHS_PIX_* the unit takes; the service converts */
  uint8_t  colours;          /* a cut the service forces on every picture whatever chs_bitmap.colours asks (a tester's pref
                                bmp_colours), 0 = none: each picture is cut as its chs_bitmap.colours asks (0 = as given,
                                within native_format: ARGB1555 keeps 32768); 0 everywhere since 0.5.9 without the pref */
  uint8_t  transparency;     /* 1: alpha 0 shows what is underneath */
  uint8_t  replaces;         /* 1: a new picture replaces the old one, no layering */
  uint8_t  most_tx;          /* transmission type bitmaps go out with, 0xFF n/a */
  uint8_t  slots;            /* separate pictures that can be up at once */
  struct chs_box nominal;    /* box at origin 0,0 as the unit reports it */
  int16_t  x_min, y_min;     /* smallest origin the unit takes (negative allowed) */
  int16_t  x_max, y_max;     /* largest origin */
  struct chs_box extended;   /* largest visible box: place a w x h picture at x,y */
  uint8_t  nominal_covers;   /* areas (1 << area) hidden by a nominal picture */
  uint8_t  extended_covers;  /* ... by an extended one */
  uint16_t reserved;
  uint32_t max_segment_bytes;/* per call, after compression */
  uint32_t max_picture_bytes;/* per picture, after compression */
  uint16_t calls_per_picture;/* for a full nominal picture of average content */
  uint16_t ms_per_picture;   /* at the pacing in use */
  /* video into the same area */
  uint8_t  video;            /* 0 none, 1 real video sink, 2 as paced bitmaps */
  uint8_t  video_codecs;     /* bit set (1 << CHS_CODEC_*) */
  uint8_t  video_decode;     /* 1: the service decodes, 0: send CHS_CODEC_RAW_BGRA */
  uint8_t  reserved2;
  uint16_t video_w, video_h; /* size the sink asks for */
};

/* May ask the cluster (ImageGetSize), so expect CHS_E_PENDING first. */
int chs_bitmap_probe(chs_t *c, uint8_t display, uint8_t area, struct chs_bitmap_info *out);

/* After CHS_E_TOO_BIG: which limit, and its value. */
struct chs_limit { uint8_t what; uint8_t reserved[3]; int32_t limit; int32_t asked; };
enum { CHS_LIM_WIDTH = 1, CHS_LIM_HEIGHT, CHS_LIM_X, CHS_LIM_Y, CHS_LIM_BYTES, CHS_LIM_SLOT, CHS_LIM_TEXT, CHS_LIM_POINTS, CHS_LIM_POLYS };
int chs_last_limit(chs_t *c, struct chs_limit *out);

/* ---- claiming ---------------------------------------------------------- */

#define CHS_CLAIM_EXTENDED 0x01u /* may use the extended bitmap box even if it covers other areas */

/* Says "I have content of these kinds for this area". Ownership is decided by
 * the service (factory, then urgency, then the user's order) and reported by
 * events; a claim that is not shown now is kept and shown when its turn comes.
 * Returns CHS_E_UNSUPPORTED / NOT_ALLOWED at once when the capabilities are
 * already known and it can never show. Before the first answer from the
 * service (just after chs_open, or after a restart) the claim is accepted and
 * a refusal arrives later as CHS_EV_REFUSED with the same code; an app that
 * wants the answer first waits for chs_caps() to return CHS_OK. CHS_E_OFF (the
 * user's switch) always arrives as CHS_EV_REFUSED: only the service knows it. */
int chs_claim(chs_t *c, uint8_t display, uint8_t area, uint8_t kinds, uint32_t flags);
int chs_release(chs_t *c, uint8_t display, uint8_t area);

/* ---- priority ---------------------------------------------------------- */

enum { CHS_URGENT_NORMAL = 0, CHS_URGENT_HIGH = 1, CHS_URGENT_CRITICAL = 2 };

/* Lifts this session in one area above the user's order for ms milliseconds
 * (at most 15000, then a cool-down of the same length). HIGH wins the area;
 * CRITICAL may also take the areas it shares a surface with. Never beats BMW's
 * own output, and the user can switch it off per app. The `urgent` field of
 * chs_guidance / chs_widget does the same for as long as that state is fresh,
 * within the same limits. */
int chs_urgent(chs_t *c, uint8_t display, uint8_t area, uint8_t level, uint32_t ms);

/* ---- guidance ---------------------------------------------------------- */

enum { CHS_NAV_INACTIVE = 0, CHS_NAV_ACTIVE, CHS_NAV_REROUTING, CHS_NAV_ARRIVED };
enum { CHS_NAVSRC_OTHER = 0, CHS_NAVSRC_IAP2 = 1, CHS_NAVSRC_ANDROID_AUTO = 2 };

enum {
  CHS_MAN_NONE = 0, CHS_MAN_DEPART, CHS_MAN_CONTINUE, CHS_MAN_TURN, CHS_MAN_UTURN,
  CHS_MAN_KEEP, CHS_MAN_MERGE, CHS_MAN_RAMP_ON, CHS_MAN_RAMP_OFF, CHS_MAN_FORK,
  CHS_MAN_ROUNDABOUT,      /* enter and leave at exit_number / angle */
  CHS_MAN_ROUNDABOUT_EXIT, /* already inside, leave now */
  CHS_MAN_FERRY, CHS_MAN_ARRIVE, CHS_MAN_NAME_CHANGE, CHS_MAN_COUNT
};
enum { CHS_DIR_NONE = 0, CHS_DIR_LEFT = 1, CHS_DIR_RIGHT = 2 };
enum { CHS_SHARP_NORMAL = 0, CHS_SHARP_SLIGHT = 1, CHS_SHARP_SHARP = 2 };
enum { CHS_UNIT_NONE = 0, CHS_UNIT_M, CHS_UNIT_KM, CHS_UNIT_FT, CHS_UNIT_MI, CHS_UNIT_YD };

/* Lane arrows, a bit set per lane. */
#define CHS_LANE_STRAIGHT     0x0001u
#define CHS_LANE_SLIGHT_LEFT  0x0002u
#define CHS_LANE_LEFT         0x0004u
#define CHS_LANE_SHARP_LEFT   0x0008u
#define CHS_LANE_UTURN_LEFT   0x0010u
#define CHS_LANE_SLIGHT_RIGHT 0x0020u
#define CHS_LANE_RIGHT        0x0040u
#define CHS_LANE_SHARP_RIGHT  0x0080u
#define CHS_LANE_UTURN_RIGHT  0x0100u

struct chs_lane {
  uint16_t shapes;    /* CHS_LANE_* drawn in this lane */
  uint16_t take;      /* the CHS_LANE_* to follow, 0 if this lane is not for the route */
};

#define CHS_DIST_NONE 0xFFFFFFFFu

struct chs_guidance {
  uint8_t  state;       /* CHS_NAV_* */
  uint8_t  urgent;      /* CHS_URGENT_* */
  uint8_t  source;      /* CHS_NAVSRC_* */
  uint8_t  side;        /* driving side: 0 right-hand traffic, 1 left-hand */
  uint16_t maneuver;    /* CHS_MAN_* */
  uint8_t  direction;   /* CHS_DIR_* */
  uint8_t  sharpness;   /* CHS_SHARP_* */
  int16_t  angle;       /* exit angle in degrees, right positive, 0 straight on */
  uint8_t  exit_number; /* roundabout exit, 0 unknown */
  uint8_t  junction;    /* 0 plain junction, 1 roundabout */
  uint16_t raw_type;    /* the source's own maneuver number (iAP2 0..53, Android Auto type), 0xFFFF none */
  uint8_t  n_angles;    /* entries used in angles[] */
  uint8_t  n_lanes;     /* entries used in lanes[] */
  int16_t  angles[8];   /* the junction's other roads, degrees */
  uint32_t distance_m;  /* to the maneuver; CHS_DIST_NONE: there is none (no distance is shown, never "near") */
  uint32_t step_m;      /* length of the whole step, 0 unknown (for a distance bar) */
  uint32_t dest_m;      /* to the destination, 0 unknown */
  uint32_t dest_s;      /* seconds to the destination, 0 unknown */
  uint32_t index;       /* counts maneuvers; a new value means a new picture */
  uint8_t  dist_unit;   /* CHS_UNIT_* of dist_text */
  uint8_t  reserved[3];
  char     dist_text[24]; /* the number as the phone words it ("350", "1.4"), "" to let the service format distance_m */
  char     road[96];      /* road after the maneuver; "" shows now_road in its place */
  char     now_road[96];  /* road driven now, "" unknown */
  struct chs_lane lanes[8];
};

/* Guidance counts as fresh for 10 s after the last call and is hidden after
 * that (the area goes to the next app): a source that has nothing new still
 * repeats its state every few seconds. CHS_NAV_INACTIVE ends it at once.
 * dest_m / dest_s are optional everywhere; iAP2 gives no seconds.
 * Only a real maneuver ranks as near: CHS_MAN_NONE or CHS_DIST_NONE (a bare
 * text such as a track title in `road`) never does.
 * Shown on every display where this session holds a GUIDANCE claim and the
 * unit draws guidance itself (chs_area_caps.installed has CHS_KIND_GUIDANCE).
 * On a unit that takes drawings it is never drawn: the app sends chs_draw()
 * as well. Send it in both cases: the service uses it to rank apps (a turn
 * that is near outranks other content) and offers it to units that want it. A
 * state of CHS_NAV_INACTIVE clears the unit's picture and gives the area to
 * the next app. */
int chs_guidance(chs_t *c, const struct chs_guidance *g);

/* Fill maneuver/direction/sharpness from a source's own type. Returns 0, or
 * CHS_E_ARG for an unknown type (maneuver is then CHS_MAN_NONE). */
int chs_from_iap2(struct chs_guidance *g, uint16_t iap2_type, int16_t exit_angle, uint8_t side);
int chs_from_android_auto(struct chs_guidance *g, uint16_t aa_type, int16_t exit_angle, uint8_t exit_number, uint8_t side);
/* The same for the androidx.car.app Maneuver.TYPE_* numbers (0..50), which
 * the newer Android Auto navigation messages carry. */
int chs_from_androidx(struct chs_guidance *g, uint16_t type, int16_t exit_angle, uint8_t exit_number, uint8_t side);

/* ---- drawings ---------------------------------------------------------- */

/* A drawing is the whole content of one area as the app wants it seen:
 * polygons in the area's own units (chs_area_info.width x height, origin top
 * left) and the text lines the unit has. The service changes nothing about
 * its look. It only fits it to the unit: clips to the box, cuts polygons to
 * the unit's point limits, maps tones to the unit's colours, encodes text,
 * and paces the calls. Effects (filling toward a turn, blinking) are the
 * app's: it sends the next drawing; chs_area_info.refresh_ms says how fast
 * that is worth doing. An optional helper library (clusterhud_draw.h) makes
 * standard arrows and gauges for apps that have no renderer of their own. */

#define CHS_DRAW_POLYS  64
#define CHS_DRAW_POINTS 1024
#define CHS_DRAW_TEXTS  6

enum { CHS_TONE_ROUTE = 0, CHS_TONE_CONTEXT = 1, CHS_TONE_EFFECT = 2 };
enum { CHS_TEXT_ROAD = 0, CHS_TEXT_DISTANCE = 1, CHS_TEXT_UNIT = 2,
       CHS_TEXT_LINE1 = 3, CHS_TEXT_LINE2 = 4, CHS_TEXT_LINE3 = 5 };

#define CHS_DRAW_FILLED 0x01u /* else an outline */
#define CHS_DRAW_NO_BAR 0xFFu

struct chs_pt { int16_t x, y; };

struct chs_draw_poly {
  uint16_t first, n;   /* points pt[first .. first+n-1], closed by the service */
  uint8_t  tone;       /* CHS_TONE_*: the unit's colour for it, day or night */
  uint8_t  colour;     /* 0: by tone; else 1 + index into chs_area_info.palette_* */
  uint8_t  flags;      /* CHS_DRAW_* */
  uint8_t  reserved;
};

struct chs_draw_text {
  uint8_t role;        /* CHS_TEXT_*; a role the area lacks is CHS_E_UNSUPPORTED */
  uint8_t colour;      /* as in chs_draw_poly, where the unit colours text; else ignored */
  uint8_t reserved[2];
  char    text[96];    /* UTF-8; "" blanks the line */
};

struct chs_drawing {
  uint16_t n_poly, n_pt;
  uint8_t  n_text;
  uint8_t  bar;        /* the unit's distance bar: 254 full .. 0 empty, CHS_DRAW_NO_BAR hides it */
  uint8_t  urgent;     /* CHS_URGENT_* */
  uint8_t  reserved;
  struct chs_draw_poly poly[CHS_DRAW_POLYS];
  struct chs_pt        pt[CHS_DRAW_POINTS];
  struct chs_draw_text text[CHS_DRAW_TEXTS];
};

/* Replaces the area's drawing; d == NULL removes it. Stays until replaced,
 * removed, released or the session ends. Lines not named keep nothing: a
 * drawing is always the whole picture. Never changed silently: a polygon
 * outside the box, over the point or polygon count, or of a shape the unit
 * cannot take (chs_area_info.poly_flags) is CHS_E_TOO_BIG / UNSUPPORTED with
 * chs_last_limit(). Latest wins: a drawing sent while an older one is still
 * going out waits and replaces any other that waited. CHS_E_BUSY only when
 * the service has not yet read the previous one; call again a moment later. */
int chs_draw(chs_t *c, uint8_t display, uint8_t area, const struct chs_drawing *d);

/* ---- bitmaps and video ------------------------------------------------- */

#define CHS_BMP_EXTENDED 0x01u /* origin and size are meant against the extended box */

struct chs_bitmap {
  int16_t  x, y;        /* origin in the area, may be negative with CHS_BMP_EXTENDED */
  uint16_t w, h;
  uint8_t  format;      /* CHS_PIX_ARGB8888 */
  uint8_t  flags;       /* CHS_BMP_* */
  uint8_t  slot;        /* 0 unless chs_bitmap_info.slots > 1 */
  uint8_t  colours;     /* 2..255: the service median-cuts the picture to that many colours before coding (a smaller picture,
                           bands on smooth ones); 0 or 1: no cut, the colours as given (0.5.9; the reserved byte before, so
                           older clients send 0). A tester's pref bmp_colours overrides it, see chs_bitmap_info.colours */
  uint32_t stride;      /* bytes per row, 0 = w * 4 */
  const void *pixels;   /* NULL removes the picture */
};

/* Never cropped silently: outside the box or over a byte limit is
 * CHS_E_TOO_BIG. CHS_E_BUSY while the service has not read the previous
 * picture yet; a picture taken while the unit still sends an older one waits
 * (the newest replaces it) and is never refused for that. */
int chs_bitmap(chs_t *c, uint8_t display, uint8_t area, const struct chs_bitmap *b);

#define CHS_VID_KEYFRAME 0x01u
#define CHS_VID_CONFIG   0x02u /* parameter sets only */
#define CHS_VID_END      0x04u /* stream over, release the sink */

struct chs_video {
  uint8_t  codec;       /* CHS_CODEC_* */
  uint8_t  flags;       /* CHS_VID_* */
  uint16_t w, h;        /* picture size (for RAW_BGRA: of this frame) */
  uint16_t reserved;
  uint32_t pts_ms;
  uint32_t bytes;
  const void *data;     /* one access unit or one raw frame */
};

/* One unit per call. CHS_E_BUSY means the service has not taken the last one;
 * drop frames up to the next keyframe rather than queueing. */
int chs_video(chs_t *c, uint8_t display, uint8_t area, const struct chs_video *v);

/* ---- the user's switches ----------------------------------------------- */

/* Keys are the switch names of docs/ARCHITECTURE.md ("order_hud_guidance",
 * "off_idrivedeck", "standalone", "most_tx", ...). An empty value removes the
 * switch. Any app's settings menu may show and change them. */
int chs_pref_get(chs_t *c, const char *key, char *value, uint32_t size);
int chs_pref_set(chs_t *c, const char *key, const char *value);

#ifdef __cplusplus
}
#endif
#endif /* CLUSTERHUD_H */
