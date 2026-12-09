/* chs_port.h - the one place where the client library and the service reach the C library and the system.
 *
 * Host (CHS_HOST): the normal system headers; a few thin wrappers hide the differences the code cares about.
 *
 * Head unit (QNX 6.5, ARMv7): the freestanding compiler has no system headers and no SDK is used (docs/BUILD_RULES.md rule 10),
 * so everything the code needs is declared here by hand. A mistake here is not caught by the build: the stand-in libc.so.3 is
 * empty and the link allows any undefined symbol. So every constant and layout below says where it was checked:
 *
 *   [V] verified: the same value or call is used on the real unit by nbtevo-carplay-advanced (file:line, in its src/), or the
 *       function is an undefined import of one of that project's shipped plugin .so files, which load and run in the car
 *       (checked with `nm -D -u`, listed in build.sh as VERIFIED_IMPORTS).
 *   [C] constant from the QNX 6.5 headers' public documentation, confirmed by behaviour on the car, not by reading a file of
 *       this project (the value worked in nbtevo-carplay-advanced 1.5.x).
 *   [U] unverified: QNX 6.5 header value / libc export written from memory. Listed in the package report; a risk on the unit.
 *   [I] the same value or layout at a call site of iDriveDeck's qcc-built libShiftDeck.so (its release package, launch() in
 *       diagnostic_worker.h, disassembled): built with the QNX 6.5 headers, and that plugin runs in cars.
 *   [F] firmware: the head unit's own programs pass this number for this name (their error or log strings name the property
 *       next to the call; binary of the mini-f54 IDEmu environment's istep tree + address, disassembled), and it is the value
 *       of the public QNX 6.5 SP1 screen.h documentation. Seen in the unit's code, not yet in a call of ours on a car.
 *
 * Must be the first include of every .c file (it sets the feature macros for the host).
 */
#ifndef CHS_PORT_H
#define CHS_PORT_H

/* The shared-file directory (/dev/shmem on the unit, CHS_SHM_DIR on a computer): at most CHS_SHM_DIR_MAX - 1 characters, the same
 * limit for the client library and the service. Both refuse to start with a longer one (chs_open returns NULL, the service exits)
 * instead of cutting the names of the shared files. CHS_SHM_PATH_MAX holds the directory and the longest name put in it
 * ("/clusterhud-<session 8 hex>-<display><area>d", "/clusterhud-null-factory": 24 characters). */
#define CHS_SHM_DIR_MAX  112
#define CHS_SHM_PATH_MAX (CHS_SHM_DIR_MAX + 32)

#ifdef CHS_HOST

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static inline long chs_lseek(int fd, long off, int whence) { return (long)lseek(fd, (off_t)off, whence); }

/* The socket address, the same two calls as on the unit (see below): host layout inside. */
struct chs_sockaddr_in { struct sockaddr_in in; };
static inline void chs_sa_set(struct chs_sockaddr_in *sa, uint32_t ip_host_order, uint16_t port_host_order)
{
  memset(sa, 0, sizeof *sa);
#ifdef __APPLE__
  sa->in.sin_len = sizeof sa->in;
#endif
  sa->in.sin_family = AF_INET;
  sa->in.sin_port = htons(port_host_order);
  sa->in.sin_addr.s_addr = htonl(ip_host_order);
}
static inline void chs_sa_get(const struct chs_sockaddr_in *sa, uint32_t *ip_host_order, uint16_t *port_host_order)
{
  *port_host_order = ntohs(sa->in.sin_port);
  *ip_host_order = ntohl(sa->in.sin_addr.s_addr);
}
#define CHS_LIBSOCKET "libsocket.so.3"
/* getpeername as the unit's code reaches it (a dlsym'd pointer, see the head-unit part): the same pointer type on both builds. */
typedef int (*chs_getpeername_fn)(int, void *, unsigned *);

#define CHS_SHM_DEFAULT  "/dev/shmem" /* unchanged on a computer: tests and tools set CHS_SHM_DIR */
#define CHS_HOME_DEFAULT "/var/opt/hmi/data/rw/clusterhud"
#define CHS_FILE_MODE 0644
#define CHS_DIR_MODE  0755
static inline void chs_shared(const char *path, unsigned mode) { (void)path; (void)mode; }

