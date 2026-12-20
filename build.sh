#!/bin/bash
# Target build for the head units (ARMv7, freestanding), the same sources for both. Which head unit is the first argument:
#   ./build.sh              nbtevo (the default; TARGET=nbtevo):   NBT Evo, QNX 6.5               -> plugin/
#   ./build.sh entrynav2    entrynav2 (TARGET=entrynav2):         EntryNav2 / Entry Evo, Linux   -> plugin/entrynav2/
#   ./build.sh all          both
# Produces:
#   libclusterhud.so       the client library (apps link or preload it)
#   libclusterhud-svc.so   the service (LD_PRELOAD=libclusterhud-svc.so /bin/cat)
#   libclusterhud-draw.a   the drawing helpers (src/draw) that apps link in; the service does not
#   lib<tool>.so           tools/target/*.c, each with the client in (CHS_TOOL="..." LD_PRELOAD=lib<tool>.so /bin/cat)
#   clusterhud.version     the version the apps ship next to the service; entrynav2 also gets clusterhud.service (the optional
#                          systemd unit of an installer that remounts /)
# Same method as nbtevo-carplay-advanced/build.sh: clang for the ARM target, ld.lld, empty soname stand-ins. Rules: docs/BUILD_RULES.md.
# What differs between the head units is the table below ("the head unit") and the CHS_LINUX sections of the sources (first of all
# src/port/chs_port.h); everything else is built for both, so a change made for one head unit is compiled for the other.
# Needs the pinned LLVM of toolchain.txt for either (LLVM=<prefix>). Nothing is installed by this script.
set -e
SELF=$(cd "$(dirname "$0")" && pwd)/$(basename "$0")
cd "$(dirname "$SELF")"
export LC_ALL=C   # file names are compared as bytes: the same object order, then the same library, on every computer
die() { echo "build.sh: $*" >&2; exit 1; }

for a in "$@"; do
  case $a in
    nbtevo|entrynav2|all) TARGET=$a ;;
    *) die "the target is nbtevo (the default), entrynav2 or all, not '$a'" ;;
  esac
done
[ $# -le 1 ] || die "one target: nbtevo (the default), entrynav2 or all"
case ${TARGET:-nbtevo} in
  nbtevo|entrynav2) ;;
  all) for t in nbtevo entrynav2; do bash "$SELF" "$t" || exit; done; exit ;;
  *) die "TARGET is nbtevo (the default) or entrynav2, not '$TARGET'" ;;
esac

# ---- tools ---------------------------------------------------------------
# One pinned upstream LLVM (toolchain.txt): clang, ld.lld, llvm-objdump, llvm-nm, llvm-ar. LLVM=<prefix> picks it (default:
# Homebrew's, /usr/lib/llvm-N, PATH). The same one for both head units: an EntryNav2 library is rebuilt by the compiler that
# rebuilt the NBT Evo one.
. ./toolchain.sh
AR=${AR:-$LLVM/bin/llvm-ar}
if [ ! -x "$AR" ]; then
  AR=
  for c in llvm-ar /opt/homebrew/opt/llvm/bin/llvm-ar /usr/local/opt/llvm/bin/llvm-ar ar; do
    if p=$(command -v "$c" 2>/dev/null); then AR=$p; break; fi
  done
fi
[ -n "$AR" ] && [ -x "$AR" ] || die "no ar found (set AR=)"

# ---- the head unit ---------------------------------------------------------------
case $TARGET in
nbtevo)
  # NBT Evo, QNX 6.5: soft-float ABI, no C++ headers at all (-nostdinc++). No library of the unit is at hand: the link is made
  # against an empty libc.so.3 stand-in, every import is listed against VERIFIED_IMPORTS, and no EABI helper may be left
  # undefined (the unit's libc has none: BUILD_RULES rules 3 and 4).
  TCFLAGS=(-target armv7-none-eabi -march=armv7-a -mfloat-abi=soft)
  NOCXX=(-nostdinc++)
  DEFS=()
  OUT=plugin; B=out/target; STUBS=out/stubs
  LDFLAGS=(-z max-page-size=4096 -z common-page-size=4096 -z norelro -z noseparate-code --no-rosegment --hash-style=sysv --no-eh-frame-hdr -z nognustack)
  SONAMES="libc.so.3"
  ROOT=   # no libraries of the unit: stand-ins
  # link_dsi.c (the DSI client) and link_udp.c (a computer's) are compiled here too; each is empty without its platform.
  SKIP="*/main_host.c"
  BACKENDS="most:most_hudterm ric:someip_ric pip:someip_pip"
  ORDER=c_first   # of a directory first the C files, then the C++ ones: the object order plugin/ was always built in
  # Imports of the shipped plugin libraries of nbtevo-carplay-advanced (plugin/*.so, `nm -D -u`, without the C++ names of the
  # HMI's own frameworks). Those libraries load and run on the real unit, so these libc.so.3 names are known to exist there.
  # Any other undefined symbol of ours is printed as UNVERIFIED below: look it up in the unit's libc.so.3 before shipping.
  # sigemptyset sigfillset waitpid: imports of iDriveDeck's released libShiftDeck.so (it starts its workers with spawn() the same
  # way, src/client/spawn.c), which runs in cars; all three are exports of the unit's libc.so.3.
  VERIFIED_IMPORTS=" __get_errno_ptr _exit calloc chmod clock_gettime close closedir devctl dlopen dlsym fcntl fdatasync free getenv
 getpid kill lseek malloc memcpy memmove memset mkdir mmap msync munmap open opendir pathmgr_symlink pathmgr_unlink pipe
 pthread_create pthread_detach read readdir rename sleep snprintf spawn spawnl spawnle strcmp strlen strtol sync sysmgr_reboot
 unlink usleep write sigemptyset sigfillset waitpid "
  ;;
