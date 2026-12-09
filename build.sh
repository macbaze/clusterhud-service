#!/bin/bash
# Target build for the head unit (QNX 6.5, ARMv7, freestanding): produces
#   plugin/libclusterhud.so       the client library (apps link or preload it)
#   plugin/libclusterhud-svc.so   the service (LD_PRELOAD=libclusterhud-svc.so /bin/cat)
#   plugin/libclusterhud-draw.a   the drawing helpers (src/draw) that apps link in; the service does not
# Same method as nbtevo-carplay-advanced/build.sh: clang for armv7-none-eabi,
# ld.lld, empty soname stand-ins in out/stubs instead of the unit's libraries.
# Rules: docs/BUILD_RULES.md. Needs the pinned LLVM of toolchain.txt (clang with the ARM target,
# ld.lld, llvm-objdump; LLVM=<prefix>). Nothing is installed by this script.
set -e
cd "$(dirname "$0")"
# EntryNav2 / Entry Evo (Linux): its own script, same rules (docs/ENTRYNAV2.md)
[ "${TARGET:-nbtevo}" = entrynav2 ] && exec ./build_entrynav2.sh "$@"
[ "${TARGET:-nbtevo}" = nbtevo ] || { echo "build.sh: TARGET is nbtevo (default) or entrynav2" >&2; exit 1; }
OUT=plugin
B=out/target
die() { echo "build.sh: $*" >&2; exit 1; }

# ---- tools ---------------------------------------------------------------
# One pinned upstream LLVM (toolchain.txt): clang, ld.lld, llvm-objdump, llvm-nm. LLVM=<prefix> picks it (default: Homebrew's, /usr/lib/llvm-N, PATH).
. ./toolchain.sh
echo 'int chs_probe(void){return 0;}' > /tmp/chs-probe-$$.c
"$CC" -target armv7-none-eabi -ffreestanding -nostdlib -c /tmp/chs-probe-$$.c -o /tmp/chs-probe-$$.o 2>/dev/null \
  || { rm -f /tmp/chs-probe-$$.*; die "this clang cannot compile for armv7-none-eabi"; }
rm -f /tmp/chs-probe-$$.*

CF=(-target armv7-none-eabi -march=armv7-a -mfloat-abi=soft -ffreestanding -fPIC -Os -mno-unaligned-access
    -fno-exceptions -fno-rtti -nostdlib -nostdinc++ -Wall -Wextra -Werror -Iinclude -Isrc/proto -Isrc/backend -Isrc/svc)
CC_FLAGS=(-std=gnu99)
# No system headers: the sources include src/port/chs_port.h, which declares what they use (BUILD_RULES rule 10).
LD=("$LLD" -shared -z max-page-size=4096 -z common-page-size=4096 -z norelro -z noseparate-code --no-rosegment
    --hash-style=sysv --no-eh-frame-hdr -z nognustack --allow-shlib-undefined)

mkdir -p out/stubs "$OUT" "$B"

# ---- soname stand-ins: the link only needs the libraries' names ---------------
echo > out/stubs/empty.c
"$CC" "${CF[@]}" -Wno-everything -x c -c out/stubs/empty.c -o out/stubs/empty.o
"${LD[@]}" -soname libc.so.3 -o out/stubs/libc.so.3 out/stubs/empty.o
LIBS=(-Lout/stubs -l:libc.so.3)

# the objdump must read ARM ELF, or check 5 below would pass by reading nothing
"$OBJDUMP" -T out/stubs/libc.so.3 >/dev/null 2>&1 \
  || die "$OBJDUMP cannot read ARM ELF files; install llvm-objdump (LLVM) or set OBJDUMP="