#elif defined(CHS_LINUX) /* ---- EntryNav2 / Entry Evo: Linux 3.12, Ubuntu EGLIBC 2.15, ARMv7 hard-float ----------- */

/* Research build (docs/ENTRYNAV2.md, build_linux.sh): the same freestanding rules as the QNX unit, other numbers. Marks:
 *   [L] symbol checked by the link: build_linux.sh links with -z defs against the unit's own libc.so.6 / libdl.so.2 / librt.so.1
 *       (rootfs of 3bb8 002_079_004), so a name that is not exported there fails the build.
 *   [Q] constant used by a call that ran in QEMU with the unit's glibc and kernel 6.1 (docs/ENTRYNAV2.md "QEMU proof").
 *   [A] Linux ARM EABI value (asm-generic / glibc bits for ARM), written from the public headers, not yet exercised. */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

typedef long ssize_t;

extern void *memcpy(void *, const void *, size_t);   /* [L] */
extern void *memmove(void *, const void *, size_t);  /* [L] */
extern void *memset(void *, int, size_t);            /* [L] */
extern int memcmp(const void *, const void *, size_t);
extern int strcmp(const char *, const char *);
extern size_t strlen(const char *);
extern void *malloc(size_t);
extern void *calloc(size_t, size_t);
extern void free(void *);

extern char *getenv(const char *);
extern int getpid(void);
extern int kill(int, int);
extern void _exit(int);
extern void (*signal(int, void (*)(int)))(int);
#define SIGPIPE 13                      /* [A] */
#define SIG_IGN ((void (*)(int))1)      /* [A] */
#define SIGTERM 15                      /* [Q] the installer's stop ended the service */
extern int snprintf(char *, size_t, const char *, ...);
extern int vsnprintf(char *, size_t, const char *, va_list);
extern int usleep(unsigned);

extern int open(const char *, int, ...);
extern ssize_t read(int, void *, size_t);
extern ssize_t write(int, const void *, size_t);
extern int close(int);
extern int unlink(const char *);
extern int rename(const char *, const char *);
extern int mkdir(const char *, unsigned);
extern int chmod(const char *, unsigned);
extern long lseek(int, long, int);  /* 32-bit off_t: the unit's glibc without _FILE_OFFSET_BITS=64 */
static inline long chs_lseek(int fd, long off, int whence) { return lseek(fd, off, whence); }

#define O_RDONLY   0       /* [Q] */
#define O_WRONLY   1       /* [Q] */
#define O_RDWR     2       /* [A] */
#define O_CREAT    0x40    /* [Q] 0100 octal: pid, state, log and state/ files made */
#define O_TRUNC    0x200   /* [Q] 01000 octal */
#define O_APPEND   0x400   /* [Q] 02000 octal: the log */
#define O_NONBLOCK 0x800   /* [Q] 04000 octal */
#define SEEK_SET   0
#define SEEK_END   2
extern int fcntl(int, int, ...);
#define F_GETFL 3          /* [Q] */
#define F_SETFL 4          /* [Q] */

/* errno lives behind __errno_location in glibc (QNX: __get_errno_ptr) */
extern int *__errno_location(void);
#define errno (*__errno_location())
#define EPERM 1
#define ESRCH 3
#define EINTR 4
#define EAGAIN 11          /* [Q] */
#define EWOULDBLOCK 11

/* clock_gettime is in librt.so.1 on glibc 2.15 (it moved into libc only in 2.17): build_linux.sh links librt [L] */
struct timespec { long tv_sec, tv_nsec; };
extern int clock_gettime(int, struct timespec *);
#define CLOCK_REALTIME  0
#define CLOCK_MONOTONIC 1  /* [Q] QNX: 2 */

/* dlopen / dlsym are in libdl.so.2 on glibc 2.15 [L] */
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
#define RTLD_NOW 2         /* [Q] */

/* starting a process: no spawnle on Linux; src/client/spawn.c forks twice and execs /bin/sh (CHS_LINUX branch) */
extern int fork(void);
extern int setsid(void);
extern int execle(const char *, const char *, ...);
extern int waitpid(int, int *, int);

