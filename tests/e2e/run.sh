#!/bin/sh
# End-to-end on the computer: the real service, the real client library and the
# null back end, each scenario on its own UDP port (never 42890) with its own
# CHS_SHM_DIR and CLUSTERHUD_HOME. Asserts on the null back end's log and on the
# events the demo clients printed.
#
# Exit 0 all passed, 1 a scenario failed, 77 something to build with is missing.
# E2E_KEEP=1 keeps the temporary directory.
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$ROOT/out/host
cd "$ROOT" || exit 1

# watchdog: nothing here runs longer than 170 s (the whole test must stay under 3 minutes). It counts seconds itself and stops when
# this shell is gone, so no `sleep` of its own outlives the run (a leftover one kept pipes such as `| tail` open for minutes).
# Every wait below is "poll until the thing happened, up to a generous limit": CHS_TEST_SLACK (E2E_SLACK still works; default 4) multiplies the limits written
# in the scenarios, so a loaded machine only makes the run longer, never a check fail on timing.
SLACK=${CHS_TEST_SLACK:-${E2E_SLACK:-4}}   # CHS_TEST_SLACK: the one name every suite reads (tests/slack.h)
MAIN=$$
( n=0; while [ $n -lt 170 ]; do sleep 1; n=$((n + 1)); kill -0 $MAIN 2>/dev/null || exit 0; done
  echo "e2e: watchdog, giving up"; kill -TERM $MAIN ) &
WATCHDOG=$!

T=$(mktemp -d "${TMPDIR:-/tmp}/chs-e2e.XXXXXX")
PIDS=""
FAILS=0
PASSES=0
SKIPPED=""

cleanup() {
  kill $WATCHDOG 2>/dev/null
  for p in $PIDS; do kill -9 "$p" 2>/dev/null; done
  if [ "$FAILS" -gt 0 ] || [ -n "$E2E_KEEP" ]; then echo "e2e: files kept in $T"; else rm -rf "$T"; fi
}
trap cleanup EXIT
trap 'exit 1' TERM INT

# ---- what there is to build with -------------------------------------------

missing=""
for f in "$OUT/clusterhud-svc" "$OUT/libclusterhud.a" "$OUT/demo_nav" "$OUT/demo_gauge"; do
  [ -e "$f" ] || missing="$missing ${f#$ROOT/}"
done
if [ -n "$missing" ]; then
  echo "e2e: SKIPPED, not built:$missing (run make; needs src/svc, src/client, src/profile)"
  exit 77
fi

mkdir -p "$T/bin"
for h in freeport e2e_client most_port; do
  cc -std=gnu99 -Wall -Wextra -DCHS_HOST -I"$ROOT/include" -I"$ROOT/src/proto" -o "$T/bin/$h" "$ROOT/tests/e2e/$h.c" "$OUT/libclusterhud.a" || {
    echo "e2e: cannot build helper $h"; exit 1; }
done

# ---- helpers ------------------------------------------------------------

pass() { PASSES=$((PASSES + 1)); echo "  ok   $1"; }
fail() { FAILS=$((FAILS + 1)); echo "  FAIL $1"; }
check() { # check "text" command...
  d=$1; shift
  if "$@" >/dev/null 2>&1; then pass "$d"; else fail "$d"; fi
}

wait_for() { # file regex seconds
  n=$(( ${3:-5} * 10 * SLACK ))
  while [ "$n" -gt 0 ]; do
    grep -Eq -e "$2" "$1" 2>/dev/null && return 0
    sleep 0.1; n=$((n - 1))
  done
  return 1
}
count() { c=$(grep -Ec -e "$2" "$1" 2>/dev/null); echo "${c:-0}"; }
lines() { c=$(wc -l < "$1" 2>/dev/null); echo $((c + 0)); }
# wait for a line matching regex after line number $2 of file $1
wait_after() { # file line regex seconds
  n=$(( ${4:-5} * 10 * SLACK ))
  while [ "$n" -gt 0 ]; do
    tail -n +$(($2 + 1)) "$1" 2>/dev/null | grep -Eq -e "$3" && return 0
    sleep 0.1; n=$((n - 1))
  done
  return 1
}

