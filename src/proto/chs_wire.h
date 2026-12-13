/* chs_wire.h - the datagrams between a client and the service.
 * Contract file: described in docs/PROTOCOL.md, changed only together with it.
 * Used by src/client and src/svc; an app may also speak it directly.
 *
 * Every datagram is: struct chs_hdr, then one payload struct. Little endian,
 * naturally aligned, no implicit padding (every struct here has a size that is
 * a multiple of 4 and is checked by CHS_WIRE_CHECK below).
 */
#ifndef CHS_WIRE_H
#define CHS_WIRE_H

#include "clusterhud.h"

#define CHS_MAGIC        0x31534843u /* "CHS1" */
#define CHS_WIRE_VERSION 1u
#define CHS_PORT         42890       /* UDP, 127.0.0.1 only */
#define CHS_MAX_DGRAM    1400
#define CHS_LEASE_MS     3000        /* silence after which a session is dropped */
#define CHS_BEAT_MS      1000        /* the library's heartbeat period */
#define CHS_URGENT_MAX_MS 15000
#define CHS_GUIDANCE_FRESH_MS 10000u /* guidance not repeated for this long is hidden */
#define CHS_VIDEO_FRESH_MS     2000u /* video with no unit for this long is hidden */

struct chs_hdr {
  uint32_t magic;
  uint16_t version;
  uint16_t type;    /* CHS_M_* */
  uint32_t session; /* 0 in HELLO; from WELCOME afterwards */
  uint32_t seq;     /* sender's counter; an answer repeats the request's seq */
};

enum {
  /* client -> service */
  CHS_M_HELLO = 1, CHS_M_BEAT, CHS_M_BYE,
  CHS_M_CLAIM, CHS_M_RELEASE, CHS_M_URGENT,
  CHS_M_GUIDANCE, CHS_M_DRAW, CHS_M_BITMAP, CHS_M_VIDEO,
  CHS_M_CAPS_REQ, CHS_M_AREA_REQ, CHS_M_PROBE_REQ,
  CHS_M_PREF_GET, CHS_M_PREF_SET,
  CHS_M_SEEN, /* 16: MOST messages another process saw (the HMI plugin); no session needed, never answered */
  /* service -> client */
  CHS_M_WELCOME = 64, CHS_M_ACK, CHS_M_EVENT,
  CHS_M_CAPS, CHS_M_AREA, CHS_M_PROBE, CHS_M_PREF
};

struct chs_m_hello   { char app[16]; uint32_t abi; uint32_t pid; };
struct chs_m_welcome { uint32_t epoch; uint32_t lease_ms; uint32_t abi; uint32_t reserved; };
/* epoch: the service's start time; a different epoch in any answer means the
 * service was restarted and the session is gone. */

struct chs_m_ack {
  int32_t  code;      /* CHS_OK or CHS_E_* */
  uint32_t epoch;
  struct chs_limit limit; /* filled with CHS_E_TOO_BIG */
};

struct chs_m_event { struct chs_event ev; uint32_t epoch; };

struct chs_m_where  { uint8_t display, area, kinds, level; uint32_t flags; uint32_t ms; };
/* CLAIM: kinds, flags.  RELEASE: display, area.  URGENT: level, ms.
 * AREA_REQ / PROBE_REQ: display, area. */

/* DRAW: the struct chs_drawing itself is in the shared file
 * clusterhud-<session>-<display><area>d (note the trailing "d": an area can
 * hold a drawing and a bitmap file at once); this message says it is ready. */
struct chs_m_draw { uint8_t display, area, remove, reserved; uint32_t frame; uint32_t bytes; };

/* BITMAP / VIDEO: the bytes are in the shared file, see docs/PROTOCOL.md. */
struct chs_m_bitmap {
  uint8_t  display, area, format, flags;
  int16_t  x, y;
  uint16_t w, h;
  uint8_t  slot, remove; uint8_t colours, reserved; /* colours: chs_bitmap.colours (0.5.9; zero from older clients) */
  uint32_t stride;
  uint32_t frame;  /* the shared file's sequence number this message is about */
  uint32_t bytes;
};
struct chs_m_video {
  uint8_t  display, area, codec, flags;
  uint16_t w, h;
  uint32_t pts_ms;
  uint32_t frame;
  uint32_t bytes;
};

struct chs_m_area  { uint8_t display, area; uint16_t reserved; struct chs_area_info info; };
struct chs_m_probe { uint8_t display, area; uint8_t final; uint8_t reserved; struct chs_bitmap_info info; };
/* final 0: figures from the profile, a measured answer follows; 1: last word. */

struct chs_m_pref  { char key[32]; char value[160]; };

/* SEEN: MOST HUDTerminal messages that another process on the unit saw and the service's own DSI client does not get (a DSI
 * client receives only what is addressed to it; MINI F54, 2026-12-09). The HMI plugin, which sees all of them, forwards the few
 * that matter: other clients' drawing calls, HUDSelection status, the navigation's set-up answers, CarPlay's night mode
 * (docs/PROTOCOL.md "Factory signs"). Up to CHS_SEEN_MAX records a datagram; records past `count` are zero. */
#define CHS_SEEN_MAX  8
#define CHS_SEEN_DATA 32
struct chs_seen_rec {
  uint16_t src, dst;        /* MOST device addresses as the sender saw them */
  uint8_t  fb, inst, op, n; /* n: bytes in d, at most CHS_SEEN_DATA */
  uint16_t fkt;
  uint16_t age_ms;          /* how long the record waited at the sender before the datagram went (65535 = longer) */
  uint32_t full;            /* bytes of the whole message's data */
  uint32_t hash;            /* FNV-1a 32 (basis 2166136261, prime 16777619) over the whole data, not only d */
  uint8_t  d[CHS_SEEN_DATA];
};
struct chs_m_seen {
  uint8_t  count, reserved;
  uint16_t dropped;         /* records the sender left out since its previous datagram (its rate limit) */
  uint32_t reserved2;
  struct chs_seen_rec rec[CHS_SEEN_MAX];
};

/* Header of the shared file /dev/shmem/clusterhud-<session as 8 hex>-<display><area>.
 * The writer fills the bytes first and sets `frame` last. */
struct chs_shm_hdr { uint32_t magic; uint32_t frame; uint32_t bytes; uint32_t taken; };
/* taken: the service stores the last frame number it has consumed. */

#define CHS_WIRE_CHECK(name, bytes) typedef char chs_check_##name[(sizeof(struct name) == (bytes)) ? 1 : -1]
CHS_WIRE_CHECK(chs_hdr, 16);
CHS_WIRE_CHECK(chs_event, 20);
CHS_WIRE_CHECK(chs_lane, 4);
CHS_WIRE_CHECK(chs_guidance, 304);
CHS_WIRE_CHECK(chs_drawing, 5216);
CHS_WIRE_CHECK(chs_m_draw, 12);
CHS_WIRE_CHECK(chs_area_caps, 24);
CHS_WIRE_CHECK(chs_display_caps, 84);
CHS_WIRE_CHECK(chs_caps, 232);
CHS_WIRE_CHECK(chs_area_info, 136);
CHS_WIRE_CHECK(chs_bitmap_info, 56);
CHS_WIRE_CHECK(chs_limit, 12);
CHS_WIRE_CHECK(chs_m_bitmap, 28);
CHS_WIRE_CHECK(chs_m_video, 20);
CHS_WIRE_CHECK(chs_seen_rec, 52);
CHS_WIRE_CHECK(chs_m_seen, 424);

#endif