/* sockets are in libc.so.6 itself; the code still looks them up with dlsym (one path for both units) */
#define CHS_LIBSOCKET "libc.so.6"
#define AF_INET       2    /* [Q] */
#define SOCK_STREAM   1    /* [A] */
#define SOCK_DGRAM    2    /* [Q] */
#define MSG_PEEK      0x2  /* [Q] */
#define MSG_DONTWAIT  0x40 /* [Q] QNX: 0x80 */
/* Linux sockaddr_in: no length byte, 16-bit family in host order (little-endian on the unit), port and address big-endian */
struct chs_sockaddr_in { uint8_t family[2], port[2], addr[4], zero[8]; };
typedef unsigned socklen_t;
typedef int (*chs_getpeername_fn)(int, void *, unsigned *);
static inline void chs_sa_set(struct chs_sockaddr_in *sa, uint32_t ip_host_order, uint16_t port_host_order)
{
  unsigned i;
  uint8_t *z = (uint8_t *)sa;
  for (i = 0; i < sizeof *sa; i++) z[i] = 0;
  sa->family[0] = AF_INET;
  sa->port[0] = (uint8_t)(port_host_order >> 8);
  sa->port[1] = (uint8_t)port_host_order;
  sa->addr[0] = (uint8_t)(ip_host_order >> 24);
  sa->addr[1] = (uint8_t)(ip_host_order >> 16);
  sa->addr[2] = (uint8_t)(ip_host_order >> 8);
  sa->addr[3] = (uint8_t)ip_host_order;
}
static inline void chs_sa_get(const struct chs_sockaddr_in *sa, uint32_t *ip_host_order, uint16_t *port_host_order)
{
  *port_host_order = (uint16_t)(((unsigned)sa->port[0] << 8) | sa->port[1]);
  *ip_host_order = ((uint32_t)sa->addr[0] << 24) | ((uint32_t)sa->addr[1] << 16) | ((uint32_t)sa->addr[2] << 8) | sa->addr[3];
}

/* /dev/shm is systemd's tmpfs on the unit. The home: /var/local is persistent but mounted noexec (PerspartitionMount.sh),
 * so the service library cannot be preloaded from there; /opt/app/cisu (mmcblk0p6) is persistent and executable. */
#define CHS_SHM_DEFAULT  "/dev/shm"
#define CHS_HOME_DEFAULT "/opt/app/cisu/clusterhud"
/* Services run under their own users here (CARPLAY as carplay, uid 1081; HmiMain3D as root), and the service runs as the user of
 * the app that started it: a later service started by another app must be able to rewrite its files and folders. So what the
 * service and the client create is shared (the umask, 002 for CARPLAY and 022 for root, would cut the mode: chs_shared() sets it
 * after creation). /dev/shm is sticky: a file can be rewritten by another user, not removed or renamed over. */
#define CHS_FILE_MODE 0666
#define CHS_DIR_MODE  0777
static inline void chs_shared(const char *path, unsigned mode) { chmod(path, mode); }

#else /* ---- the head unit ------------------------------------------------------------------------------------------ */

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

/* ssize_t: 32-bit on ARM. size_t comes from the compiler's <stddef.h> (unsigned int), the same size as the unsigned long the
 * verified declarations in nbtevo-carplay-advanced use: the ARM calling convention cannot tell them apart. */
typedef long ssize_t;

/* ---- memory and strings: libc.so.3 [V] memcpy memset memmove strcmp strlen malloc calloc free (build.sh VERIFIED_IMPORTS) */
extern void *memcpy(void *, const void *, size_t);
extern void *memmove(void *, const void *, size_t);
extern void *memset(void *, int, size_t);
extern int strcmp(const char *, const char *);
extern size_t strlen(const char *);
extern void *malloc(size_t);
extern void *calloc(size_t, size_t);
extern void free(void *);
/* memcmp is not among the verified imports: a local one (no libc call, no new import). */
static inline int chs_memcmp(const void *a, const void *b, size_t n)
{
  const unsigned char *p = (const unsigned char *)a, *q = (const unsigned char *)b;
  while (n--) {
    if (*p != *q) return *p < *q ? -1 : 1;
    p++;
    q++;
  }
  return 0;
}
#define memcmp chs_memcmp