# Imports of the shipped plugin libraries of nbtevo-carplay-advanced (plugin/*.so, `nm -D -u`, without the C++ names of the
# HMI's own frameworks). Those libraries load and run on the real unit, so these libc.so.3 names are known to exist there.
# Any other undefined symbol of ours is printed as UNVERIFIED below: look it up in the unit's libc.so.3 before shipping.
VERIFIED_IMPORTS=" __get_errno_ptr _exit calloc chmod clock_gettime close closedir devctl dlopen dlsym fcntl fdatasync free getenv
 getpid kill lseek malloc memcpy memmove memset mkdir mmap msync munmap open opendir pathmgr_symlink pathmgr_unlink pipe
 pthread_create pthread_detach read readdir rename sleep snprintf spawn spawnl spawnle strcmp strlen strtol sync sysmgr_reboot
 unlink usleep write sigemptyset sigfillset waitpid "
# sigemptyset sigfillset waitpid: imports of iDriveDeck's released libShiftDeck.so (it starts its workers with spawn() the same
# way, src/client/spawn.c), which runs in cars; all three are exports of the unit's libc.so.3.

# ---- helpers --------------------------------------------------------------------
# compile every source of the given directories into $B/<soname>/..., echo the object list
objs=()
compile() { # soname extra-defines... -- dirs...
  local so=$1; shift
  local defs=()
  while [ "$1" != "--" ]; do defs+=("$1"); shift; done; shift
  objs=()
  local d f o
  for d in "$@"; do
    [ -d "$d" ] || continue
    for f in "$d"/*.c "$d"/*.cpp; do
      [ -f "$f" ] || continue
      case "$f" in */main_host.c) continue ;; esac
      o=$B/$so/${f%.*}.o
      mkdir -p "$(dirname "$o")"
      case "$f" in
        *.c)   "$CC" "${CF[@]}" "${CC_FLAGS[@]}" "${defs[@]}" -c "$f" -o "$o" ;;
        *.cpp) "$CC" "${CF[@]}" "${defs[@]}" -c "$f" -o "$o" ;;
      esac
      objs+=("$o")
    done
  done
}

# BUILD_RULES check 5: no EABI helper may be left undefined (the unit's libc has none)
check5() {
  if "$OBJDUMP" -T "$1" | grep UND | grep aeabi; then
    die "$1 imports the aeabi helpers above, which the unit's libc lacks (BUILD_RULES rules 3 and 4)"
  fi
}

# Prints the undefined symbols of a library and marks the ones no shipped plugin of nbtevo-carplay-advanced imports.
list_imports() {
  local so=$1 sym n=0 bad=0
  echo "undefined symbols of $so:"
  for sym in $("$OBJDUMP" -T "$so" | awk '/\*UND\*/ {print $NF}' | sort -u); do
    n=$((n + 1))
    case "$VERIFIED_IMPORTS" in
      *" $sym "*|*$'\n'"$sym "*|*" $sym"$'\n'*) printf '  %s\n' "$sym" ;;
      *) printf '  %s   UNVERIFIED (no plugin of nbtevo-carplay-advanced imports it)\n' "$sym"; bad=$((bad + 1)) ;;
    esac
  done
  echo "  -> $n imports, $bad unverified"
}

