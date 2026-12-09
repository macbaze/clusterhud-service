/* vmost.h - what link_vmost.c uses of the EntryNav2 / Entry Evo vMOST client library, libvmostclient.so.1 (vMOST 1.6, plain C),
 * read in 3bb8 002_079_004 /usr/local/lib/libvmostclient.so.1.6.0 (ARM). Shared with the host test's stand-in library
 * (tests/vmost/fake_vmostclient.c), which is built from the same declarations.
 *
 *   int vmostConnect(cb, user, flag)       0x4b78: cb -> mostMsgReceivedClientCb, user -> gUserData, then connectToServer.
 *                                          flag 0: no GLib thread, the caller runs vmostProcessMessages. 27: already connected.
 *                                          Retries forever when vmostd's socket is missing (check it first).
 *   cb(msg, user)                          from vmostProcessMessages (0x2480: blx through mostMsgReceivedClientCb, r1 = *gUserData),
 *                                          on the caller's thread; msg->data valid during the call only.
 *   int vmostProcessMessages(void)         reads what vmostd has sent (vmostSockAvailableBytes first) and runs cb; 26 unconnected.
 *   int vmostFblockShadowRegister(fb, inst) proxy of fb/inst; the library does not check its connection (writes a closed socket).
 *   int vmostMostMsgSend(const msg *)      tail call to sendMostMsg; 26 unconnected.
 *   int vmostMostPacketizerFlush(dev, fb, inst, fkt, op)   closes a packetizer bundle (EB navigation: dev, 0x82, inst, 0x300, 0)
 *   int vmostOwnAddrGet(uint16_t *)        0x4fe8: vmostIoctl(0, ...) and the node address written to *out.
 *   int connected                          data symbol, 1 from vmostConnect until the library drops the connection itself (a read or
 *                                          write that failed calls its own vmostDisconnect). A second vmostDisconnect aborts in glibc:
 *                                          never call it.
 */
#ifndef CHS_VMOST_H
#define CHS_VMOST_H

#include <stdint.h>

/* 24 bytes on 32-bit ARM (libVMostAdapter's MostHighPacketizer and libvmostcpp build it so; a received message has the same
 * layout). tx: 0 normal, 2 = into vmostd's packetizer (sent at the next flush), > 2 refused (isMessageValid). */
struct vmost_msg {
  uint16_t addr;           /* target when sending; when received: the address vmostd gives (see link_vmost.c) */
  uint8_t fb, inst;
  uint16_t fkt, pad0;
  uint32_t op;
  uint16_t len, pad1;
  const uint8_t *data;
  uint32_t tx;
};

#define VMOST_TX_NORMAL 0u
#define VMOST_TX_PACKETIZER 2u
#define VMOST_ERR_ALREADY 27
#define VMOST_ERR_NOT_CONNECTED 26

typedef void (*vmost_cb)(void *msg, void *user);
typedef int (*vmost_connect_fn)(vmost_cb, void *, int);
typedef int (*vmost_shadow_fn)(uint8_t, uint8_t);
typedef int (*vmost_process_fn)(void);
typedef int (*vmost_send_fn)(const struct vmost_msg *);
typedef int (*vmost_flush_fn)(uint16_t, uint8_t, uint8_t, uint16_t, uint32_t);
typedef int (*vmost_ownaddr_fn)(uint16_t *);

#endif
