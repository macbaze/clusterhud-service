/* pip.h - the "someip-pip" back end (chs_backend_pip): an app's picture or video in the map area of the G-series
 * High clusters (g30-high, supra-mid; rr-bo has no map area), through the cluster's picture-in-picture video sink.
 * Every message, field and condition, with its source, is in docs/PIP_MODELS.md.
 *
 * Three paths, all needed for a picture:
 *   B006 (shared with someip-ric, ric_session.h)  the video resource 0x02000000 (ric_checkResource, then
 *        ric_setResource: the 800x480 backing, colour depth 0, packaging 1) and the detailed-maneuver model 0x07000000
 *        that carries it as its high-guidance resource (ric_setGuidingData, model type 7), the way the head unit's own
 *        navigation sets it up. The cluster draws the sink only inside its own guidance view.
 *   B009 DisplaySink (TCP 30503 + a SOME/IP-SD subscription)  event 8001 says which display the sink is on now
 *        (selection 0 HUD 277x160, 1 cluster 620x313 on g30-high); method 0001 SinkSwitchCompleted(selection, 0)
 *        confirms it.
 *   the video link  800x480 BGRA frames; row 0 is the 84-byte frame header (frame id, display plane = selection,
 *        content type, the map context word), the picture sits at rows 1.., columns 0.. in the sink's size.
 *        Output: pip_out.h.
 *
 * Environment:
 *   CHS_PIP_SINK   "a.b.c.d:port" of B009 instead of 160.48.199.96:30503
 *   CHS_PIP_SD     "a.b.c.d:port" where the subscription goes instead of 160.48.199.96:30490
 *   CHS_PIP_VIDEO  "a.b.c.d:port": frames go as UDP datagrams to an emulator's video port (pip_out.c)
 *   CHS_RIC_ADDR   (someip-ric) the B006 address
 *
 * Rules (docs/BUILD_RULES.md): C99, no floating point, no division by a variable, the two frame buffers allocated at
 * open only, nothing blocks.
 */
#ifndef PIP_H
#define PIP_H

#include <stdint.h>
#include "backend.h"

#ifndef CHS_WITH_RIC
#if defined(CHS_WITH_PIP)
#error "someip-pip shares the B006 session of someip-ric: build with WITH=\"ric pip\""
#endif
#endif

extern const struct chs_backend chs_backend_pip;

/* ---- addresses and ids (docs/PIP_MODELS.md) ---- */
#define PIP_CLUSTER_IP     0xA030C760u /* 160.48.199.96 */
#define PIP_SINK_PORT      30503u      /* B009 TCP */
#define PIP_SD_PORT        30490u      /* SOME/IP-SD (the specification's port; not seen on a car) */
#define PIP_SVC_SINK       0xB009u     /* DisplaySink */
#define PIP_SINK_INSTANCE  0x0001u
#define PIP_SINK_MAJOR     1u
#define PIP_SINK_EVENTGROUP 0x0001u
#define PIP_M_SWITCH_DONE  0x0001u     /* SinkSwitchCompleted(u8 selection, u8 status) */
#define PIP_EV_SWITCH      0x8001u     /* RequestSinkSwitch: f64 aspect, u16 w, u16 h, u8 selection */
#define PIP_SEL_HUD        0u
#define PIP_SEL_CLUSTER    1u
#define PIP_SEL_NONE       0xFFu

#define PIP_RES_ID         0x02000000u /* the first PictureInPicture resource of the ric_create answer */
#define PIP_RES_TYPE       0x02u
#define PIP_RES_CHOICE     3u          /* RICResourceUnion: PictureInPictureElement */
#define PIP_BACK_W         800u        /* the resource's size: the whole video-link backing, whatever the sink's size */
#define PIP_BACK_H         480u
#define PIP_COLOR_DEPTH    0u          /* as the head unit's navigation sets it (docs/PIP_MODELS.md section 3) */
#define PIP_PACKAGING      1u
#define PIP_JUNC_ID        0x07000000u /* the first model of type 7: the detailed maneuver 0 that carries the resource */
#define PIP_JUNC_TYPE      0x07u
#define PIP_JUNC_CHOICE    6u          /* GuidingData union choice of that model */
#define PIP_JUNC_MEMBER    54u         /* its member's length in bytes */
#define PIP_UNSET          0xFFFFFFFFu /* "no resource": what a model holds until a picture is attached */
#define PIP_M_CHECK_RES    0x0002u
#define PIP_M_SET_RES      0x0003u
#define PIP_M_GUIDING      0x000Bu