# ---- the client library -----------------------------------------------------------
compile client -- src/client src/maneuver src/port
[ ${#objs[@]} -gt 0 ] || die "src/client has no sources yet"
"${LD[@]}" -soname libclusterhud.so -o "$OUT/libclusterhud.so" "${objs[@]}" "${LIBS[@]}"
check5 "$OUT/libclusterhud.so"
list_imports "$OUT/libclusterhud.so"

# ---- the service ----------------------------------------------------------------------
# back ends are compiled in when their directory exists
BE=(src/backend/backends_target.c)
DEFS=()
# RIC=0 leaves the SOME/IP guidance back end out (when it does not compile for the target yet); MOST=0 and PIP=0 likewise.
for pair in most:most_hudterm ric:someip_ric pip:someip_pip; do
  w=${pair%%:*}; dir=src/backend/${pair##*:}
  W=$(echo "$w" | tr a-z A-Z)
  [ "$(eval echo \"\${$W:-1}\")" = 0 ] && { echo "build.sh: back end $w left out ($W=0)"; continue; }
  have=0
  for f in "$dir"/*.c "$dir"/*.cpp; do [ -f "$f" ] && have=1; done
  if [ -d "$dir" ] && [ $have = 1 ]; then
    DEFS+=("-DCHS_WITH_$W")
    BE+=("$dir")
    echo "build.sh: back end $w: $dir"
  fi
done
# backends_target.c is a file, not a directory: build it by itself
mkdir -p "$B/svc/src/backend"
"$CC" "${CF[@]}" "${CC_FLAGS[@]}" "${DEFS[@]}" -c src/backend/backends_target.c -o "$B/svc/src/backend/backends_target.o"
BE_OBJ=("$B/svc/src/backend/backends_target.o")
compile svc "${DEFS[@]}" -- src/svc src/profile src/maneuver src/render src/port "${BE[@]:1}"
[ ${#objs[@]} -gt 0 ] || die "src/svc has no sources yet"
"${LD[@]}" -soname libclusterhud-svc.so -o "$OUT/libclusterhud-svc.so" "${BE_OBJ[@]}" "${objs[@]}" "${LIBS[@]}"
check5 "$OUT/libclusterhud-svc.so"
list_imports "$OUT/libclusterhud-svc.so"

# ---- the drawing helpers (static, linked by the apps that want them; never part of the service) ------------------------
compile draw -- src/draw
if [ ${#objs[@]} -gt 0 ]; then
  AR=${AR:-}
  if [ -z "$AR" ]; then
    for c in llvm-ar /opt/homebrew/opt/llvm/bin/llvm-ar /usr/local/opt/llvm/bin/llvm-ar ar; do
      p=$(command -v "$c" 2>/dev/null) && { AR=$p; break; }
    done
  fi
  [ -n "$AR" ] || die "no ar found (set AR=)"
  rm -f "$OUT/libclusterhud-draw.a"
  # a BSD ar cannot index ELF members; lld reads an archive without an index, so leave the index out there
  case "$AR" in *llvm-ar) "$AR" rcs "$OUT/libclusterhud-draw.a" "${objs[@]}" ;; *) "$AR" rcS "$OUT/libclusterhud-draw.a" "${objs[@]}" ;; esac
  # An archive is linked into the app's own shared object, which carries the hidden __aeabi_mem* copies
  # (src/port/chs_aeabi.c, BUILD_RULES rule 4); so the helpers show up here as undefined and must not stay undefined there.
  # Everything else the helpers need must be in the list the app already imports.
  for o in "${objs[@]}"; do
    "$OBJDUMP" -t "$o" | grep 'UND' | grep -v aeabi | grep -v ' chsd_' | awk '{print $NF}' | grep -v '^$' | while read -r sym; do
      case "$VERIFIED_IMPORTS" in *" $sym "*|*$'\n'"$sym "*) ;; *) echo "build.sh: note: $o imports $sym (not in the verified list)" ;; esac
    done
  done
  "$OBJDUMP" -t "${objs[@]}" 2>/dev/null | grep 'UND' | grep -o '__aeabi_[a-z0-9_]*' | sort -u | sed 's/^/  the app provides (chs_aeabi.c): /'
  echo "draw library: ${#objs[@]} objects"
fi

# ---- car-side tools: preload libraries run as CHS_TOOL="..." LD_PRELOAD=<lib> /bin/cat (tools/target/*.c), each with the client in -----
for t in tools/target/*.c; do
  [ -f "$t" ] || continue
  n=$(basename "$t" .c | tr _ -)
  mkdir -p "$B/tools"
  "$CC" "${CF[@]}" "${CC_FLAGS[@]}" -c "$t" -o "$B/tools/$n.o"
  compile client -- src/client src/maneuver src/port
  "${LD[@]}" -soname "lib$n.so" -o "$OUT/lib$n.so" "$B/tools/$n.o" "${objs[@]}" "${LIBS[@]}"
  check5 "$OUT/lib$n.so"
  list_imports "$OUT/lib$n.so"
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

echo "check 5 ok: libclusterhud.so and libclusterhud-svc.so reference no __aeabi helper; libclusterhud-draw.a references __aeabi_memcpy4 by design (the app's object gets it from src/port/chs_aeabi.c)"
ls -l "$OUT"
