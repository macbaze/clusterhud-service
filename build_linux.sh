#!/bin/bash
# Research build for EntryNav2 / Entry Evo (Linux 3.12, Ubuntu EGLIBC 2.15, ARMv7 hard-float): docs/ENTRYNAV2.md.
# Same freestanding rules as build.sh (docs/BUILD_RULES.md: no system headers, chs_port.h only), other target:
#   clang -target armv7-unknown-linux-gnueabihf -mfloat-abi=hard ... -DCHS_LINUX
# and the link is made against the unit's OWN libraries (a copy of its root file system, never in git) with -z defs, so every
# import must exist in the unit's glibc 2.15 or the build fails. Produces out/linux/:
#   libclusterhud-svc.so   the service (LD_PRELOAD=.../libclusterhud-svc.so /bin/cat, as on QNX)
#   libclusterhud.so       the client library
#   libchs-tool.so         tools/target/chs_tool.c (CHS_TOOL=caps LD_PRELOAD=... /bin/cat)
# Back ends: someip-ric by default; MOST=1 adds most-hudterm over the vMOST link (src/backend/most_hudterm/link_vmost.c). The
# picture-in-picture output is QNX Screen (PIP=1 fails).
#   ENTRY_ROOTFS=<copy of the unit's /> ./build_linux.sh
set -e
cd "$(dirname "$0")"
ROOT=${ENTRY_ROOTFS:-$HOME/.hmiemu-old/c05-work/entryevo/rootfs-3bb8}
[ -f "$ROOT/lib/libc-2.15.so" ] || { echo "build_linux.sh: no unit root file system at $ROOT (set ENTRY_ROOTFS)" >&2; exit 1; }
LLD=${LLD:-$(command -v ld.lld || ls $HOME/.rustup/toolchains/*/lib/rustlib/*/bin/gcc-ld/ld.lld 2>/dev/null | head -1)}
OBJDUMP=${OBJDUMP:-$(command -v llvm-objdump || xcrun --find llvm-objdump)}
O=out/linux
B=out/linux-obj
rm -rf "$B"; mkdir -p "$O" "$B"
CF=(-target armv7-unknown-linux-gnueabihf -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=hard -ffreestanding -fPIC -Os
    -mno-unaligned-access -fno-exceptions -fno-rtti -nostdlib -fvisibility=default -Wall -Wextra -Werror
    -DCHS_LINUX -Iinclude -Isrc/proto -Isrc/backend -Isrc/svc)
LD=("$LLD" -shared -z defs --hash-style=both -z noexecstack
    -L"$ROOT/lib" -L"$ROOT/usr/lib" -l:libc.so.6 -l:libdl.so.2 -l:librt.so.1)
objs=()
compile() { # tag defs... -- dirs/files...
  local tag=$1; shift; local defs=(); while [ "$1" != "--" ]; do defs+=("$1"); shift; done; shift
  objs=(); local f o
  for f in $(for d in "$@"; do if [ -d "$d" ]; then ls "$d"/*.c 2>/dev/null; else echo "$d"; fi; done); do
    case "$f" in */main_host.c|*/link_dsi.c|*/link_udp.c) continue ;; esac
    o=$B/$tag/${f%.c}.o; mkdir -p "$(dirname "$o")"
    clang "${CF[@]}" -std=gnu99 "${defs[@]}" -c "$f" -o "$o"; objs+=("$o")
  done
}
imports() { "$OBJDUMP" -T "$1" | awk '/\*UND\*/ {print $NF}' | sort -u | tr '\n' ' '; echo; }

compile client -- src/client src/maneuver src/port
"${LD[@]}" -soname libclusterhud.so -o "$O/libclusterhud.so" "${objs[@]}"
echo "libclusterhud.so imports: $(imports "$O/libclusterhud.so")"

DEFS=(-DCHS_WITH_RIC); DIRS=(src/backend/someip_ric)
[ "${MOST:-0}" = 1 ] && { DEFS+=(-DCHS_WITH_MOST); DIRS+=(src/backend/most_hudterm); }
[ "${PIP:-0}" = 1 ] && { DEFS+=(-DCHS_WITH_PIP); DIRS+=(src/backend/someip_pip); }
compile svc "${DEFS[@]}" -- src/backend/backends_target.c src/svc src/profile src/maneuver src/render src/port "${DIRS[@]}"
"${LD[@]}" -soname libclusterhud-svc.so -o "$O/libclusterhud-svc.so" "${objs[@]}"
echo "libclusterhud-svc.so imports: $(imports "$O/libclusterhud-svc.so")"

compile tool -- tools/target/chs_tool.c src/client src/maneuver src/port
"${LD[@]}" -soname libchs-tool.so -o "$O/libchs-tool.so" "${objs[@]}"
echo "libchs-tool.so imports: $(imports "$O/libchs-tool.so")"
ls -l "$O"