/* ---- process and environment [V] getenv getpid kill _exit snprintf; [U] vsnprintf (only src/svc/log.c: libc.so.3 exports
 * it next to snprintf, but no verified plugin imports it) */
extern char *getenv(const char *);
extern int getpid(void);
extern int kill(int, int);
extern void _exit(int);
/* signal: to ignore SIGPIPE at service start (a send on a TCP connection the cluster reset must not end the process).
 * [U] no shipped plugin of nbtevo-carplay-advanced calls or imports signal()/sigaction (a write to a closed pipe
 * "gets SIGPIPE" on QNX as everywhere). `signal` is a libc.so.3 export on every QNX 6.x; SIGPIPE = 13 and SIG_IGN = (handler)1 are QNX's
 * <signal.h> values (POSIX numbering), written from memory. build.sh lists the import as UNVERIFIED. */
extern void (*signal(int, void (*)(int)))(int);
#define SIGPIPE 13                      /* [U] */
#define SIG_IGN ((void (*)(int))1)      /* [U] */
/* ... and to catch SIGTERM, the installer's stop (docs/ARCHITECTURE.md "After replacing"): the handler only sets a flag, the loop
 * then clears the displays and ends. SIGTERM = 15 is the POSIX number QNX uses. [U] */
#define SIGTERM 15                      /* [U] */
extern int snprintf(char *, size_t, const char *, ...);
extern int vsnprintf(char *, size_t, const char *, va_list);
extern int usleep(unsigned);

/* ---- files [V] open read write close unlink rename mkdir chmod lseek (imports of the shipped plugins) */
extern int open(const char *, int, ...);   /* cpm.cpp:46 */
extern ssize_t read(int, void *, size_t);  /* reboot.c, hud.h */
extern ssize_t write(int, const void *, size_t);
extern int close(int);
extern int unlink(const char *);           /* probe.cpp:26 */
extern int rename(const char *, const char *); /* cpm.cpp:64 */
extern int mkdir(const char *, unsigned);  /* cpm.cpp:50 */
extern int chmod(const char *, unsigned);  /* cpm.cpp:60 */
/* lseek: declared with a 32-bit offset exactly as cpm.cpp:63 does (used there as lseek(fd, 0, 2) on the car). QNX 6.5 also has
 * lseek64; nobody on the unit has called a non-zero offset through this declaration, ours are below 8 MiB. */
extern long lseek(int, long, int);         /* [V] symbol and 32-bit form: cpm.cpp:63,1482 */
static inline long chs_lseek(int fd, long off, int whence) { return lseek(fd, off, whence); }

/* open flags */
#define O_RDONLY   0x0000 /* [V] open(path, 0): hud.h:650, reboot.c */
#define O_WRONLY   0x0001 /* [V] 0x109 = O_WRONLY|O_CREAT|O_APPEND: pinch.c:69 */
#define O_RDWR     0x0002 /* [I] launch() opens /dev/null with flag 2 */
#define O_APPEND   0x0008 /* [V] pinch.c:69 (0x109) */
#define O_NONBLOCK 0x0080 /* [C] QNX 6.5 <fcntl.h> value, seen working on the car in nbtevo-carplay-advanced 1.5.x */
#define O_CREAT    0x0100 /* [V] pinch.c:69, rghook.c:526 (0x101) */
#define O_TRUNC    0x0200 /* [V] hud.h:1848, rghook.c:198 (0x301 = O_WRONLY|O_CREAT|O_TRUNC) */
#define SEEK_SET   0      /* [V] cpm.cpp:1482 uses whence 2 = SEEK_END; 0 is the same family of values */
#define SEEK_END   2      /* [V] cpm.cpp:1482 */
/* fcntl: [V] import of cpm; F_GETFL 3 / F_SETFL 4 are QNX 6.5 <fcntl.h> values [C] */
extern int fcntl(int, int, ...);
#define F_GETFL 3 /* [C] QNX 6.5 <fcntl.h> value, seen working on the car in nbtevo-carplay-advanced 1.5.x */
#define F_SETFL 4 /* [C] QNX 6.5 <fcntl.h> value, seen working on the car in nbtevo-carplay-advanced 1.5.x */