/* ---- the frame ---- */
#define PIP_FRAME_W        800u        /* the head unit's second display, the cluster's capture */
#define PIP_FRAME_H        480u
#define PIP_FRAME_BYTES    (PIP_FRAME_W * PIP_FRAME_H * 4u)
#define PIP_HDR_BYTES      84u         /* row 0: the metadata, 84 bytes (the rest of the row is 0) */
#define PIP_CTX_MAP        0x0FA2u     /* header bytes 18..19 with the cluster sink */
#define PIP_CTX_HUD        0x0FA1u     /* and with the HUD sink */
#define PIP_PIC_ROW        1u          /* first picture row */
#define PIP_MAX_W          PIP_FRAME_W
#define PIP_MAX_H          (PIP_FRAME_H - PIP_PIC_ROW)
#define PIP_CONTENT        1u          /* content type byte; 1 in every experiment */
#define PIP_FILL           0xFF000000u /* letterbox: opaque black */

/* Writes the header row (PIP_HDR_BYTES, the rest of them 0): frame id, plane, content type, the sink's map context. */
void pip_header(uint8_t *row, uint16_t frame_id, uint8_t plane, uint8_t content);
/* Composes a picture into a frame: scaled with its aspect kept into w x h (letterboxed with PIP_FILL) at
 * row PIP_PIC_ROW, column 0, through scratch (w * h pixels); the rest of the frame transparent black; header row
 * written. 0, or -1 for a size the frame cannot hold. */
int  pip_compose(uint8_t *frame, uint32_t *scratch, const struct chs_picture *src, uint16_t w, uint16_t h,
                 uint16_t frame_id, uint8_t plane);
/* The payloads (without the SOME/IP header). Each returns its length, 0 if cap is too small. */
unsigned pip_pl_check(uint8_t *out, unsigned cap, uint32_t handle);
unsigned pip_pl_resource(uint8_t *out, unsigned cap, uint32_t handle, uint16_t w, uint16_t h);
/* The detailed-maneuver model 0 with `resource` as its high-guidance picture (PIP_UNSET takes it away again). */
unsigned pip_pl_attach(uint8_t *out, unsigned cap, uint32_t handle, uint32_t resource);
unsigned pip_pl_switch_done(uint8_t *out, unsigned cap, uint8_t selection);
/* A SOME/IP-SD message: FindService B009 + SubscribeEventgroup B009/1 eventgroup 1 with our TCP endpoint. */
unsigned pip_sd_subscribe(uint8_t *out, unsigned cap, uint16_t session, uint32_t ip, uint16_t port, uint32_t ttl_s);
/* Parses an event 8001 payload: 0, or -1 when it is too short. */
int  pip_parse_switch(const uint8_t *pl, unsigned n, uint16_t *w, uint16_t *h, uint8_t *selection);
/* the display a selection means; CHS_DISPLAYS when none */
uint8_t pip_display_of(uint8_t selection);

struct pip_stats {
  uint8_t  sink_state;     /* PS_* */
  uint8_t  selection;      /* PIP_SEL_*, the last event's */
  uint8_t  answered;       /* SinkSwitchCompleted sent for it */
  uint8_t  out_state;      /* 1 output available, 0 installed but not available, -1 none */
  uint16_t sink_w, sink_h;
  uint32_t events, answers, subscribes, connects, drops;
  uint32_t frames, frames_dropped, res_sent;
  uint16_t frame_id;
  uint8_t  playing;        /* bit per display */
  uint8_t  element_on;
  char     out_name[24];
  char     out_why[96];
};
void pip_get_stats(struct pip_stats *s);

enum { PS_IDLE = 0, PS_CONNECTING, PS_CONNECTED };

#endif
