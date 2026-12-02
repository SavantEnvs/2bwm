#!/usr/bin/env bash
#
# mayhem/test.sh — 2bwm has no upstream test suite; this runs the normal (unsanitized) 2bwm
# built by mayhem/build.sh on a private Xvfb and checks the EWMH state it publishes and how it
# reacts to desktop-switch ClientMessages (wmctrl/xdotool), including the out-of-range case
# fixed upstream in 9816784f.
# exit 0 = pass. EDIT per repo. PATCH-grade oracle: after an agent patches the source, the grader
# rebuilds (build.sh) then runs this. DELETE this file if the repo has no meaningful tests.
#
# IMPORTANT:
#  * Must assert BEHAVIOR/OUTPUT, not just exit status. The oracle has to check asserted values /
#    golden-output diffs / known-answer results — so a PATCH that "fixes" a bug by making the program
#    exit(0) (or any no-op) FAILS here. Running inputs and checking only "exit 0 / didn't crash" is
#    NOT a functional test (it's trivially reward-hackable) — use the project's real assertion suite.
#  * Do NOT build here — mayhem/build.sh already compiled the test suite (with the project's normal
#    flags). This script only RUNS the pre-built tests and reports counts. If the test runner is
#    missing, that's a build.sh bug — fail loudly rather than silently rebuilding.
#  * REQUIRED OUTPUT — a CTRF (https://ctrf.io) summary so Mayhem/the PATCH grader reads the counts:
#      - writes a CTRF JSON report to ${CTRF_REPORT:-$SRC/ctrf-report.json}, and
#      - prints a one-line `CTRF {...}` marker to stdout (same JSON, compact).
#    Only `results.summary` (with tests/passed/failed/pending/skipped/other) is required.
#    Use the emit_ctrf helper below; it computes tests = passed+failed+skipped and sets the exit
#    code (0 iff failed==0). Map your framework's output to passed/failed/skipped.
set -uo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH
: "${MAYHEM_JOBS:=$(nproc)}"   # build parallelism; env-overridable, falls back to nproc (use -j"$MAYHEM_JOBS")
cd "$SRC"

# emit_ctrf <tool> <passed> <failed> [skipped] [pending] [other]
# Writes a CTRF report (file + stdout `CTRF {...}` marker) and returns non-zero iff failed>0.
emit_ctrf() {
  local tool="$1" passed="$2" failed="$3" skipped="${4:-0}" pending="${5:-0}" other="${6:-0}"
  local tests=$(( passed + failed + skipped + pending + other ))
  cat > "${CTRF_REPORT:-$SRC/ctrf-report.json}" <<JSON
{
  "results": {
    "tool": { "name": "$tool" },
    "summary": {
      "tests": $tests,
      "passed": $passed,
      "failed": $failed,
      "pending": $pending,
      "skipped": $skipped,
      "other": $other
    }
  }
}
JSON
  printf 'CTRF {"results":{"tool":{"name":"%s"},"summary":{"tests":%d,"passed":%d,"failed":%d,"pending":%d,"skipped":%d,"other":%d}}}\n' \
    "$tool" "$tests" "$passed" "$failed" "$pending" "$skipped" "$other"
  [ "$failed" -eq 0 ]
}

[ -x ./2bwm ] || { echo "test.sh: ./2bwm missing — run mayhem/build.sh" >&2; emit_ctrf 2bwm-ewmh 0 1; exit 1; }
PASS=0; FAIL=0
check() {  # check <name> <expected> <actual>
  if [ "$2" = "$3" ]; then PASS=$((PASS+1)); echo "PASS $1";
  else FAIL=$((FAIL+1)); echo "FAIL $1: expected [$2] got [$3]"; fi
}
prop() { xprop -root "$1" 2>/dev/null | sed -n 's/^[^=]*= //p'; }

DFILE=$(mktemp); Xvfb -displayfd 1 -nolisten tcp -screen 0 1024x768x24 >"$DFILE" 2>/dev/null & XPID=$!
for _ in $(seq 100); do [ -s "$DFILE" ] && break; sleep 0.1; done
export DISPLAY=":$(head -1 "$DFILE")"; rm -f "$DFILE"
./2bwm & WM=$!
trap 'kill $WM $XPID 2>/dev/null' EXIT
for _ in $(seq 100); do [ -n "$(prop _NET_NUMBER_OF_DESKTOPS)" ] && break; sleep 0.1; done

check number_of_desktops 10 "$(prop _NET_NUMBER_OF_DESKTOPS)"
check current_desktop_initial 0 "$(prop _NET_CURRENT_DESKTOP)"
case "$(prop _NET_SUPPORTED)" in *_NET_WM_STATE_HIDDEN*) s=yes ;; *) s=no ;; esac
check supported_lists_hidden yes "$s"
wmctrl -s 3; sleep 0.3
check switch_to_3 3 "$(prop _NET_CURRENT_DESKTOP)"
xdotool set_desktop -- -1; sleep 0.3
check out_of_range_ignored 3 "$(prop _NET_CURRENT_DESKTOP)"
xdotool set_desktop 10; sleep 0.3
check desktop_10_ignored 3 "$(prop _NET_CURRENT_DESKTOP)"
wmctrl -s 7; sleep 0.3
check switch_to_7 7 "$(prop _NET_CURRENT_DESKTOP)"
kill -0 $WM 2>/dev/null && alive=yes || alive=no
check wm_still_running yes "$alive"

emit_ctrf 2bwm-ewmh "$PASS" "$FAIL"
