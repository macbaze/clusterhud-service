#!/bin/bash
# Target build for EntryNav2 / Entry Evo head units (Linux 3.12, Ubuntu EGLIBC 2.15, ARMv7 hard-float): docs/ENTRYNAV2.md.
# Also run as `TARGET=entrynav2 ./build.sh`. Produces plugin/entrynav2/:
#   libclusterhud-svc.so   the service (LD_PRELOAD=<home>/libclusterhud-svc.so /bin/cat, as on QNX)
#   libclusterhud.so       the client library
#   libclusterhud-draw.a   the drawing helpers (src/draw), linked by apps that want them
#   libchs-tool.so         tools/target/chs_tool.c (CHS_TOOL=caps LD_PRELOAD=... /bin/cat)
#   clusterhud.version     as build.sh
#   clusterhud.service     the optional systemd unit (root, restart, CHS_KEEP)
# Same rules as build.sh (docs/BUILD_RULES.md: freestanding, chs_port.h only, no division by a variable), other target:
#   clang -target armv7-unknown-linux-gnueabihf -mfloat-abi=hard ... -DCHS_LINUX
# The link: with a copy of the unit's root file system (ENTRY_ROOTFS, default the 3bb8 002_079_004 extraction; never in git) it is
# made against the unit's OWN libc.so.6 / libdl.so.2 / librt.so.1 with -z defs, so a name the unit does not export fails the build.
# Without one, against empty soname stand-ins, and every import is checked against VERIFIED_IMPORTS (names read in those three
# libraries of 3bb8 002_079_004, 2026-12-09).
# Back ends: most-hudterm over vMOST (link_vmost.c) and someip-ric; MOST=0 / RIC=0 leave one out. The picture-in-picture output is
# QNX Screen and is not built here.
set -e
cd "$(dirname "$0")"
die() { echo "build_entrynav2.sh: $*" >&2; exit 1; }
ROOT=${ENTRY_ROOTFS:-$HOME/.hmiemu-old/c05-work/entryevo/rootfs-3bb8}
LLD=${LLD:-$(command -v ld.lld || ls $HOME/.rustup/toolchains/*/lib/rustlib/*/bin/gcc-ld/ld.lld 2>/dev/null | head -1)}
[ -n "$LLD" ] && [ -x "$LLD" ] || die "ld.lld not found (set LLD=)"
OBJDUMP=${OBJDUMP:-$(command -v llvm-objdump || xcrun --find llvm-objdump 2>/dev/null)}
[ -n "$OBJDUMP" ] || die "llvm-objdump not found (set OBJDUMP=)"
AR=${AR:-$(command -v llvm-ar || command -v ar)}
OUT=plugin/entrynav2
B=out/entrynav2
rm -rf "$B"; mkdir -p "$OUT" "$B/stubs"
CF=(-target armv7-unknown-linux-gnueabihf -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=hard -ffreestanding -fPIC -Os
    -mno-unaligned-access -fno-exceptions -fno-rtti -nostdlib -Wall -Wextra -Werror
    -DCHS_LINUX -Iinclude -Isrc/proto -Isrc/backend -Isrc/svc)

VERIFIED_IMPORTS=" __errno_location _exit calloc chmod clock_gettime close dlopen dlsym execle fcntl fork free getenv getpid kill
 lseek malloc memcmp memcpy memmove memset mkdir open read rename setsid signal snprintf strcmp strlen unlink usleep vsnprintf
 waitpid write "
if [ -f "$ROOT/lib/libc-2.15.so" ]; then
  echo "build_entrynav2.sh: linking against the unit's libraries in $ROOT"
  LIBS=(-z defs -L"$ROOT/lib" -l:libc.so.6 -l:libdl.so.2 -l:librt.so.1)
  STRICT=1
else
  echo "build_entrynav2.sh: no copy of the unit's root file system ($ROOT): soname stand-ins, imports checked by name"
  echo > "$B/stubs/empty.c"
  clang "${CF[@]}" -Wno-everything -x c -c "$B/stubs/empty.c" -o "$B/stubs/empty.o"
  for so in libc.so.6 libdl.so.2 librt.so.1; do "$LLD" -shared -soname $so -o "$B/stubs/$so" "$B/stubs/empty.o"; done
  LIBS=(--allow-shlib-undefined -L"$B/stubs" -l:libc.so.6 -l:libdl.so.2 -l:librt.so.1)
  STRICT=0
