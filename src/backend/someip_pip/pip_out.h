/* pip_out.h - where the picture-in-picture frames go: the video link into the cluster.
 *
 * In the car the cluster captures the head unit's second video output (800x480, docs/PIP_MODELS.md section 6).
 * Two outputs exist behind this interface:
 *   udp     CHS_PIP_VIDEO=a.b.c.d:port - an emulator's video port (HMIEmu docs/INTERFACE.md): each datagram is
 *           BE u32 width, height, frame number, byte offset, then at most 8192 bytes of BGRA. Host and target.
 *   screen  the head unit's own output (target build): a QNX Screen window of ours on the head unit's second display
 *           (800x480), libscreen.so.1 by dlopen; constants and their evidence in src/port/chs_port.h, the choices in
 *           pip_out.c. pip_out_open() says which call failed when it cannot open. Not verified on a car.
 *           The host build has no screen output (only the test build, CHS_PIP_SCREEN_TEST, against a fake library).
 * Non-blocking: udp sends a frame in pieces from pip_out_pump(), PIP_OUT_PIECES datagrams per call; screen copies and
 * posts it whole in pip_out_begin() (one copy of 1.5 MB, one message to the Screen server) and is never busy.
 */
#ifndef PIP_OUT_H
#define PIP_OUT_H

#include <stdint.h>

#define PIP_OUT_PIECE  8192u
#define PIP_OUT_PIECES 64u

/* 1 available, 0 installed but not available (why says why), -1 no output at all. */
int  pip_out_open(char *name, unsigned name_cap, char *why, unsigned why_cap);
void pip_out_close(void);
/* Starts sending frame (PIP_FRAME_BYTES, row by row, 800 wide); the buffer must stay untouched until pip_out_busy()
 * is 0. 0 started, -1 not available or still sending the previous one. */
int  pip_out_begin(const uint8_t *frame, uint32_t frame_no);
/* Sends the next pieces. */
void pip_out_pump(void);
/* Nothing of ours is shown any more (playing stopped, BMW's navigation took over): screen hides its window so the
 * navigation's own picture on that display is seen again; the next pip_out_begin() shows it. udp: nothing to do. */
void pip_out_hide(void);
int  pip_out_busy(void);
/* One line for the log: frames out (screen: posted; udp: sent whole), frames given up with the call that failed last and its
 * errno, and (screen) whether the window is visible. */
void pip_out_report(char *b, unsigned cap);

#endif
