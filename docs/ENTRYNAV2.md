# clusterhud on EntryNav2 / Entry Evo

Status (2026-12-09): **the service side is done** — `TARGET=entrynav2 ./build.sh`, vMOST link, SOME/IP port candidates, BMW
navigation watch over D-Bus, shared files for several users; host tests and two QEMU runs on the unit's own image. Not done: the
CarPlay client (a preload into Cinemo's CARPLAY), an app's installer, any car session. Sections 3, 5 and 6 say what was built.

Can the clusterhud service run on BMW/MINI **EntryNav2** head units (called *Entry Evo* / *EntryEVO* inside their software, PSdZ
ECU HU-ENTRYEVO, SWFL 3bb8–3bcf), and how? Asked by nbtevo-carplay-advanced issues #43 (2021 MINI Clubman F54, factory HUD,
wireless CarPlay) and #19 (BMW G20, factory HUD).

**Verdict: feasible, with a contained port.** The service core, the client library and the MOST back end build for the unit
from the same sources (freestanding, `chs_port.h` only) and link against the unit's own glibc with every import resolved. In
QEMU, on the unit's own root file system, a client running as the CARPLAY user starts the service, which serves sessions, attaches
to the unit's MOST daemon over its own client library, and sends HUDTerminal calls that reach the IPU link. What is left is
mostly outside the service: the CarPlay client (a preload into Cinemo's CARPLAY instead of mm-ipod), the install, and car
sessions on a MOST car (F54) and an Ethernet car (G20/G21). The cluster and HUD units themselves are the ones NBT Evo cars have,
so clusterhud's family profiles and car findings carry over unchanged.

Everything here is from the 002_079_004 firmware (3bb8, 3bbc, 3bbf), the QEMU runs below, and two public third-party projects
that run on real EntryNav2 cars (see "Prior art"). Nothing was tried on a car.

## Sources

| What | Where |
|---|---|
| Firmware review of Entry Evo 002_079 (units, MOST stack, EB navigation's cluster path, Cinemo CarPlay) | side-session notes `local_2a9d550b…/entryevo-review.md`, `local_9979b101…/entryevo-plan.md` (2026-11-30) |
| Extracted root file system of 3bb8 002_079_004 (436 MB, modes in `.manifest`), 3bbc navigation, 3bbf HMI | `~/.hmiemu-old/c05-work/entryevo/` (outside any repo) |
| QEMU set-up of 2026-11-30 (Debian armmp 6.1 kernel, the car's busybox initrd, ext2 root image, `imcrelay` IPU stand-in, `fado.py`) | `~/.hmiemu-old/c05-work/entryevo/emu/` |
| The EntryNav2 target of `build.sh` and its proof | `build.sh` (target `entrynav2`), `src/backend/most_hudterm/link_vmost.c`, `tools/linux/qemu/`, `docs/entrynav2/qemu-proof-2026-12-09.txt` |
| nivanikov/EntryNav2-CarPlay-Cluster (G21 + DKOMBI2, CarPlay arrows in the cluster, working, persistent) | github.com/nivanikov/EntryNav2-CarPlay-Cluster — PolyForm Noncommercial |
| Jiraiya43/EntryNav2-Android-Auto (Android Auto on EntryNav2; cluster/HUD over SOME/IP on G20, over vMOST on F-series) | github.com/Jiraiya43/EntryNav2-Android-Auto — PolyForm Noncommercial |

Both third-party projects are **PolyForm Noncommercial**: read for facts about the unit, never copied. clusterhud is MIT; any code
for EntryNav2 is written from our own disassembly and these facts only.

## 1. The unit

| | NBT Evo (today) | EntryNav2 / Entry Evo |
|---|---|---|
| SoC | Renesas/NVIDIA, QNX nodes | TI DRA7xx "Jacinto 6": Cortex-A15 (Linux) + IPU1 Cortex-M4 running TI SYS/BIOS with the MOST and CAN stacks |
| OS | QNX 6.5 | Linux 3.12.25 (`FR21.0`, Yocto "aeevo", "Alpine EntryEvo Sample Distro 1.5.1", `/etc/issue`) |
| libc / ABI | `libc.so.3`, ARMv7 soft-float | **Ubuntu EGLIBC 2.15** (`lib/libc-2.15.so`), **ARMv7 hard-float** (`/lib/ld-linux-armhf.so.3`; build path `cortexa15hf-vfp-neon-aeevo-linux-gnueabi`). `dlopen` is in `libdl.so.2`, `clock_gettime` in `librt.so.1` (glibc < 2.17) |
| Shell tools | ksh | `/bin/sh` → bash, BusyBox 1.21.1 (`/bin/cat` → `busybox.nosuid`, dynamically linked: preload works) |
| Process model | QNX resource managers, `/dev/shmem` | systemd (~85 units in `etc/systemd/system`), D-Bus, DLT, CommonAPI 3 (D-Bus and SOME/IP bindings). Services run under their own users: `CARPLAY.service` as `carplay` (uid 1081, gid 1108), `KillMode=none`, `WatchdogSec=75`; `HmiMain3D` as root (Wayland compositor `winston` + GENIVI IVI LayerManager) |
| MOST | DSI `libsys_dsi_colibry` → MOST service | **vMOST 1.6**: `vmostd` (root) ↔ `ipcvmost` ↔ IPU over wsw IPC; clients use `libvmostclient.so.1` (plain C) or `libvmostcpp` (generated proxies) over `/var/run/vmost_sockstream` (mode `srwxrwxrwx`, seen in QEMU) |
| Shared memory dir | `/dev/shmem` | `/dev/shm` (tmpfs, `rw,nosuid,nodev`; seen in QEMU) |

**File systems** (`etc/fstab`, `usr/local/bin/PerspartitionMount.sh`, `aufs_mount.sh`):

| Mount | Device | Persistent | Writable | Exec | Notes |
|---|---|---|---|---|---|
| `/` | `mmcblk0p3` ext4 | yes | **ro** | yes | remount rw is possible as root (Jiraiya's installer does it for `/opt/aa` and an HMI plugin) |
| `/var/local` | `mmcblk0p2` | yes | rw | **noexec**, nosuid, nodev | settings and logs; a `.so` cannot be preloaded from here |
| `/opt/app/cisu` | `mmcblk0p6` | yes | rw (`775 root:swupdate`) | yes | the only persistent rw + exec place; `carplay` is **not** in group `swupdate` |
| `/opt/app/usr` | AUFS | — | — | — | `aufs_mount.sh` puts `/opt/app/cisu/HeadUnitInstaller/install/UpdateLayer1` (or 2) over `/opt/app/usr` when `layerN.filestore` exists; CARPLAY and Cinemo live under `/opt/app/usr` |
| `/run`, `/var/volatile`, `/dev/shm` | tmpfs | no | rw | — | |

**How third-party code can start** (all three are used on real cars by the projects above):

1. **Preload into CARPLAY through the update layer** (nivanikov, G21, survives reboots): a shell script in `UpdateLayer1/MediaPlayer/bin/CARPLAY`
   shadows the binary, sets `LD_PRELOAD` to a library on `/opt/app/cisu` and `exec`s the real binary (same pid, systemd's watchdog
   unaffected). Rollback = remove the layer marker. Only a script sits in the AUFS layer.
2. **Remount `/` rw and install** files plus an RHMI plugin under `/opt/hmi/data/ro/Plugins/<name>` (`.manifest`, `<autoStart>yes`,
   Etch plugin connector): HmiMain3D loads it at start and the plugin starts the helper processes (Jiraiya).
3. For tests only: a transient systemd drop-in under `/run` (gone at reboot).

Access: root SSH over ENET (`sshd@.service`, socket-activated). The root password is not public; both projects tell the user to get
the unlock elsewhere. This decides who can install anything (same as NBT Evo's `nbtevo` unlock today).

## 2. Cluster and HUD transport

Two kinds of car, as on NBT Evo:

**F-series / MINI F5x (MOST cluster, HUD as HUDTerminal 82/00):** the same KOMBI and HUD units as with NBT Evo, so clusterhud's
`mini-f5x-hud`, `bmw-6wa`, `bmw-6wb`, `mini-digital` profiles apply. On the head unit the writer is **EB navigation**, not the HMI:
`EBNavigation.service` → `NavStartup` → `libVMostAdapter.so` (3bbc), class `RIC2Most`, which turns the navigation's
`RICServiceGuidance` model into FBlock 0x82 calls through a `CPxyHUD_Terminal` proxy and a `MostHighPacketizer` (bundles of at
most 1000 bytes, flushed as function **0x300**; a single function over 400 bytes is refused, "would not be rendered by the Rueko
Kombi"). HmiMain3D has no `CPxyHUD_Terminal`.

**What takes the place of DSI:** `libvmostclient.so.1` (vMOST 1.6, C API), read in 3bb8's `libvmostclient.so.1.6.0`:

| Function | What it does (address) |
|---|---|
| `vmostConnect(cb, user, flag)` | 0x4b78: stores `cb` in `mostMsgReceivedClientCb`, `user` in `gUserData`, connects to vmostd; `flag` 0 = no GLib thread (the caller runs `vmostProcessMessages`); returns 27 when already connected; retries forever when the socket is missing |
| callback | `cb(msg, user)` from `vmostProcessMessages` (call site 0x2480), on the polling thread. *Correction to the 2026-11-30 note: it is a plain function, not a table (the table is `vmostRegisterToEvents`).* |
| `vmostFblockShadowRegister(fb, inst)` | register as a proxy of an FBlock: copies of what it sends arrive |
| `vmostMostMsgSend(msg)` | 24-byte message: `+0 u16 target, +2 fblock, +3 inst, +4 u16 function, +8 u32 OpType, +12 u16 length, +16 data*, +20 u32 transmission` (0 normal, **2 = into vmostd's packetizer**) |
| `vmostMostPacketizerFlush(dev, fb, inst, fkt, op)` | closes a bundle; EB navigation flushes `(dev, 0x82, inst, 0x300, 0)` |
| `connected` (data) | 1 while connected (the library does not guard a second disconnect: it aborts; Jiraiya saw this in car logs) |

What vmostd sends to the IPU for a client message (IMC frame type 2, seen in QEMU): `[payload][dev u16][fb][inst][fkt u16][op][tx]`;
a packetizer flush is IMC type 8 `[dev][fb][inst][0300][op]`; shadow registration type 7 `[fb][inst]`, removal type 6.

**G-series (Ethernet DKOMBI2):** SOME/IP service **0xB006** over TCP, instance handle 0xC8 of the factory navigation's guidance
session — the same as clusterhud's `someip-ric` back end on G30. Seen on cars by the third-party projects: G20 at
160.48.199.96:**30502**, an F44 at **32502** (so the port must come from the cluster's SOME/IP-SD offers on UDP 30490, not a
constant); G21 + DKOMBI2 draws CarPlay arrows from a process started inside `CARPLAY.service` (user `carplay`), so that user can
reach the cluster. Who sends the factory guidance there is not pinned down (the RIC service and `libSomeIPGen-apn.so` carry all
RIC types; not needed for the port).

**BMW navigation state** (for factory detection): D-Bus session bus, `com.bmw.navigation.guiding.Guiding.MainInstance`,
`/com/bmw/navigation/guiding/Guiding/MainInstance`, `getGuidanceActiveAttribute`; `stopGuiding` is what iDrive's MOST
StopGuidance becomes (libVMostAdapter `MostAdapterGuiding::onRG_StopGuidance_startResultAck`). From Jiraiya's `evo_bmw_guidance`
notes, not checked here.

**Factory detection: not from MOST copies.** Checked in QEMU: while our service held the 82/00 shadow, the unit's own
`vmostctl` (another local client) sent 0x210, 0xC04 and 0x204 calls on 82/00; vmostd passed them to the IPU and gave our shadow
no copy (`docs/entrynav2/qemu-run-2026-12-09-service.txt`). So EB navigation's drawing is not visible to us on the head unit
itself (whether the bus or the IPU echoes calls back is a car question). The service asks EB navigation instead:
`com.bmw.navigation.guiding.Guiding.getGuidanceActiveAttribute` on the session bus (`src/svc/navwatch.c`, below); its answer is the
factory flag both back ends take.

## 3. clusterhud's portability layer: what changes

Done in this branch (host tests and the QNX build unchanged):

| Piece | QNX today | EntryNav2 | Size | State |
|---|---|---|---|---|
| Build target | `build.sh`: `armv7-none-eabi`, soft-float, link against an empty `libc.so.3` stand-in, import list checked by name | `TARGET=entrynav2 ./build.sh` (the same `build.sh`, its `entrynav2` table; `build_entrynav2.sh` until 0.5.17): `armv7-unknown-linux-gnueabihf`, hard-float, `-DCHS_LINUX`, into `plugin/entrynav2/` (service, client, draw library, `libchs-tool.so`, `clusterhud.version`). With a copy of the unit's root file system the link is made **against the unit's own** `libc.so.6` / `libdl.so.2` / `librt.so.1` with `-z defs`; without one, against stand-ins and a verified import list | 110 lines | done |
| Port header `chs_port.h` | QNX constants, `__get_errno_ptr`, BSD `sockaddr_in` with length byte, sockets in `libsocket.so.3` | `#elif defined(CHS_LINUX)` section: glibc ARM numbers (`O_NONBLOCK` 0x800, `MSG_DONTWAIT` 0x40, `CLOCK_MONOTONIC` 1, `O_CREAT` 0x40 …), `__errno_location`, Linux `sockaddr_in`, sockets looked up in `libc.so.6`; new `CHS_SHM_DEFAULT` / `CHS_HOME_DEFAULT` for every build (replacing 8 literals) | +130 lines | done; marks [L] link-checked, [Q] exercised in QEMU, [A] header values not yet exercised |
| Start (`spawn.c`) | `spawnle(P_NOWAITO, "/bin/ksh", …)` | fork twice + `setsid` + `execle("/bin/sh", "-c", "… LD_PRELOAD=<home>/libclusterhud-svc.so exec /bin/cat")`; forwards `LD_LIBRARY_PATH` | +55 lines | done, proven in QEMU |
| Service entry (`main_preload.c`, was `main_qnx.c`) | constructor of a preload into `/bin/cat` | the same file | 0 | proven |
| MOST link | `link_dsi.c` (C++ ABI of `libsys_dsi_colibry`, DSI thread, ring) | `link_vmost.c` + `vmost.h`: `dlopen("libvmostclient.so.1")`, connect without a GLib thread, shadows 82/00, 82/02, 52/00, 02/00, own address from `vmostOwnAddrGet` (0x0100 in QEMU), send tx 0 / tx 2 + flush 0x300, callback into a ring on the service thread, registry ask (02/00 A01), connection lost → detached, new connection every 5 s (never a second `vmostDisconnect`), `CHS_VMOST_TRACE` | 310 lines | done; host tests `tests/vmost` (stand-in library), QEMU up to the IPU link |
| SOME/IP (`someip-ric`) | `libsocket.so.3` via dlsym | the same code; sockets from `libc.so.6`. New for every build: port candidates 30502, then 32502 (switch `ric_ports`, `CHS_RIC_ADDR a.b.c.d:p[,p…]`), the first port a connection stood on is kept — its own commit, for `main` too | +60 lines | done; `tests/ric` |
| Picture-in-picture output (`pip_out.c`) | QNX Screen window on display 2 | would be Wayland/IVI LayerManager (`LayerManagerControl`, `winston`); entry clusters' video sink unknown | — | **not ported** (`PIP=1` fails); not needed for guidance |
| Home and data | `/var/opt/hmi/data/rw/clusterhud` | `CHS_HOME_DEFAULT` `/opt/app/cisu/clusterhud`; everything the service and client create is mode 0666 / 0777 on EntryNav2 (`CHS_FILE_MODE`, `CHS_DIR_MODE`, `chs_shared()` after the umask), so a service started by root (an HMI plugin) and one started by `carplay` rewrite each other's files; QNX unchanged | +20 lines | done; QEMU: carplay → root → carplay |
| BMW navigation watch | the HMI plugin's `SEEN` (0.4.0) | `src/svc/navwatch.c`: `libdbus-1.so.3` by dlopen, private connection to `unix:path=/tmp/session_bus_socket`, `getGuidanceActiveAttribute` every 1 s without blocking, answer → `$CHS_SHM_DIR/clusterhud-ric-factory` ("route" / "0"); someip-ric already reads that file, most-hudterm now too (factory sign 4, every build). Switch `navwatch_off` | 280 lines | done; `tests/navwatch` (stand-in libdbus), `tests/most` t_nav_flag; QEMU: on the unit's session bus as `carplay` (no EB navigation running there) |
| Installer stop | pid file in `/dev/shmem`, check `/bin/cat`, SIGTERM | the same in `/dev/shm`; proven | 0 | proven |

Import list of the EntryNav2 service (all resolved in the unit's glibc 2.15): `__errno_location _exit chmod clock_gettime close
dlopen dlsym fcntl free getenv getpid kill lseek malloc memcmp memcpy memmove memset mkdir open read rename signal snprintf strcmp
unlink usleep vsnprintf write`; libvmostclient and libdbus are loaded with dlopen. The client adds `calloc chmod execle fork setsid waitpid`.

## 4. The client side: where directions come from

- **CarPlay is Cinemo's**, not Apple's mm-ipod: `/opt/app/usr/MediaPlayer/bin/CARPLAY` (`CARPLAY.service`, user `carplay`), Cinemo
  NME SDK, AirPlay 280.x, wired and wireless. nbtevo's `rghook` (iAP2 byte rewriting inside mm-ipod) does not apply.
- **Cinemo already implements iAP2 route guidance** (`libNmeVfs.so`: `IAPDevice::StartRouteGuidanceUpdates`, `IAPRouteGuidance::Update`
  / `ManeuverUpdate`; SDK `ICinemoIAP_StartRouteGuidanceUpdates` → vtable +0x10c, callback interface `ICinemoIAPRouteGuidance`,
  identification meta `CINEMO_METANAME_IAP_RGD_*`), but CARPLAY never declares the RGD component nor starts the updates. A preload
  into CARPLAY that adds the component and subscribes gets the phone's maneuvers, wired and wireless. nivanikov's shim does exactly
  this on a G21 (and parses the 0x52xx messages itself, lanes included); its maneuvers already reach the cluster. 002_079's Cinemo
  names have no lane guidance or exit info.
- The clusterhud client (`src/client`, `src/maneuver` `chs_from_iap2`, optionally `src/draw` for MOST units) is compiled into that
  preload; it starts the service itself, as on NBT Evo. Proven in QEMU with the same user and environment as CARPLAY.
- **CarPlay map in the cluster:** no alternate display stream in 002_079 (no `altScreen` / `viewAreas`); 002_156 / 002_176 not
  checked.
- **Android Auto** is not in the firmware. Jiraiya's project brings it and writes to the cluster itself (SOME/IP and vMOST). Under
  clusterhud's one-writer rule it would have to become a client (its licence and choice); until then the two must not run together
  on one car, or clusterhud's `standalone` switch is set.

## 5. QEMU proof (2026-12-09)

Set-up: the unit's own root image (3bb8 002_079_004) on QEMU `virt`, Cortex-A15, Debian armmp 6.1 kernel, the car's systemd;
`imcrelay` stands in for `ipcvmost` and relays the IMC sockets to `fado.py` on the host (both from 2026-11-30). The root image is not
changed (`snapshot=on`): a second initrd archive copies the libraries and two one-shot units in before `switch_root`.
`tools/linux/qemu/run_proof.sh` repeats it; the log is in `docs/entrynav2/qemu-proof-2026-12-09.txt`.

Proven:

1. The `entrynav2` target of `build.sh` (`build_entrynav2.sh`, before it `build_linux.sh`, at the time): client, service (with `most-hudterm` over vMOST and `someip-ric`) and the test tool link against the unit's
   glibc 2.15 with every symbol resolved.
2. A client (`tools/target/chs_tool.c`, `CHS_TOOL=caps`, preloaded into `/bin/cat`) running **as `carplay` with CARPLAY's
   `LD_LIBRARY_PATH` and `KillMode=none`** found no service and **started it**: process `cat`, uid/gid 1081/1108, parent 1
   (detached), `libclusterhud-svc.so` mapped, **UDP 127.0.0.1:42890** bound, pid file and state file in `/dev/shm`.
3. HELLO answered, session made, `chs_caps` returned (MOST family `generic-most`, guessed, cluster and HUD installed and allowed,
   not available: no cluster in QEMU); a second client reused the running service.
4. The service attached to **vmostd as user `carplay`** through `libvmostclient.so.1`: "vMOST link up", "MOST client registered".
   At the IPU side (`fado.log`): shadow registrations 82/00, 82/02, 52/00 (IMC type 7) and the registry question to 0x0100
   02/00 A01 `[82 00]`.
5. With `CHS_MOST_HOSTS=101`, the back end's ImageGetSize (C04) probes to device 0x101 went out plain and **through vmostd's packetizer
   with flushes as 0x300** (IMC types 2 with tx 2, and 8), then fell back from type 4 to 1 to 0 when nothing answered, as on QNX.
6. SIGTERM (the installer's stop) cleared and ended the service; the pid file was removed; vmostd dropped the shadows (IMC type 6).

Not proven (needs a car or more emulation): any answer of a real cluster through vmostd (registry format, ResultAck routing to a
shadow client, latency), whether the IPU accepts a second client's 0x82 calls while EB navigation also has it, the packetizer's
limits through vmostd, SOME/IP to a real DKOMBI2, CARPLAY with a preload (Cinemo is not started in this image), the update-layer
start.

Second run, after the service was finished (`docs/entrynav2/qemu-run-2026-12-09-service.txt`; `/opt/app/cisu` on a tmpfs as the
car's own rw partition, its `prefs/ state/ users/` made 0777 as an installer will):

7. The service as `carplay`, then as root (an HMI plugin's), then as `carplay` again: each rewrote the others' files in `/dev/shm`
   and `state/` (all 0666), no "cannot write".
8. `vmostOwnAddrGet` gave the node address 0x0100; the link reported "vMOST link up, device 0100".
9. The D-Bus watcher connected **as `carplay`** to the unit's own session bus (`unix:path=/tmp/session_bus_socket`) and registered;
   EB navigation does not run in this image, so the answer stayed "not known" and no flag was written (as designed: nothing is
   claimed for BMW without an answer).
10. Another local vMOST client (`vmostctl --inject`) sending on 82/00 reached the IPU, and our 82/00 shadow got **no copy** of it
   (trace `CHS_VMOST_TRACE`): the factory sign comes from D-Bus, not from MOST copies.

## 6. Port plan

Effort is agent days; car sessions are separate.

| # | Step | Effort | State |
|---|---|---|---|
| 1 | Linux target: `TARGET=entrynav2 ./build.sh`, the unit's libraries as link check (verified import list without them), `main_preload.c` | 1 | **done** |
| 2 | Home and data: `/opt/app/cisu/clusterhud`, files and folders shared between the users that may start the service | 0.5 | **done** |
| 3 | vMOST link to product quality: host tests with a stand-in library, registry, own address, lost vmostd, trace | 2–3 | **done** (car checks in 7) |
| 4 | SOME/IP: port candidates 30502 / 32502 (every build); BMW navigation's guidance state over D-Bus as the factory flag (both back ends) | 1–2 | **done**; reading the SD offers themselves left out (needs `CAP_NET_RAW`) |
| 5 | CarPlay client: a preload for CARPLAY written from our own disassembly of Cinemo (interpose `CinemoCreateIAP` / the metapool to add the RGD component, `ICinemoIAP_StartRouteGuidanceUpdates`, the `CinemoIAPRouteGuidanceUpdate` / `ManeuverUpdate` structs), feeding `chs_guidance` and, for MOST units, a drawing from `src/draw`; a boot-crash counter so a bad version can never loop CARPLAY | 4–6 | open (left out on purpose) |
| 6 | An app's installer for EntryNav2 (below): files on `/opt/app/cisu`, CARPLAY wrapper in `UpdateLayer1`, rollback; version rule of ARCHITECTURE "Installing the service" | 2 | open, with 5 |
| 7 | Car session A (MOST, e.g. #43's F54): vmostd answers, type 4/1/0 on this path, HUD fields of the F54 profile, EB navigation's D-Bus state while it guides | car | open |
| 8 | Car session B (Ethernet, e.g. #19's G20 or a G21): which port stands, guidance session, factory take-over | car | open |
| 9 | Optional: settings menu as an RHMI plugin in `/opt/hmi/data/ro/Plugins` (proven loadable by Jiraiya's EntryAad; needs `/` remounted at install) | 3–5 | open |
| — | Not planned: picture-in-picture (QNX Screen → Wayland/IVI LayerManager; no known video sink on entry clusters), CarPlay cluster map (not in 002_079) | — | — |

### Installing the service on EntryNav2 (for an app's installer)

ARCHITECTURE "Installing the service" holds, with these places and modes (the service runs as the user of whichever app starts it):

- `$CLUSTERHUD_HOME` = `/opt/app/cisu/clusterhud` (persistent, exec; `/var/local` is noexec): `libclusterhud-svc.so`, `version`
  from `plugin/entrynav2/`, root-owned, readable by all.
- `prefs/`, `state/`, `users/` mode **0777** (`chmod` after `mkdir`): a service started by `carplay` must write there.
- The client in an app process needs `LD_LIBRARY_PATH` to include `/usr/local/lib` (CARPLAY's has it) for the vMOST library; the
  spawn passes the app's own on. `CLUSTERHUD_HOME` only when it is not the default.
- Stop: pid in `/dev/shm/clusterhud-pid`, check the process is `cat`, SIGTERM (proven in QEMU).

**Optional: the service under systemd, as root** (`plugin/entrynav2/clusterhud.service`, from `tools/linux/clusterhud.service`).
The default stays as above: the first app that needs the service starts it under its own user, and nothing of the read-only system
changes. An installer that already remounts `/` (as Jiraiya's does for its own files) may add the unit instead:

| | App-started (default) | `clusterhud.service` (optional) |
|---|---|---|
| User | the app's (`carplay` for CarPlay, root for an HMI plugin) | root |
| Start | at the first `chs_open()` | with the boot phase that starts CarPlay (`navigation.target`, started by `navigation.path` when the boot manager writes `/tmp/bootwart/bootwart_multimedia_start_navigation`), **before `CARPLAY.service`**, after the CISU partition (`aufs_mount.service`), vmostd and the session bus |
| Idle | ends after 60 s without sessions | never (`CHS_KEEP=1`) |
| Crash | the next app call starts it again | systemd starts it again after 5 s (`Restart=always`) |
| Install | files on `/opt/app/cisu` only | also `/etc/systemd/system/clusterhud.service` and links in `navigation.target.wants/` and `unfocussed.target.wants/` (`/` remounted rw, then ro) |
| Firmware update | untouched (CISU partition) | the unit in `/etc` may be lost: the service falls back to app-started |
| Extra rights | — | `CAP_NET_RAW` (reading the cluster's SOME/IP-SD offers: not used yet) |

With the unit present, the service under systemd holds the UDP port, so an app's `chs_open()` finds it and starts nothing; if an
app-started one was there first, the unit's copy fails to bind and is retried every 5 s until the other one ends.
Checked in QEMU (`tools/linux/qemu/run_proof.sh` with `PROOF=unit`, `docs/entrynav2/qemu-run-2026-12-09-unit.txt`): systemd
orders `CARPLAY.service` after `clusterhud.service`; with the CarPlay boot phase triggered both start jobs wait for
`focussed.target`, clusterhud's first (QEMU never reaches that target: the HMI has no GPU there, so the unit was then started
without its ordering); as root on port 42890, a `carplay` client used it and started nothing, still up after 70 s with no session,
`kill -9` → started again by systemd, `systemctl stop` → SIGTERM, a clean end, not started again.
`ConditionPathExists` on the library: after an uninstall that left the unit behind, systemd starts nothing. To uninstall, remove
the link and the unit first, then `systemctl stop clusterhud.service`, then the files. Replacing the service: SIGTERM as above;
systemd then starts the new file.

## 7. Open questions that need a car

1. **Access:** which Entry Evo software do #43's F54 and #19's G20 run (002_079 here; 002_156 / 002_176 not extracted)? Root SSH
   available to the testers?
2. Does vmostd deliver the cluster's answers (ResultAck / ErrorAck of 82/00, registry status) to a second client that registered
   a shadow, and does the IPU route our 0x82 calls while EB navigation's proxy is attached?
3. Does EB navigation's `getGuidanceActiveAttribute` follow its HUD guidance (true while it draws, false when CarPlay took the
   turns)? Do copies of its 82/00 calls come back from the bus at all (not on the head unit itself: QEMU)?
4. The packetizer through vmostd: one flush per picture, 1000-byte bundles, the 400-byte single-function limit, C05 bitmaps.
5. Which transmission the F54 HUD needs on this path (on NBT Evo it refused type 4 and drew with type 1, 2026-12-09).
6. G-series: which port candidate stands per car (30502 / 32502 / another: switch `ric_ports`), the factory session handle.
7. CARPLAY with our preload: Cinemo's vtable and struct offsets in the car's CARPLAY version (Jiraiya cites CARPLAY software
   202111011321, newer than 002_079's), wired and wireless, stability over 75 s watchdog cycles.
8. The update-layer start on a MINI (nivanikov proved it on a G21): is `UpdateLayer1` free, and does a BMW update remove it?
9. Coexistence with EntryNav2-Android-Auto on the same car.