fi
LD=("$LLD" -shared --hash-style=both -z noexecstack)

objs=()
compile() { # tag defs... -- dirs/files...
  local tag=$1; shift; local defs=(); while [ "$1" != "--" ]; do defs+=("$1"); shift; done; shift
  objs=(); local f o
  for f in $(for d in "$@"; do if [ -d "$d" ]; then ls "$d"/*.c "$d"/*.cpp 2>/dev/null; else echo "$d"; fi; done); do
    case "$f" in */main_host.c|*/link_dsi.c|*/link_udp.c) continue ;; esac
    o=$B/$tag/${f%.*}.o; mkdir -p "$(dirname "$o")"
    case "$f" in
      *.c)   clang "${CF[@]}" -std=gnu99 "${defs[@]}" -c "$f" -o "$o" ;;
      *.cpp) clang "${CF[@]}" "${defs[@]}" -c "$f" -o "$o" ;;
    esac
    objs+=("$o")
  done
}
imports() {
  local so=$1 sym n=0 bad=0
  for sym in $("$OBJDUMP" -T "$so" | awk '/\*UND\*/ {print $NF}' | sort -u); do
    n=$((n + 1))
    case "$VERIFIED_IMPORTS" in *" $sym "*|*$'\n'"$sym "*|*" $sym"$'\n'*) ;; *) echo "  $sym   NOT IN THE VERIFIED LIST"; bad=$((bad + 1)) ;; esac
  done
  echo "$so: $n imports, $bad not verified"
  [ $bad = 0 ] || [ $STRICT = 1 ] || die "$so imports names not known to exist on the unit"
}

compile client -- src/client src/maneuver src/port
"${LD[@]}" -soname libclusterhud.so -o "$OUT/libclusterhud.so" "${objs[@]}" "${LIBS[@]}"
imports "$OUT/libclusterhud.so"
CLIENT_OBJS=("${objs[@]}")

DEFS=(); DIRS=()
[ "${MOST:-1}" = 1 ] && { DEFS+=(-DCHS_WITH_MOST); DIRS+=(src/backend/most_hudterm); }
[ "${RIC:-1}" = 1 ] && { DEFS+=(-DCHS_WITH_RIC); DIRS+=(src/backend/someip_ric); }
compile svc "${DEFS[@]}" -- src/backend/backends_target.c src/svc src/profile src/maneuver src/render src/port "${DIRS[@]}"
"${LD[@]}" -soname libclusterhud-svc.so -o "$OUT/libclusterhud-svc.so" "${objs[@]}" "${LIBS[@]}"
imports "$OUT/libclusterhud-svc.so"

for t in tools/target/*.c; do
  n=$(basename "$t" .c | tr _ -)
  compile "tool-$n" -- "$t"
  "${LD[@]}" -soname "lib$n.so" -o "$OUT/lib$n.so" "${objs[@]}" "${CLIENT_OBJS[@]}" "${LIBS[@]}"
  imports "$OUT/lib$n.so"
done

compile draw -- src/draw
if [ ${#objs[@]} -gt 0 ]; then
  rm -f "$OUT/libclusterhud-draw.a"
  case "$AR" in *llvm-ar) "$AR" rcs "$OUT/libclusterhud-draw.a" "${objs[@]}" ;; *) "$AR" rcS "$OUT/libclusterhud-draw.a" "${objs[@]}" ;; esac
fi

read -r CHS_VERSION < VERSION || true
case "$CHS_VERSION" in [0-9]*.[0-9]*.[0-9]*) ;; *) die "VERSION must hold major.minor.patch" ;; esac
echo "$CHS_VERSION" > "$OUT/clusterhud.version"
# the optional supervised start (tools/linux/clusterhud.service): shipped next to the service, installed only by installers that remount /
cp tools/linux/clusterhud.service "$OUT/clusterhud.service"
ls -l "$OUT"