entrynav2)
  # EntryNav2 / Entry Evo, Linux 3.12, Ubuntu EGLIBC 2.15, ARMv7 hard-float (docs/ENTRYNAV2.md). With a copy of the unit's root
  # file system (ENTRY_ROOTFS, never in git) the link is made against the unit's OWN libc.so.6 / libdl.so.2 / librt.so.1 with
  # -z defs, so a name the unit does not export fails the build. Without one, against soname stand-ins, and every import is
  # checked against VERIFIED_IMPORTS (names read in those three libraries of 3bb8 002_079_004, 2026-12-09): a name not in the
  # list then stops the build.
  TCFLAGS=(-target armv7-unknown-linux-gnueabihf -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=hard)
  NOCXX=()
  DEFS=(-DCHS_LINUX)
  OUT=plugin/entrynav2; B=out/entrynav2; STUBS=$B/stubs
  LDFLAGS=(--hash-style=both -z noexecstack)
  SONAMES="libc.so.6 libdl.so.2 librt.so.1"
  ROOT=${ENTRY_ROOTFS:-$HOME/.hmiemu-old/c05-work/entryevo/rootfs-3bb8}
  # the DSI link is QNX's (libsys_dsi_colibry) and the UDP link a computer's: this head unit has link_vmost.c instead
  SKIP="*/main_host.c */link_dsi.c */link_udp.c"
  BACKENDS="most:most_hudterm ric:someip_ric"   # the picture-in-picture output is QNX Screen and is not ported
  ORDER=name      # C and C++ files by name: the object order plugin/entrynav2/ was built in so far
  VERIFIED_IMPORTS=" __errno_location _exit calloc chmod clock_gettime close dlopen dlsym execle fcntl fork free getenv getpid kill
 lseek malloc memcmp memcpy memmove memset mkdir open read rename setsid signal snprintf strcmp strlen unlink usleep vsnprintf
 waitpid write "
  ;;
esac
VERIFIED_IMPORTS=" $(echo "$VERIFIED_IMPORTS" | tr -s '[:space:]' ' ')"

# the compiler must know the head unit's target
probe=$(mktemp /tmp/chs-probe.XXXXXX); rm -f "$probe"
echo 'int chs_probe(void){return 0;}' > "$probe.c"
"$CC" "${TCFLAGS[@]}" -ffreestanding -nostdlib -c "$probe.c" -o "$probe.o" 2>/dev/null \
  || { rm -f "$probe".*; die "this clang cannot compile for $TARGET (${TCFLAGS[*]})"; }
rm -f "$probe".*

# No system headers: the sources include src/port/chs_port.h, which declares what they use (BUILD_RULES rule 10).
CF=("${TCFLAGS[@]}" -ffreestanding -fPIC -Os -mno-unaligned-access -fno-exceptions -fno-rtti -nostdlib "${NOCXX[@]}"
    -Wall -Wextra -Werror "${DEFS[@]}" -Iinclude -Isrc/proto -Isrc/backend -Isrc/svc)
CC_FLAGS=(-std=gnu99)

rm -rf "$B"
mkdir -p "$STUBS" "$OUT" "$B"
LD=("$LLD" -shared "${LDFLAGS[@]}")

# ---- soname stand-ins: the link only needs the libraries' names ---------------
echo > "$STUBS/empty.c"
"$CC" "${CF[@]}" -Wno-everything -x c -c "$STUBS/empty.c" -o "$STUBS/empty.o"
LIBNAMES=()
for so in $SONAMES; do LIBNAMES+=("-l:$so"); done
# soname stand-ins with nothing in them: what the link falls back to without a copy of the unit's libraries
for so in $SONAMES; do "$LLD" -shared -soname "$so" -o "$STUBS/$so" "$STUBS/empty.o"; done
if [ -n "$ROOT" ] && [ -f "$ROOT/lib/libc-2.15.so" ]; then
  echo "build.sh: $TARGET: linking against the unit's libraries in $ROOT"
  LIBS=(-z defs -L"$ROOT/lib" "${LIBNAMES[@]}")
  STRICT=1