/* ---- errno: [V] __get_errno_ptr is an import of the shipped plugins; the numbers are QNX's errno.h [U] (POSIX numbering) */
extern int *__get_errno_ptr(void);
#define errno (*__get_errno_ptr())
#define EPERM 1 /* [U] */
#define ESRCH 3 /* [U] */
#define EINTR 4 /* [U] */
#define EAGAIN 11      /* [U] QNX 6.5 errno.h; written from memory */
#define EWOULDBLOCK 11 /* [U] the same number as EAGAIN on QNX */

/* ---- clock [V] clock_gettime (pinch.c:53,65): struct of two longs, CLOCK_MONOTONIC = 2 */
struct timespec { long tv_sec, tv_nsec; }; /* [V] pinch.c:49-52 (struct pinch_ts { long sec, nsec }), hud.h:37 */
extern int clock_gettime(int, struct timespec *);
#define CLOCK_REALTIME  0 /* [U] POSIX value; the epoch of the service is its start time */
#define CLOCK_MONOTONIC 2 /* [V] pinch.c:65, rghook.c:127 */

/* ---- dynamic loading [V] dlopen dlsym, RTLD_NOW = 2 (rghook.c:105) ---- */
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
#define RTLD_NOW 2

/* ---- starting a process [V] spawnle (rghook.c:1355, 1373): P_NOWAITO = 3 */
extern int spawnle(int, const char *, const char *, ...);
#define P_NOWAITO 3 /* [V] rghook.c:1373 */
/* spawn() with an explicit descriptor map: the child gets only the descriptors named (QNX spawn(): with fd_count > 0 nothing
 * else is inherited), the way iDriveDeck's plugin starts its workers [I]. spawn, sigemptyset, sigfillset and waitpid are
 * imports of that plugin and exports of the unit's libc.so.3. */
typedef struct { long bits[2]; } chs_sigset_t;  /* [I] 8 bytes: sigmask at +8, sigdefault at +16 of struct inheritance */
struct chs_inheritance {                       /* [I] launch() clears 88 bytes; flags at +0 */
  unsigned long flags;
  int pgroup;
  chs_sigset_t sigmask;
  chs_sigset_t sigdefault;
  char rest[64];
};
#define CHS_SPAWN_SIGMASK_SIGDEF 6u /* [I] SPAWN_SETSIGMASK | SPAWN_SETSIGDEF as launch() stores them */
extern int spawn(const char *, int, const int *, const struct chs_inheritance *, char *const *, char *const *);
extern int sigemptyset(chs_sigset_t *);
extern int sigfillset(chs_sigset_t *);
extern int waitpid(int, int *, int);
#define WNOHANG 0x0040 /* [I] waitpid(child, 0, 64) */

/* ---- sockets. The functions are NOT in libc.so.3 but in libsocket.so.3: looked up with dlsym ---- */
#define CHS_LIBSOCKET "libsocket.so.3" /* [C] QNX 6.5 library name, seen working on the car in nbtevo-carplay-advanced 1.5.x */
#define AF_INET       2                /* [C] QNX 6.5 <sys/socket.h> value, seen working on the car in nbtevo-carplay-advanced 1.5.x */
#define SOCK_STREAM   1                /* [C] QNX 6.5 <sys/socket.h> value, seen working on the car in nbtevo-carplay-advanced 1.5.x */
#define SOCK_DGRAM    2                /* [U] QNX 6.5 value (BSD numbering); only SOCK_STREAM = 1 is [C] */
#define MSG_PEEK      0x2              /* [C] QNX 6.5 <sys/socket.h> value, seen working on the car in nbtevo-carplay-advanced 1.5.x */
#define MSG_DONTWAIT  0x80             /* [C] QNX 6.5 <sys/socket.h> value, seen working on the car in nbtevo-carplay-advanced 1.5.x */
/* BSD sockaddr_in with the length byte [C] QNX 6.5 <netinet/in.h> layout (len, family, port[2], addr[4], zero[8]), seen working on the car in nbtevo-carplay-advanced 1.5.x.
 * Byte-wise so that no alignment or byte-order question arises: use chs_sa_set / chs_sa_get. */
