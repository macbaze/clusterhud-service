/* render.h - turning content into what a display takes. Contract file.
 * Used by the back ends; implemented by package E in src/render.
 * Integer only, no allocation: callers own every buffer.
 */
#ifndef CHS_RENDER_H
#define CHS_RENDER_H

#include "clusterhud.h"
#include "backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- fitting a drawing to a unit ---------------------------------------- */

/* The service never invents a picture; these only make the app's drawing
 * acceptable to the unit. Arrows, gauges and effects are made on the app's
 * side (include/clusterhud_draw.h, src/draw). */

struct chs_fit {
  struct chs_box box;      /* the area's box in the unit's own coordinates */
  uint16_t max_points;     /* per polygon, by the transmission type in use */
  uint16_t max_polys;      /* per picture */
  uint8_t  convex_only;    /* unit takes no concave polygon: split into convex ones */
  uint8_t  straight_first; /* CHS_QUIRK_POLY_FIRST_POINT: never start a polygon on a point that lies on a straight line */
  uint8_t  outline_only;   /* unit cannot fill */
  uint8_t  reserved;
};

/* Checks only: CHS_OK, or the CHS_E_* and limit the app is told (a point
 * outside the box, too many polygons, a shape the unit cannot take even after
 * splitting). Used by the core before a drawing is accepted. */
int chs_fit_check(const struct chs_drawing *in, const struct chs_fit *f, struct chs_limit *lim);

/* Same polygons, moved into the unit's coordinates and made acceptable: a
 * polygon over max_points is cut into several along its own edges, concave
 * ones split when convex_only, first points rotated when straight_first.
 * The covered pixels stay the same. Returns polygons written or a CHS_E_*. */
int chs_fit_drawing(const struct chs_drawing *in, const struct chs_fit *f, struct chs_drawing *out);

/* ---- text --------------------------------------------------------------- */

/* UTF-8 to the display's coding (0 UTF-16BE, 1 ISO-8859-15, 2 UTF-8).
 * ISO-8859-15 follows nbtevo-carplay-advanced 1.5.2 byte for byte: a
 * character the coding lacks is left out (one space between the kept parts,
 * never "?"), U+00A4 goes out as 0xA4, Hangul is romanised. `flags` bit 0
 * (CHS_TEXT_ROMAN) romanises Hangul in the other codings too (used after a
 * unit refused the text). Returns bytes written; writes no
 * terminator (the caller appends 00 00 for UTF-16, 00 otherwise). */
#define CHS_TEXT_ROMAN 0x01u
int chs_text_encode(const char *utf8, uint8_t coding, uint8_t *out, unsigned max);
int chs_text_encode2(const char *utf8, uint8_t coding, uint32_t flags, uint8_t *out, unsigned max);

/* ---- pictures ----------------------------------------------------------- */

/* In struct chs_picture, stride is in bytes; 0 means w * 4.
 * Compress for MOST C05. Both return bytes written, or -needed when max is
 * too small (so the caller can report CHS_LIM_BYTES with the real figure).
 * `scratch` must hold w*h*2 bytes (rle16) or w*h*4 (rle32). */

/* Format 0x83: 16-bit RLE of ARGB1555 as the MINI units take it. colours > 0
 * reduces the picture to that many colours first (median cut). */
int chs_c05_rle16(const struct chs_picture *p, uint8_t colours, uint8_t *out, uint32_t max, uint8_t *scratch);
/* The same with red and blue swapped when bgr is set (a unit that shows sent red as blue: MINI digital cluster). */
int chs_c05_rle16x(const struct chs_picture *p, uint8_t colours, uint8_t bgr, uint8_t *out, uint32_t max, uint8_t *scratch);
/* Format 0x81: 32-bit RLE, ABGR, as the 6WB units take it. */
int chs_c05_rle32(const struct chs_picture *p, uint8_t *out, uint32_t max, uint8_t *scratch);
/* ... with a colour cut: colours 2..255 median-cuts it (as 0x83's; scratch then needs w x h x 2 bytes), else rgb_bits 0xRGB keeps
 * that many bits of each channel (1..7; 8 or 0 = the channel as given; 0x444 = 4096 colours); colours 0 and rgb_bits 0 = rle32 */
int chs_c05_rle32x(const struct chs_picture *p, uint8_t colours, uint16_t rgb_bits, uint8_t *out, uint32_t max, uint8_t *scratch);
/* chs_c05_rle32x with smoothing (0.5.12): smooth 1 runs Lee's sigma filter twice before the fixed cut and joins stray pixels after
 * it (c05.c); only with a cut (rgb_bits) and without a count. scratch must hold w x h x 4 bytes, 4-byte aligned. */
int chs_c05_rle32s(const struct chs_picture *p, uint8_t colours, uint16_t rgb_bits, uint8_t smooth, uint8_t *out, uint32_t max,
                   uint8_t *scratch);

/* Scale src into dst (both ARGB8888), keeping the aspect, filling the rest
 * with `fill`. Nearest neighbour is enough. */
void chs_scale(const struct chs_picture *src, uint32_t *dst, uint16_t dw, uint16_t dh, uint32_t fill);

/* ---- video (optional module, CHS_WITH_H264) ----------------------------- */

struct chs_h264;
struct chs_h264 *chs_h264_open(void);
/* Feeds one unit; returns 1 and a picture valid until the next call when a
 * frame came out, 0 when not yet, <0 on a broken stream. */
int  chs_h264_decode(struct chs_h264 *d, const struct chs_video *unit, const uint8_t *data, struct chs_picture *out);
void chs_h264_close(struct chs_h264 *d);

#ifdef __cplusplus
}
#endif
#endif