else
  if [ -n "$ROOT" ]; then
    echo "build.sh: $TARGET: no copy of the unit's root file system at $ROOT (ENTRY_ROOTFS): soname stand-ins, imports checked by name"
  fi
  LIBS=(--allow-shlib-undefined -L"$STUBS" "${LIBNAMES[@]}")
  STRICT=0
fi
set -- $SONAMES
# the objdump must read ARM ELF, or the checks below would pass by reading nothing
"$OBJDUMP" -T "$STUBS/$1" >/dev/null 2>&1 \
  || die "$OBJDUMP cannot read ARM ELF files; install llvm-objdump (LLVM) or set OBJDUMP="

# ---- helpers --------------------------------------------------------------------
left_out() { # is the file left out of this head unit's build?
  local p
  for p in $SKIP; do case $1 in $p) return 0 ;; esac; done
  return 1
}
sources() { # directories and files -> their .c and .cpp files, one per line, left_out() aside
  local d f
  for d in "$@"; do
    if [ -d "$d" ]; then
      if [ "$ORDER" = c_first ]; then
        for f in "$d"/*.c; do [ -f "$f" ] && echo "$f"; done
        for f in "$d"/*.cpp; do [ -f "$f" ] && echo "$f"; done
      else
        for f in "$d"/*.c "$d"/*.cpp; do [ -f "$f" ] && echo "$f"; done | sort
      fi
    elif [ -f "$d" ]; then
      echo "$d"
    fi
  done | while IFS= read -r f; do left_out "$f" || echo "$f"; done
}
objs=()
compile() { # tag extra-defines... -- directories/files...: every source into $B/<tag>/..., the object list in objs
  local tag=$1; shift
  local defs=()
  while [ "$1" != "--" ]; do defs+=("$1"); shift; done
  shift
  objs=()
  local f o
  while IFS= read -r f; do
    o=$B/$tag/${f%.*}.o
    mkdir -p "$(dirname "$o")"
    case "$f" in
      *.c)   "$CC" "${CF[@]}" "${CC_FLAGS[@]}" "${defs[@]}" -c "$f" -o "$o" ;;
      *.cpp) "$CC" "${CF[@]}" "${defs[@]}" -c "$f" -o "$o" ;;
    esac
    objs+=("$o")
  done < <(sources "$@")
}
check5() { # BUILD_RULES check 5 (nbtevo): no EABI helper may be left undefined (the unit's libc has none)
  if [ "$TARGET" = nbtevo ] && "$OBJDUMP" -T "$1" | grep UND | grep aeabi; then
    die "$1 imports the aeabi helpers above, which the unit's libc lacks (BUILD_RULES rules 3 and 4)"
  fi
}
imports() { # the undefined symbols of a library against VERIFIED_IMPORTS
  local so=$1 sym n=0 bad=0
  [ "$TARGET" = nbtevo ] && echo "undefined symbols of $so:"
  for sym in $("$OBJDUMP" -T "$so" | awk '/\*UND\*/ {print $NF}' | sort -u); do
    n=$((n + 1))
    if [ "$TARGET" = nbtevo ]; then
      case "$VERIFIED_IMPORTS" in *" $sym "*) printf '  %s\n' "$sym" ;;
        *) printf '  %s   UNVERIFIED (no plugin of nbtevo-carplay-advanced imports it)\n' "$sym"; bad=$((bad + 1)) ;;
      esac
    else
      case "$VERIFIED_IMPORTS" in *" $sym "*) ;; *) echo "  $sym   NOT IN THE VERIFIED LIST"; bad=$((bad + 1)) ;; esac
    fi
  done
  if [ "$TARGET" = nbtevo ]; then echo "  -> $n imports, $bad unverified"
  else echo "$so: $n imports, $bad not verified"; fi
  # without the unit's libraries a name that was never read in them is not let through
  if [ $bad != 0 ] && [ $STRICT != 1 ] && [ "$TARGET" = entrynav2 ]; then die "$so imports names not known to exist on the unit"; fi
}