struct chs_sockaddr_in { uint8_t len, family, port[2], addr[4], zero[8]; };
typedef unsigned socklen_t; /* [U] 32-bit */
/* getpeername: in libsocket.so.3, looked up with dlsym like the others. [C] QNX 6.5 libsocket.so.3 export with this
 * signature (int, void *, unsigned *), seen working on the car in nbtevo-carplay-advanced 1.5.x. */
typedef int (*chs_getpeername_fn)(int, void *, unsigned *);
static inline void chs_sa_set(struct chs_sockaddr_in *sa, uint32_t ip_host_order, uint16_t port_host_order)
{
  unsigned i;
  uint8_t *z = (uint8_t *)sa;
  for (i = 0; i < sizeof *sa; i++) z[i] = 0;
  sa->len = (uint8_t)sizeof *sa;
  sa->family = AF_INET;
  sa->port[0] = (uint8_t)(port_host_order >> 8);
  sa->port[1] = (uint8_t)port_host_order;
  sa->addr[0] = (uint8_t)(ip_host_order >> 24);
  sa->addr[1] = (uint8_t)(ip_host_order >> 16);
  sa->addr[2] = (uint8_t)(ip_host_order >> 8);
  sa->addr[3] = (uint8_t)ip_host_order;
}
static inline void chs_sa_get(const struct chs_sockaddr_in *sa, uint32_t *ip_host_order, uint16_t *port_host_order)
{
  *port_host_order = (uint16_t)(((unsigned)sa->port[0] << 8) | sa->port[1]);
  *ip_host_order = ((uint32_t)sa->addr[0] << 24) | ((uint32_t)sa->addr[1] << 16) | ((uint32_t)sa->addr[2] << 8) | sa->addr[3];
}

#define CHS_SHM_DEFAULT  "/dev/shmem"
#define CHS_HOME_DEFAULT "/var/opt/hmi/data/rw/clusterhud"
#define CHS_FILE_MODE 0644
#define CHS_DIR_MODE  0755
static inline void chs_shared(const char *path, unsigned mode) { (void)path; (void)mode; }

#endif /* CHS_HOST */

/* ---- QNX Screen (libscreen.so.1), both builds: the picture-in-picture output on the head unit's second display
 * (src/backend/someip_pip/pip_out.c, docs/PIP_MODELS.md section 6; the host build only uses them against a test fake).
 * The functions are looked up with dlopen("libscreen.so.1") + dlsym (never linked); every name used is in the .dynsym of the
 * unit's libscreen.so.1, byte-identical in the mini-f54 environment and the car dump of 1703 (md5 835c24da...).
 * Programs cited, all under istep/: LMS = opt/sys/bin/LayerManagerService (its log strings quote the whole call, e.g.
 * "screen_set_window_property_iv(win, SCREEN_PROPERTY_ZORDER, &zorder)" at 0x12942c); EVA = opt/car/bin/EarlyVideoApp
 * (CDisplay, error strings "screen_set_window_property_iv(SCREEN_PROPERTY_FORMAT) failed" etc. on the branch of each call);
 * DT = opt/car/bin/display_test; SW = opt/mm/lib/dll/mmedia/screen_writer.so (QNX's mm-renderer writer). Public values:
 * QNX 6.5.0 SP1 / 6.6.0 "Screen property types", "Screen usage flag types", "Screen pixel format types", "Screen
 * transparency types". */
#define SCREEN_APPLICATION_CONTEXT      0  /* [F] DT 0x101eec: screen_create_context(&ctx, 0) for its own window; LMS 0x12b0e0
                                            * passes 1 = SCREEN_WINDOW_MANAGER_CONTEXT (header: application 0, window manager 1<<0) */
#define SCREEN_WINDOW_MANAGER_CONTEXT   1  /* [F] LMS 0x12b0e0 passes 1; NBT-AAD's car-verified PiP output opens its context with flag 1 because
                                            * the car's display manager restricts VISIBLE / ZORDER writes from application contexts */
#define SCREEN_PROPERTY_BUFFER_SIZE     5  /* [F] LMS 0x12550c, 0x1292b0 (named); EVA 0x1389ec (named error) */
#define SCREEN_PROPERTY_DISPLAY        11  /* [F] LMS 0x129394 "screen_set_window_property_pv( win, SCREEN_PROPERTY_DISPLAY,
                                            * (void **)&dpy )"; EVA 0x1386d0 (named error): the value is a pointer to the handle */
