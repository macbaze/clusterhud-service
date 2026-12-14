/* pip_frame.c - the bytes of the picture-in-picture path: frame header row, composing a picture into a frame, the
 * B006 / B009 payloads and the SOME/IP-SD subscription. Pure functions, no state, no system calls.
 * Layouts and sources: docs/PIP_MODELS.md.
 */
#include "../../port/chs_port.h"
#include "../../render/render.h"
#include "pip.h"

static void pf_be16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void pf_be32(uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

/* Row 0 as the cluster's capture and its metadata check read it (docs/PIP_MODELS.md section 4), 84 bytes, all 0 but:
 *   0-1 frame id (BE)   4 display plane (1 cluster, 0 HUD)   5 1 on the HUD sink   7 content type
 *   18-19 the map context word (PIP_CTX_MAP on the cluster sink, PIP_CTX_HUD on the HUD's), BE
 * The "predicted" fields 8-15, the reserved bytes and the check bytes stay 0, as in the head unit's own frames. */
void pip_header(uint8_t *row, uint16_t frame_id, uint8_t plane, uint8_t content)
{
  unsigned i;
  uint32_t ctx = plane == PIP_SEL_HUD ? PIP_CTX_HUD : PIP_CTX_MAP;
  for (i = 0; i < PIP_HDR_BYTES; i++) row[i] = 0;
  pf_be16(row, frame_id);
  row[4] = plane;
  row[5] = plane == PIP_SEL_HUD ? 1u : 0u;
  row[7] = content;
  pf_be16(row + 18, ctx);
}

int pip_compose(uint8_t *frame, uint32_t *scratch, const struct chs_picture *src, uint16_t w, uint16_t h,
                uint16_t frame_id, uint8_t plane)
{
  uint32_t y;
  if (!frame || !scratch || !w || !h || w > PIP_MAX_W || h > PIP_MAX_H) return -1;
  /* scaled once into the sink's size (aspect kept, letterbox), then laid row by row into the frame */
  chs_scale(src, scratch, w, h, PIP_FILL);
  memset(frame, 0, PIP_FRAME_W * 4u);
  for (y = 0; y < h; y++) {
    uint8_t *row = frame + (PIP_PIC_ROW + y) * (PIP_FRAME_W * 4u);
    memcpy(row, scratch + y * w, (size_t)w * 4u);
    if (w < PIP_FRAME_W) memset(row + (size_t)w * 4u, 0, (size_t)(PIP_FRAME_W - w) * 4u);
  }
  for (y = PIP_PIC_ROW + h; y < PIP_FRAME_H; y++) memset(frame + y * (PIP_FRAME_W * 4u), 0, PIP_FRAME_W * 4u);
  pip_header(frame, frame_id, plane, PIP_CONTENT);
  return 0;
}

/* ric_checkResource(handle, id, type): asks the cluster whether the resource can be set (9 bytes) */
unsigned pip_pl_check(uint8_t *out, unsigned cap, uint32_t handle)
{
  if (cap < 9) return 0;
  pf_be32(out, handle);
  pf_be32(out + 4, PIP_RES_ID);
  out[8] = PIP_RES_TYPE;
  return 9;
}

/* ric_setResource(handle, id, type, RICResourceUnion 3 = PictureInPictureElement {id, type, w, h, colorDepth,
 * packagingType}) */
unsigned pip_pl_resource(uint8_t *out, unsigned cap, uint32_t handle, uint16_t w, uint16_t h)
{
  if (cap < 32) return 0;
  pf_be32(out, handle);
  pf_be32(out + 4, PIP_RES_ID);
  out[8] = PIP_RES_TYPE;
  pf_be32(out + 9, 11);              /* member length */
  pf_be32(out + 13, PIP_RES_CHOICE);
  pf_be32(out + 17, PIP_RES_ID);     /* AbstractImageStruct: ResourceStruct ... */
  out[21] = PIP_RES_TYPE;
  pf_be16(out + 22, w);              /* ... RicDimensionStruct */
  pf_be16(out + 24, h);
  out[26] = PIP_COLOR_DEPTH;
  out[27] = PIP_PACKAGING;
  return 28;
}

/* ric_setGuidingData(handle, id, type, GuidingData union 6, member of PIP_JUNC_MEMBER bytes): the detailed maneuver 0
 * (model type 7) with `resource` as its high-guidance picture. Member: AbstractManeuver (id u32, type u8) | u8 1 | 12 zero
 * bytes | u32 resource (at message byte 35) | 28 zero bytes | u32 PIP_UNSET (a second picture reference, none). The
 * field meanings between are not known; they are all 0 in the head unit's own model. */
unsigned pip_pl_attach(uint8_t *out, unsigned cap, uint32_t handle, uint32_t resource)
{
  unsigned i;
  if (cap < 17 + PIP_JUNC_MEMBER) return 0;
  for (i = 0; i < 17 + PIP_JUNC_MEMBER; i++) out[i] = 0;
  pf_be32(out, handle);
  pf_be32(out + 4, PIP_JUNC_ID);
  out[8] = PIP_JUNC_TYPE;
  pf_be32(out + 9, PIP_JUNC_MEMBER);
  pf_be32(out + 13, PIP_JUNC_CHOICE);
  pf_be32(out + 17, PIP_JUNC_ID);      /* AbstractManeuver: id, type */
  out[21] = PIP_JUNC_TYPE;
  out[22] = 1;
  pf_be32(out + 35, resource);
  pf_be32(out + 67, PIP_UNSET);
  return 17 + PIP_JUNC_MEMBER;
}

unsigned pip_pl_switch_done(uint8_t *out, unsigned cap, uint8_t selection)
{
  if (cap < 2) return 0;
  out[0] = selection;
  out[1] = 0;                     /* status 0: done (the cluster takes nothing else) */
  return 2;
}

/* SOME/IP-SD: header (service FFFF, method 8100, client 0, notification) | flags C0 (reboot, unicast) 000000 |
 * entries length | FindService B009 | SubscribeEventgroup B009/1 v1 eg 1, option 0 | options length |
 * IPv4 endpoint option (length 9, type 04, ip, proto 06 TCP, port) */
unsigned pip_sd_subscribe(uint8_t *out, unsigned cap, uint16_t session, uint32_t ip, uint16_t port, uint32_t ttl_s)
{
  uint8_t *p;
  if (cap < 16 + 4 + 4 + 32 + 4 + 12) return 0;
  pf_be16(out, 0xFFFF);
  pf_be16(out + 2, 0x8100);
  pf_be32(out + 4, 8u + 4u + 4u + 32u + 4u + 12u);
  pf_be16(out + 8, 0);
  pf_be16(out + 10, session);
  out[12] = 1;                    /* protocol version */
  out[13] = 1;                    /* interface version */
  out[14] = 0x02;                 /* notification */
  out[15] = 0;
  p = out + 16;
  p[0] = 0xC0; p[1] = 0; p[2] = 0; p[3] = 0;
  pf_be32(p + 4, 32);
  p += 8;
  /* FindService */
  p[0] = 0x00; p[1] = 0; p[2] = 0; p[3] = 0;
  pf_be16(p + 4, PIP_SVC_SINK);
  pf_be16(p + 6, 0xFFFF);
  p[8] = 0xFF;
  p[9] = (uint8_t)(ttl_s >> 16); p[10] = (uint8_t)(ttl_s >> 8); p[11] = (uint8_t)ttl_s;
  pf_be32(p + 12, 0xFFFFFFFFu);
  p += 16;
  /* SubscribeEventgroup, one option (index 0) */
  p[0] = 0x06; p[1] = 0; p[2] = 0; p[3] = 0x10;
  pf_be16(p + 4, PIP_SVC_SINK);
  pf_be16(p + 6, PIP_SINK_INSTANCE);
  p[8] = PIP_SINK_MAJOR;
  p[9] = (uint8_t)(ttl_s >> 16); p[10] = (uint8_t)(ttl_s >> 8); p[11] = (uint8_t)ttl_s;
  p[12] = 0; p[13] = 0;
  pf_be16(p + 14, PIP_SINK_EVENTGROUP);
  p += 16;
  pf_be32(p, 12);
  p += 4;
  pf_be16(p, 9);
  p[2] = 0x04;
  p[3] = 0;
  pf_be32(p + 4, ip);
  p[8] = 0;
  p[9] = 0x06;
  pf_be16(p + 10, port);
  return 16u + 4u + 4u + 32u + 4u + 12u;
}

int pip_parse_switch(const uint8_t *pl, unsigned n, uint16_t *w, uint16_t *h, uint8_t *selection)
{
  if (n < 13) return -1;
  /* bytes 0-7: the display's aspect ratio as a double (1.0 in every event seen) - not needed */
  *w = (uint16_t)(((unsigned)pl[8] << 8) | pl[9]);
  *h = (uint16_t)(((unsigned)pl[10] << 8) | pl[11]);
  *selection = pl[12];
  return 0;
}

uint8_t pip_display_of(uint8_t selection)
{
  if (selection == PIP_SEL_CLUSTER) return CHS_DISPLAY_CLUSTER;
  if (selection == PIP_SEL_HUD) return CHS_DISPLAY_HUD;
  return CHS_DISPLAYS;
}