# ---- the client library -----------------------------------------------------------
compile client -- src/client src/maneuver src/port
[ ${#objs[@]} -gt 0 ] || die "src/client has no sources yet"
"${LD[@]}" -soname libclusterhud.so -o "$OUT/libclusterhud.so" "${objs[@]}" "${LIBS[@]}"
check5 "$OUT/libclusterhud.so"
imports "$OUT/libclusterhud.so"
CLIENT_OBJS=("${objs[@]}")

# ---- the service ----------------------------------------------------------------------
# back ends: those of the head unit's list whose directory has sources (MOST=0, RIC=0, PIP=0 leave one out)
BE=()
DEFS=()
for pair in $BACKENDS; do
  w=${pair%%:*}; dir=src/backend/${pair##*:}
  W=$(echo "$w" | tr a-z A-Z)
  if [ "$(eval echo \"\${$W:-1}\")" = 0 ]; then echo "build.sh: $TARGET: back end $w left out ($W=0)"; continue; fi
  have=0
  for f in "$dir"/*.c "$dir"/*.cpp; do if [ -f "$f" ]; then have=1; fi; done
  if [ -d "$dir" ] && [ $have = 1 ]; then
    DEFS+=("-DCHS_WITH_$W")
    BE+=("$dir")
    echo "build.sh: $TARGET: back end $w: $dir"
  fi
done
compile svc "${DEFS[@]}" -- src/backend/backends_target.c src/svc src/profile src/maneuver src/render src/port "${BE[@]}"
[ ${#objs[@]} -gt 0 ] || die "src/svc has no sources yet"
"${LD[@]}" -soname libclusterhud-svc.so -o "$OUT/libclusterhud-svc.so" "${objs[@]}" "${LIBS[@]}"
check5 "$OUT/libclusterhud-svc.so"
imports "$OUT/libclusterhud-svc.so"

# ---- the drawing helpers (static, linked by the apps that want them; never part of the service) ------------------------
compile draw -- src/draw
if [ ${#objs[@]} -gt 0 ]; then
  rm -f "$OUT/libclusterhud-draw.a"
  # a BSD ar cannot index ELF members; lld reads an archive without an index, so leave the index out there
  case "$AR" in *llvm-ar) "$AR" rcs "$OUT/libclusterhud-draw.a" "${objs[@]}" ;; *) "$AR" rcS "$OUT/libclusterhud-draw.a" "${objs[@]}" ;; esac
  # An archive is linked into the app's own shared object, which carries the hidden __aeabi_mem* copies
  # (src/port/chs_aeabi.c, BUILD_RULES rule 4); so the helpers show up here as undefined and must not stay undefined there.
  # Everything else the helpers need must be in the list the app already imports.
  for o in "${objs[@]}"; do
    "$OBJDUMP" -t "$o" | grep 'UND' | grep -v aeabi | grep -v ' chsd_' | awk '{print $NF}' | grep -v '^$' | while read -r sym; do
      case "$VERIFIED_IMPORTS" in *" $sym "*) ;; *) echo "build.sh: note: $o imports $sym (not in the verified list)" ;; esac
    done
  done
  "$OBJDUMP" -t "${objs[@]}" 2>/dev/null | grep 'UND' | grep -o '__aeabi_[a-z0-9_]*' | sort -u | sed 's/^/  the app provides (chs_aeabi.c): /'
  echo "draw library: ${#objs[@]} objects"
fi

# ---- car-side tools: preload libraries run as CHS_TOOL="..." LD_PRELOAD=<lib> /bin/cat (tools/target/*.c), each with the client in -----
for t in tools/target/*.c; do
  [ -f "$t" ] || continue
  n=$(basename "$t" .c | tr _ -)
  compile "tool-$n" -- "$t"
  "${LD[@]}" -soname "lib$n.so" -o "$OUT/lib$n.so" "${objs[@]}" "${CLIENT_OBJS[@]}" "${LIBS[@]}"
  check5 "$OUT/lib$n.so"
  imports "$OUT/lib$n.so"
done

# the version the apps ship next to the service (docs/ARCHITECTURE.md, "Installing the service"): one line, major.minor.patch
[ -f VERSION ] || die "VERSION is missing"
read -r CHS_VERSION < VERSION || true
case "$CHS_VERSION" in
  [0-9]*.[0-9]*.[0-9]*) ;;
  *) die "VERSION must hold major.minor.patch, not '$CHS_VERSION'" ;;
esac
case "$CHS_VERSION" in *[!0-9.]*|*.*.*.*) die "VERSION must hold major.minor.patch, not '$CHS_VERSION'" ;; esac
echo "$CHS_VERSION" > "$OUT/clusterhud.version"
if [ "$TARGET" = entrynav2 ]; then
  # the optional supervised start (tools/linux/clusterhud.service): shipped next to the service, installed only by installers that remount /
  cp tools/linux/clusterhud.service "$OUT/clusterhud.service"
fi

if [ "$TARGET" = nbtevo ]; then
  echo "check 5 ok: libclusterhud.so and libclusterhud-svc.so reference no __aeabi helper; libclusterhud-draw.a references __aeabi_memcpy4 by design (the app's object gets it from src/port/chs_aeabi.c)"
else
  echo "build.sh: entrynav2: libclusterhud.so, libclusterhud-svc.so and the tools link against $SONAMES"
fi
ls -l "$OUT"