#define SCREEN_PROPERTY_GLOBAL_ALPHA   16  /* [F] LMS sets it on the windows it manages (named in its log strings); 0..255 */
#define SCREEN_PROPERTY_FORMAT         14  /* [F] EVA 0x138718 (named error), SW 0xbd74 (named error), DT 0x103120 */
#define SCREEN_PROPERTY_ID_STRING      20  /* [F] LMS 0x125264 (named), EVA 0x138740 (named error), DT 0x103148: (win, 20, len, str) */
#define SCREEN_PROPERTY_POINTER        34  /* [F] EVA 0x138b20 (named error), dev-videocapture 0x104f64 "Error: SCREEN_PROPERTY_POINTER" */
#define SCREEN_PROPERTY_POSITION       35  /* [F] LMS 0x125f04 (named), DT 0x103104 */
#define SCREEN_PROPERTY_RENDER_BUFFERS 37  /* [F] EVA 0x138a2c (named error), DT 0x102404 (the buffer it then posts) */
#define SCREEN_PROPERTY_SIZE           40  /* [F] LMS 0x12614c, 0x129474 (named); DT 0x101f2c on a display: its width, height */
#define SCREEN_PROPERTY_SOURCE_SIZE    42  /* [F] LMS reads and sets it on every window it manages (named in its log strings, with SOURCE_POSITION 41) */
#define SCREEN_PROPERTY_STRIDE         44  /* [F] EVA 0x138a70 (named error); LMS 0x124ab8 after POINTER */
#define SCREEN_PROPERTY_TRANSPARENCY   46  /* [F] SW 0xaf70, 0xaf94 (named error), dev-videocapture 0x105238 */
#define SCREEN_PROPERTY_USAGE          48  /* [F] EVA 0x1386f8 (named error), DT 0x1030b8 */
#define SCREEN_PROPERTY_VISIBLE        51  /* [F] LMS 0x127ddc, 0x129c24 (named) */
#define SCREEN_PROPERTY_ZORDER         54  /* [F] LMS 0x1263f0, 0x127b9c, 0x12942c (named) */
#define SCREEN_PROPERTY_DISPLAY_COUNT  59  /* [F] LMS 0x12adfc (named), EVA 0x138684 (named error), DT 0x101efc */
#define SCREEN_PROPERTY_DISPLAYS       60  /* [F] LMS 0x12ae30 (named), EVA 0x1386b8 (named error), DT 0x101f1c: fills an array
                                            * of DISPLAY_COUNT handles */
#define SCREEN_FORMAT_RGBA8888          8  /* [F] DT / LMS pass 8; the head unit's navigation video window is RGBA too (reference) */
#define SCREEN_FORMAT_RGBX8888          9  /* [F] SW 0xbd74 (FORMAT 9, named error); bin/screen's format-name table lists
                                            * BYTE..AYUV in the header's order, RGBX8888 9th; graphics-*.conf: display 2 takes
                                            * "rgba8888 rgbx8888 nv12". RGBA8888 = 8 is what DT/LMS pass. */
#define SCREEN_TRANSPARENCY_SOURCE      0  /* a new window's own value; the one the head unit's navigation video window keeps (reference) */
#define SCREEN_TRANSPARENCY_NONE        4  /* [F] SW 0xaf70 and dev-videocapture 0x105238 pass 4 (header: 4 = NONE, source
                                            * pixels replace the destination; 3 would be SOURCE_OVER blending) */
#define SCREEN_USAGE_READ          (1 << 1) /* [F] DT 0x1030b8: a window with usage 0xE = READ|WRITE|NATIVE; EVA logs
                                             * "SCREEN_USAGE_OVERLAY added on RSE" where it ORs 0x400 (OVERLAY, 1 << 10) */
#define SCREEN_USAGE_WRITE         (1 << 2) /* [F] as READ; DT 0x102c14: 0xC = WRITE|NATIVE on the pixmap it fills by CPU */
#define SCREEN_USAGE_NATIVE        (1 << 3) /* [F] as READ */

#endif