# poll a command until it succeeds: wait_until seconds command...
wait_until() {
  n=$(( $1 * 10 * SLACK )); shift
  while [ "$n" -gt 0 ]; do
    "$@" >/dev/null 2>&1 && return 0
    sleep 0.1; n=$((n - 1))
  done
  return 1
}
# the distinct distances among the guidance lines of the log, and the lines themselves
guidance_lines_ge() { [ "$(count "$LOG" '^show_drawing d=1 a=0 ')" -ge "$1" ]; }
distances_ge() { [ "$(grep '^show_drawing d=1 a=0 ' "$LOG" | grep -o 'text1="[^"]*"' | sort -u | wc -l)" -ge "$1" ]; }
# the number of lines for the HUD has not moved for $1 tenths of a second
hud_quiet() {
  q=$1; last=$(count "$LOG" ' d=1( |$)'); same=0
  while [ "$same" -lt "$q" ]; do
    sleep 0.1
    now=$(count "$LOG" ' d=1( |$)')
    if [ "$now" = "$last" ]; then same=$((same + 1)); else same=0; last=$now; fi
  done
}

new_env() { # scenario name
  D=$T/$1
  mkdir -p "$D/shm" "$D/home/prefs"
  : > "$D/home/prefs/keep"          # the service stays up with no session
  CHS_PORT=$("$T/bin/freeport") || { echo "no free port"; exit 1; }
  CHS_SHM_DIR=$D/shm
  CLUSTERHUD_HOME=$D/home
  export CHS_PORT CHS_SHM_DIR CLUSTERHUD_HOME
  LOG=$CHS_SHM_DIR/clusterhud-null.log
  echo "== $1 (port $CHS_PORT)"
}

start_svc() {
  "$OUT/clusterhud-svc" > "$D/svc.out" 2>&1 &
  SVC=$!; PIDS="$PIDS $SVC"
  if wait_for "$LOG" '^open ' 5; then pass "service up"; else fail "service up (no open line in null log)"; fi
}

stop_proc() { # pid: ask, then insist
  kill -TERM "$1" 2>/dev/null
  n=$((100 * SLACK / 2))
  while [ $n -gt 0 ] && kill -0 "$1" 2>/dev/null; do sleep 0.1; n=$((n - 1)); done
  kill -9 "$1" 2>/dev/null
  wait "$1" 2>/dev/null
}

start_nav() { # name [extra args]; sets NAV_PID and NAV_OUT
  nm=$1; shift
  NAV_OUT=$D/$nm.out
  "$OUT/demo_nav" --app "$nm" --loops 0 --step-ms 100 "$@" > "$NAV_OUT" 2>&1 &
  NAV_PID=$!; PIDS="$PIDS $NAV_PID"
}

end_scenario() {
  for p in $PIDS; do kill -9 "$p" 2>/dev/null; wait "$p" 2>/dev/null; done
  PIDS=""
}

# ---- (a) demo_nav alone ------------------------------------------------------

scenario_a() {
  new_env a; start_svc
  start_nav nav-a; NA=$NAV_OUT; P=$NAV_PID
  check "nav gets OWNED on the HUD" wait_for "$NA" '^EV OWNED d=1 a=0' 5
  check "null log has a drawing for the HUD" wait_for "$LOG" '^show_drawing d=1 a=0 ' 5
  check "the drawing has polygons" wait_for "$LOG" '^show_drawing d=1 a=0 polys=[1-9]' 5
  check "guidance repeats while the distance counts down" wait_until 10 guidance_lines_ge 3
  check "the distance changes between lines" wait_until 10 distances_ge 2
  check "road text arrives" grep -q 'text0="Main St"' "$LOG"
  check "nothing shown on the cluster (profile has no guidance there)" test "$(count "$LOG" '^show_(drawing|guidance) d=0 ')" -eq 0
  stop_proc "$P"
  check "the area is cleared when the app leaves" wait_for "$LOG" '^clear d=1 a=0' 8
  end_scenario
}

# ---- (b) nav + gauge ----------------------------------------------------------

scenario_b() {
  new_env b; start_svc
  start_nav nav-b; NB=$NAV_OUT
  "$OUT/demo_gauge" --app gauge-b --step-ms 100 > "$D/gauge.out" 2>&1 &
  G=$!; PIDS="$PIDS $G"
  check "nav OWNED in GUIDANCE" wait_for "$NB" '^EV OWNED d=1 a=0' 5
  check "gauge OWNED in SIDE" wait_for "$D/gauge.out" '^EV OWNED d=1 a=1' 5
  check "a drawing on the HUD GUIDANCE area" wait_for "$LOG" '^show_drawing d=1 a=0 ' 5
  check "a drawing on the HUD SIDE area" wait_for "$LOG" '^show_drawing d=1 a=1 ' 5
  check "the gauge drawing is text lines only (the SIDE area has no size)" wait_for "$LOG" '^show_drawing d=1 a=1 polys=0 ' 5
  check "Oil and Boost are in the frame texts of the SIDE drawing" wait_for "$LOG" '^show_drawing d=1 a=1 .*text3="Oil .*text4="Boost ' 5
  check "gauge texts never reach the GUIDANCE area" test "$(grep '^show_drawing d=1 a=0 ' "$LOG" | grep -c 'Oil')" -eq 0
  stop_proc "$G"; stop_proc "$NAV_PID"
  end_scenario
}

# ---- (c) two navs, user order ----------------------------------------------------

scenario_c() {
  new_env c
  echo "nav-a" > "$CLUSTERHUD_HOME/prefs/order_hud_guidance"
  start_svc
  start_nav nav-b; NB=$NAV_OUT; PB=$NAV_PID
  check "nav-b (unlisted) is OWNED while alone" wait_for "$NB" '^EV OWNED d=1 a=0' 5
  start_nav nav-a; NA=$NAV_OUT; PA=$NAV_PID
  check "nav-a (listed) is OWNED" wait_for "$NA" '^EV OWNED d=1 a=0' 5
  check "nav-b is PREEMPTED by nav-a" wait_for "$NB" '^EV PREEMPTED d=1 a=0 .*app=nav-a' 5
  stop_proc "$PA"
  check "nav-b is RESUMED when nav-a exits" wait_for "$NB" '^EV RESUMED d=1 a=0' 5
  stop_proc "$PB"
  end_scenario
}

# ---- (d) factory output ---------------------------------------------------------

scenario_d() {
  new_env d; start_svc
  start_nav nav-d; ND=$NAV_OUT
  check "OWNED before factory" wait_for "$ND" '^EV OWNED d=1 a=0' 5
  check "the picture is up before BMW takes the display" wait_until 10 guidance_lines_ge 2
  echo hud > "$CHS_SHM_DIR/clusterhud-null-factory"
  check "FACTORY begin event" wait_for "$ND" '^EV FACTORY d=1 a=[0-9]+ detail=1' 5
  hud_quiet 5          # whatever was already on its way has been logged
  before=$(count "$LOG" ' d=1( |$)')
  sleep 1.5            # the demo sends every 100 ms: if anything got through it shows here
  after=$(count "$LOG" ' d=1( |$)')
  check "no HUD call reaches the back end while BMW holds the display ($before -> $after)" test "$before" = "$after"
  L=$(lines "$LOG")
  rm -f "$CHS_SHM_DIR/clusterhud-null-factory"
  check "FACTORY end event" wait_for "$ND" '^EV FACTORY d=1 a=[0-9]+ detail=0' 5
  check "forget after factory" wait_after "$LOG" "$L" '^forget d=1' 5
  check "guidance redrawn after factory" wait_after "$LOG" "$L" '^show_drawing d=1 a=0 ' 5
  check "RESUMED after factory" wait_for "$ND" '^EV RESUMED d=1' 5
  stop_proc "$NAV_PID"
  end_scenario
}

# ---- (e) service killed and restarted -------------------------------------------

scenario_e() {
  new_env e; start_svc; OLD=$SVC
  start_nav nav-e; NE=$NAV_OUT
  check "OWNED before the kill" wait_for "$NE" '^EV OWNED d=1 a=0' 5
  kill -9 "$OLD"; wait "$OLD" 2>/dev/null
  sleep 1.3          # the epoch is the start time in seconds: make it differ
  L=$(lines "$LOG")
  "$OUT/clusterhud-svc" > "$D/svc2.out" 2>&1 &
  PIDS="$PIDS $!"
  check "second service up" wait_after "$LOG" "$L" '^open ' 5
  check "client reports RESTARTED" wait_for "$NE" '^EV RESTARTED' 15
  check "picture redrawn after restart" wait_after "$LOG" "$L" '^show_drawing d=1 a=0 ' 10
  owned_twice() { [ "$(count "$NE" '^EV OWNED d=1 a=0')" -ge 2 ]; }
  check "owner reported again after restart" wait_until 10 owned_twice
  end_scenario
}

# ---- (f) capabilities -------------------------------------------------------------

scenario_f() {
  new_env f; start_svc
  if [ -x "$OUT/chs_caps" ]; then
    "$OUT/chs_caps" > "$D/chs_caps.out" 2>&1
    check "chs_caps prints the family" grep -q 'mini-f5x-hud' "$D/chs_caps.out"
  else
    SKIPPED="$SKIPPED f:chs_caps-tool(tools/chs_caps.c not built)"
    echo "  skip chs_caps (not built)"
  fi
  "$T/bin/e2e_client" caps > "$D/caps1.out" 2>&1
  check "caps: family mini-f5x-hud" grep -q '^family=mini-f5x-hud' "$D/caps1.out"
  check "caps: HUD available at first" grep -q '^hud installed=1 allowed=1 available=1' "$D/caps1.out"
  echo hud > "$CHS_SHM_DIR/clusterhud-null-off"
  ok=0; i=0
  while [ $i -lt $((20 * SLACK)) ]; do
    "$T/bin/e2e_client" caps > "$D/caps2.out" 2>&1
    if grep -q '^hud installed=1 allowed=1 available=0' "$D/caps2.out"; then ok=1; break; fi
    sleep 0.3; i=$((i + 1))
  done
  check "caps: HUD installed and allowed but not available with clusterhud-null-off=hud" test $ok = 1
  check "caps: HUD guidance area not available either" grep -q '^hud.guidance installed=[0-9]* allowed=[0-9]* available=0' "$D/caps2.out"
  if [ -x "$OUT/chs_caps" ]; then
    "$OUT/chs_caps" > "$D/chs_caps2.out" 2>&1
    check "chs_caps shows the HUD as not available" grep -Eq '^hud: installed 1 allowed 1 available 0' "$D/chs_caps2.out"
  fi
  end_scenario
}

# ---- (g) bitmaps against the profile's boxes ----------------------------------------

scenario_g() {
  new_env g; start_svc
  "$T/bin/e2e_client" bitmap > "$D/bmp.out" 2>&1
  cat "$D/bmp.out" | sed 's/^/    | /'
  check "claim accepted" grep -q '^claim rc=0' "$D/bmp.out"
  pr=$(grep '^probe nominal=' "$D/bmp.out")
  nom=$(echo "$pr" | sed 's/.*nominal=\([^ ]*\).*/\1/')
  ext=$(echo "$pr" | sed 's/.*extended=\([^ ]*\).*/\1/')
  xmin=$(echo "$pr" | sed 's/.* x_min=\([-0-9]*\).*/\1/')
  nw=$(echo "$nom" | cut -d, -f3)
  check "probe answered with figures" test -n "$pr"
  check "picture in the nominal box: OK" grep -q '^nominal rc=0 ' "$D/bmp.out"
  check "picture in the extended box with CHS_BMP_EXTENDED: OK" grep -q '^extended rc=0 ' "$D/bmp.out"
  check "one pixel beyond the origin range: TOO_BIG, limit X = $xmin" grep -q "^beyond_x rc=-7 limit=3:$xmin:$((xmin - 1))\$" "$D/bmp.out"
  check "one pixel wider than nominal: TOO_BIG, limit WIDTH = $nw" grep -q "^wide rc=-7 limit=1:$nw:$((nw + 1))\$" "$D/bmp.out"
  nx=$(echo "$nom" | cut -d, -f1); ny=$(echo "$nom" | cut -d, -f2); nh=$(echo "$nom" | cut -d, -f4)
  ex=$(echo "$ext" | cut -d, -f1); ey=$(echo "$ext" | cut -d, -f2); ew=$(echo "$ext" | cut -d, -f3); eh=$(echo "$ext" | cut -d, -f4)
  check "back end got the nominal picture" grep -q "^show_bitmap d=1 a=2 x=$nx y=$ny w=$nw h=$nh flags=[0-9][0-9]* bytes=[0-9][0-9]* ext=0 colours=0\$" "$LOG"
  check "back end got the extended picture" grep -q "^show_bitmap d=1 a=2 x=$ex y=$ey w=$ew h=$eh flags=[0-9][0-9]* bytes=[0-9][0-9]* ext=1 colours=64\$" "$LOG"
  check "back end never got the picture beyond the limit" test "$(count "$LOG" "^show_bitmap d=1 a=2 x=$((xmin - 1)) ")" -eq 0
  end_scenario
}

# ---- (h) drawings: fitted, refused with the limit ---------------------------------------

scenario_h() {
  new_env h
  CHS_NULL_DRAW_POLYS=3; export CHS_NULL_DRAW_POLYS
  start_svc
  "$T/bin/e2e_client" draw > "$D/draw.out" 2>&1
  unset CHS_NULL_DRAW_POLYS
  sed 's/^/    | /' "$D/draw.out"
  check "claim accepted" grep -q '^claim rc=0' "$D/draw.out"
  check "a drawing inside the box is accepted" grep -q '^fits rc=0 ' "$D/draw.out"
  check "back end got it, with its road text" grep -q '^show_drawing d=1 a=0 polys=1 .*text0="Fits Street"' "$LOG"
  check "a point outside the box: TOO_BIG, limit X or Y" grep -Eq '^outside rc=-7 limit=[34]:' "$D/draw.out"
  check "too many polygons for the back end: TOO_BIG, limit POLYS = 3" grep -q '^toomany rc=-7 limit=9:3:8$' "$D/draw.out"
  check "a text line the area lacks: UNSUPPORTED" grep -q '^noline rc=-4 ' "$D/draw.out"
  check "refused drawings never reach the back end" test "$(count "$LOG" '^show_drawing .*polys=8 ')" -eq 0
  check "the next fitting drawing is shown" wait_for "$LOG" '^show_drawing d=1 a=0 polys=1 .*text0="Last Fit"' 5
  end_scenario
}

# ---- (i) a drawing sent once is resent by the library after a service restart ---------------

scenario_i() {
  new_env i; start_svc; OLD=$SVC
  "$T/bin/e2e_client" hold 14 > "$D/hold.out" 2>&1 &
  H=$!; PIDS="$PIDS $H"
  check "the drawing is shown" wait_for "$LOG" '^show_drawing d=1 a=0 .*text0="Held Street"' 5
  kill -9 "$OLD"; wait "$OLD" 2>/dev/null
  sleep 1.3
  L=$(lines "$LOG")
  "$OUT/clusterhud-svc" > "$D/svc2.out" 2>&1 &
  PIDS="$PIDS $!"
  check "second service up" wait_after "$LOG" "$L" '^open ' 5
  check "the one drawing is shown again, the app sent it once" wait_after "$LOG" "$L" '^show_drawing d=1 a=0 .*text0="Held Street"' 15
  check "client saw RESTARTED" wait_for "$D/hold.out" '^EV ' 15
  end_scenario
}

# ---- (j) a SOME/IP-like family: guidance data shown, drawings refused ------------------------

scenario_j() {
  new_env j
  CHS_NULL_FAMILY=g30-high; export CHS_NULL_FAMILY
  start_svc
  start_nav nav-j; NJ=$NAV_OUT
  check "nav is OWNED on the HUD" wait_for "$NJ" '^EV OWNED d=1 a=0' 5
  check "the back end gets guidance data" wait_for "$LOG" '^show_guidance d=1 ' 5
  check "no drawing ever reaches it" test "$(count "$LOG" '^show_drawing ')" -eq 0
  "$T/bin/e2e_client" draw > "$D/draw.out" 2>&1
  check "a drawing is refused (UNSUPPORTED)" grep -q '^fits rc=-4 ' "$D/draw.out"
  check "still no drawing at the back end" test "$(count "$LOG" '^show_drawing ')" -eq 0
  unset CHS_NULL_FAMILY
  end_scenario
}

# ---- (k) tones in the null log, day / night, the pid file and SIGTERM ----------------------------------------------------

scenario_k() {
  new_env k; start_svc
  PIDF=$CHS_SHM_DIR/clusterhud-pid
  check "the pid file holds the service's pid" wait_until 5 test "$(cat "$PIDF" 2>/dev/null)" = "$SVC"
  start_nav nav-k; NK=$NAV_OUT
  check "nav OWNED on the HUD" wait_for "$NK" '^EV OWNED d=1 a=0' 5
  check "the drawing line keeps its fields in order, tones after them" \
    wait_for "$LOG" '^show_drawing d=1 a=0 polys=[0-9]+ .*text0="[^"]*".* bar=[0-9]+ urgent=[0-9]+ tones=R[0-9]+C[0-9]+E[0-9]+X[0-9]+' 5
  check "each polygon's tone and palette index (MINI HUD: route 4)" wait_for "$LOG" '^show_drawing d=1 a=0 .* each=R4' 5
  L=$(lines "$NK")
  echo night > "$CHS_SHM_DIR/clusterhud-null-night"
  check "night: the back end logs it" wait_for "$LOG" '^night night' 5
  check "night: apps get CAPS_CHANGED" wait_after "$NK" "$L" '^EV CAPS_CHANGED' 5
  L=$(lines "$LOG")
  kill -TERM "$SVC"
  check "SIGTERM: the picture is cleared" wait_after "$LOG" "$L" '^clear d=1 a=0' 5
  check "SIGTERM: the back end is closed" wait_after "$LOG" "$L" '^close' 5
  gone() { ! kill -0 "$SVC" 2>/dev/null; }
  check "SIGTERM: the service has ended" wait_until 5 gone
  check "SIGTERM: the pid file is gone" test ! -e "$PIDF"
  end_scenario
}

# ---- (l) factory signs forwarded by the HMI plugin (CHS_M_SEEN), with the real MOST back end ------------------------------
# The MINI F54 over DSI (2026-12-09): the service's own client never sees BMW's navigation draw; the HMI plugin forwards what it
# sees. Here the service is built with the MOST back end (WITH=most), its link (link_udp.c) talks to most_port, which only logs
# the calls; the family is fixed (mini-f5x-hud, type 0). BMW's navigation is one SEEN datagram: the cluster's answers to four
# of its picture calls, which is what the HMI sees of it.

scenario_l() {
  new_env l
  B=$T/most-build
  if ! make -C "$ROOT" OUT="$B" WITH=most "$B/clusterhud-svc" > "$D/make.out" 2>&1; then
    SKIPPED="$SKIPPED l(no WITH=most build)"; echo "  skip (make WITH=most failed: $D/make.out)"; return
  fi
  echo mini-f5x-hud > "$CLUSTERHUD_HOME/prefs/family"
  echo 0 > "$CLUSTERHUD_HOME/prefs/most_tx"
  echo 2 > "$CLUSTERHUD_HOME/prefs/log"
  CALLS=$D/calls.log; : > "$CALLS"
  "$T/bin/most_port" listen "$D/most.port" "$CALLS" &
  P=$!; PIDS="$PIDS $P"
  wait_until 5 test -s "$D/most.port" || { fail "most_port up"; end_scenario; return; }
  CHS_MOST_UDP=127.0.0.1:$(cat "$D/most.port") "$B/clusterhud-svc" > "$D/svc.out" 2>&1 &
  SVC=$!; PIDS="$PIDS $SVC"
  check "service up with the MOST back end" wait_for "$CHS_SHM_DIR/clusterhud.log" 'core: back end most-hudterm open' 5
  start_nav nav-l --step-ms 200; NL=$NAV_OUT
  check "nav OWNED on the HUD" wait_for "$NL" '^EV OWNED d=1 a=0' 5
  check "the picture goes out on the MOST port" wait_for "$CALLS" '^call 21d' 5
  "$T/bin/most_port" seen "$CHS_PORT" 220 21d 21d 20e
  check "FACTORY begin event from the forwarded burst" wait_for "$NL" '^EV FACTORY d=1 a=[0-9]+ detail=1' 5
  check "the service logs the SEEN records" grep -q 'MOST messages from another process (SEEN)' "$CHS_SHM_DIR/clusterhud.log"
  sleep 1              # what was on its way when the burst came
  before=$(lines "$CALLS")
  sleep 2              # the demo sends every 200 ms: anything that got through shows here
  check "no call on the MOST port while BMW holds the HUD ($before -> $(lines "$CALLS"))" test "$before" = "$(lines "$CALLS")"
  check "FACTORY end event 5 s after the last forwarded call" wait_for "$NL" '^EV FACTORY d=1 a=[0-9]+ detail=0' 6
  check "RESUMED after factory" wait_for "$NL" '^EV RESUMED d=1 a=0' 5
  check "the picture is drawn again" wait_after "$CALLS" "$before" '^call 21d' 5
  stop_proc "$NAV_PID"
  end_scenario
}

for s in a b c d e f g h i j k l; do
  case "${E2E_ONLY:-$s}" in *"$s"*) scenario_$s ;; esac
done

echo
echo "e2e: $PASSES checks passed, $FAILS failed${SKIPPED:+, skipped:$SKIPPED}"
[ "$FAILS" -eq 0 ]
