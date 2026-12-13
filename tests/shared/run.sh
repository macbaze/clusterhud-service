#!/bin/sh
# The shared client library (out/host/libclusterhud.so) reached through dlopen only, against the real service and the null back
# end on a free port: every public name resolves, and a SIDE drawing of an app that carries no clusterhud code reaches the car.
# Exit 0 passed, 1 failed, 77 not built.
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$ROOT/out/host
cd "$ROOT" || exit 1
for f in "$OUT/clusterhud-svc" "$OUT/libclusterhud.so" "$OUT/libclusterhud.a"; do
  [ -e "$f" ] || { echo "shared: SKIPPED, not built: ${f#$ROOT/} (run make)"; exit 77; }
done
T=$(mktemp -d "${TMPDIR:-/tmp}/chs-shared.XXXXXX")
SVC=
MAIN=$$
( n=0; while [ $n -lt 60 ]; do sleep 1; n=$((n + 1)); kill -0 $MAIN 2>/dev/null || exit 0; done
  echo "shared: watchdog, giving up"; kill -TERM $MAIN ) &
WATCHDOG=$!
cleanup() { kill $WATCHDOG 2>/dev/null; if [ -n "$SVC" ]; then kill -9 "$SVC" 2>/dev/null; wait "$SVC" 2>/dev/null; fi; rm -rf "$T"; }
trap cleanup EXIT
trap 'exit 1' TERM INT

cc -std=gnu99 -Wall -Wextra -Werror -Iinclude -o "$T/dl_client" tests/shared/dl_client.c || exit 1
cc -std=gnu99 -Wall -Wextra -DCHS_HOST -Iinclude -Isrc/proto -o "$T/freeport" tests/e2e/freeport.c || exit 1
mkdir -p "$T/shm" "$T/home/prefs"
: > "$T/home/prefs/keep"
CHS_PORT=$("$T/freeport") || exit 1
CHS_SHM_DIR=$T/shm CLUSTERHUD_HOME=$T/home CHS_NULL_FAMILY=mini-f5x-hud
export CHS_PORT CHS_SHM_DIR CLUSTERHUD_HOME CHS_NULL_FAMILY
LOG=$CHS_SHM_DIR/clusterhud-null.log
"$OUT/clusterhud-svc" > "$T/svc.out" 2>&1 &
SVC=$!
n=0; while [ $n -lt 50 ] && ! grep -q '^open ' "$LOG" 2>/dev/null; do sleep 0.1; n=$((n + 1)); done

fails=0
if "$T/dl_client" "$OUT/libclusterhud.so" > "$T/client.out" 2>&1; then echo "  ok   dlopen client ran"; else
  echo "  FAIL dlopen client (exit $?)"; cat "$T/client.out"; fails=1; fi
n=0; while [ $n -lt 50 ] && ! grep -q '^show_drawing d=1 a=1 ' "$LOG" 2>/dev/null; do sleep 0.1; n=$((n + 1)); done
if grep '^show_drawing d=1 a=1 ' "$LOG" | grep -q 'text3="6200 RPM" text4="100 km/h"'; then echo "  ok   SIDE drawing in the null log"; else
  echo "  FAIL no SIDE drawing in the null log"; cat "$LOG"; fails=1; fi
[ $fails -eq 0 ]
