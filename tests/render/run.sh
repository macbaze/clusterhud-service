# tests/render/run.sh - what the service keeps in src/render (package E). Exit 0 when everything passes.
#   unit tests         test_render.c through render.h (text codings, scale, C05 encoders and decoders, H.264 stubs)
#   C05 reference      c05_ref.py: the encoders' bytes against the copy of tools/hud_c05.py's encoders
#   fit                test_fit.c: chs_fit_check / chs_fit_drawing: cut and split polygons rasterised before and after must cover the same pixels
#   hygiene            no floating point / libc / STL in src/render; no shape tables in its objects; the ARM object code has no __aeabi division helper
# The arrow, lane and gauge renderer is not here any more: it is the app-side helper (src/draw, tests/draw).
set -e
cd "$(dirname "$0")/../.."
ROOT=$(pwd)
OUT=${TMPDIR:-/tmp}/chs_render_test.$$
mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT
CC=${CC:-cc}
CXX=${CXX:-c++}
INC="-Iinclude -Isrc/proto -Isrc/backend -Isrc/render"
CF="-std=gnu99 -Wall -Wextra -Werror -DCHS_HOST $INC"
XF="-std=gnu++11 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -DCHS_HOST $INC"
ORIG=${NBTEVO_SRC:-$HOME/Work/nbtevo-carplay-advanced/src}

for f in text c05 scale fit h264_stub; do
  $CC $CF -O1 -g -c src/render/$f.c -o "$OUT/$f.o"
done
$CC $CF -O1 -g -c tests/render/test_render.c -o "$OUT/test_render.o"
$CC -o "$OUT/test_render" "$OUT"/test_render.o "$OUT"/text.o "$OUT"/c05.o "$OUT"/scale.o "$OUT"/h264_stub.o

mkdir -p "$OUT/c05"
"$OUT/test_render" "$OUT/c05"

if command -v python3 >/dev/null 2>&1; then
  python3 -I tests/render/c05_ref.py "$OUT/c05" | tail -n 6
  python3 -I tests/render/c05_ref.py "$OUT/c05" | grep -c identical | sed 's/^/c05_ref: outputs identical to the reference: /'
  python3 -I tests/render/c05_ref.py "$OUT/c05" >/dev/null
else
  echo "c05_ref: python3 not found, reference comparison SKIPPED"
fi

# a ShiftDeck strip (iDriveDeck) against HMIEmu's hudterm.rle16, byte for byte
$CC $CF -O1 -g -c tests/render/test_shiftdeck_c05.c -o "$OUT/test_shiftdeck_c05.o"
$CC -o "$OUT/test_shiftdeck_c05" "$OUT/test_shiftdeck_c05.o" "$OUT/c05.o"
"$OUT/test_shiftdeck_c05" tests/render/fixtures

# fitting: the covered pixels before and after
$CC $CF -O1 -g -c tests/render/test_fit.c -o "$OUT/test_fit.o"
$CC -o "$OUT/test_fit" "$OUT/test_fit.o" "$OUT/fit.o" -lm
"$OUT/test_fit"

# the service draws nothing: no glyph tables, no shape code in its objects, no vector renderer left in src/render
if nm "$OUT"/text.o "$OUT"/c05.o "$OUT"/scale.o "$OUT"/fit.o "$OUT"/h264_stub.o 2>/dev/null | sed -e '/:$/d' | grep -iE 'glyph|arrow|shapeof|roundabout|chs_render_|ferry'; then
  echo "service objects hold shape code"
  exit 1
fi
if ls src/render | grep -iE 'shape|glyph|widget'; then
  echo "src/render still holds a renderer"
  exit 1
fi
echo "service objects: no shape tables, no glyphs, no renderer"

# hygiene: nothing the head unit lacks (comments left out of the search)
if cat src/render/*.c src/render/rutil.h | sed -e 's://.*$::' | grep -vE '^\s*(/\*|\*)' \
     | grep -nE '\b(float|double|malloc|calloc|memcpy|memset|memmove|strlen|strcpy|printf|std::)\b|\bnew [A-Za-z]|\bdelete [a-z]'; then
  echo "hygiene: forbidden name in src/render"
  exit 1
fi
ARM_CC=${ARM_CC:-clang}
if command -v "$ARM_CC" >/dev/null 2>&1 && \
   $ARM_CC -target armv7-none-eabi -march=armv7-a -mfloat-abi=soft -ffreestanding -fPIC -Os -mno-unaligned-access -fno-exceptions -fno-rtti \
     -x c -c /dev/null -o "$OUT/arm_probe.o" 2>/dev/null; then
  : > "$OUT/arm.txt"
  for f in text c05 scale fit h264_stub; do
    $ARM_CC -target armv7-none-eabi -march=armv7-a -mfloat-abi=soft -ffreestanding -fPIC -Os -mno-unaligned-access -std=gnu99 \
      -Iinclude -Isrc/proto -Isrc/backend -Isrc/render -c src/render/$f.c -o "$OUT/arm_$f.o"
  done
  if command -v llvm-nm >/dev/null 2>&1; then NM=llvm-nm; else NM=nm; fi
  $NM "$OUT"/arm_*.o 2>/dev/null | grep ' U ' > "$OUT/arm.txt" || true
  if grep -E 'aeabi_[iu]?(div|ldiv|uldiv|idiv|divmod)|aeabi_[iu]?ldivmod|aeabi_f|aeabi_d|__(u|s)?div|__(u|s)?mod|__cxa|__gxx|operator|[^_]memcpy|[^_]memset' "$OUT/arm.txt"; then
    echo "hygiene: the ARM objects call something the head unit's libc lacks"
    exit 1
  fi
  echo "hygiene: ARM objects of src/render need no division helper or C++ runtime; they call only: $(sed -e "s/.* U //" "$OUT/arm.txt" | sort -u | tr "\n" " ")"
else
  echo "hygiene: no clang with an ARM target, ARM object check SKIPPED"
fi
echo "render: all passed"
