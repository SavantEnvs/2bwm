#!/usr/bin/env bash
# mayhem/build.sh — 2bwm: two AFL file-input targets that run the real 2bwm and
# hidden (sanitized, -Dmain=<name>_main) against a private Xvfb, plus the stock
# upstream build (normal flags) for mayhem/test.sh.
set -euo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH

: "${SANITIZER_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer}"
: "${DEBUG_FLAGS:=-g -gdwarf-3}"
: "${CC:=clang}" ; : "${CXX:=clang++}"
: "${MAYHEM_JOBS:=$(nproc)}"
: "${COVERAGE_FLAGS=}"
export SANITIZER_FLAGS DEBUG_FLAGS CC CXX MAYHEM_JOBS COVERAGE_FLAGS

cd "$SRC"
B="$SRC/mayhem/build"
H="$SRC/mayhem/harnesses"
mkdir -p "$B"

XCB_LIBS="-lxcb -lxcb-randr -lxcb-keysyms -lxcb-icccm -lxcb-ewmh -lxcb-xrm -lpthread"
# AFL instrumentation (Mayhem runs these as `afl: true`); the WM itself is
# compiled with the sanitizers so the fuzzed code is instrumented.
AFLCC=afl-clang-fast
FFLAGS="$SANITIZER_FLAGS $DEBUG_FLAGS -O1 -I/usr/include -I$SRC"

"$CXX" $SANITIZER_FLAGS $DEBUG_FLAGS -c "$SRC/mayhem/lsan_off.cc" -o "$B/lsan_off.o"
AFL_QUIET=1 "$AFLCC" $FFLAGS -c "$H/xfixture.c" -o "$B/xfixture.o"

# 1) 2bwm event loop driven by a second X client
AFL_QUIET=1 "$AFLCC" $FFLAGS -DTWOBWM_PATH='"/usr/local/bin/2bwm"' -Dmain=twobwm_main \
    -c "$SRC/2bwm.c" -o "$B/2bwm.o"
AFL_QUIET=1 "$AFLCC" $FFLAGS -c "$H/twobwm_x11.c" -o "$B/twobwm_x11.o"
AFL_QUIET=1 "$AFLCC" $SANITIZER_FLAGS $DEBUG_FLAGS "$B/twobwm_x11.o" "$B/2bwm.o" "$B/xfixture.o" \
    "$B/lsan_off.o" $XCB_LIBS -o "$B/twobwm_x11"

# 2) hidden over windows another client created
AFL_QUIET=1 "$AFLCC" $FFLAGS -Dmain=hidden_main -c "$SRC/hidden.c" -o "$B/hidden.o"
AFL_QUIET=1 "$AFLCC" $FFLAGS -c "$H/hidden_x11.c" -o "$B/hidden_x11.o"
AFL_QUIET=1 "$AFLCC" $SANITIZER_FLAGS $DEBUG_FLAGS "$B/hidden_x11.o" "$B/hidden.o" "$B/xfixture.o" \
    "$B/lsan_off.o" $XCB_LIBS -o "$B/hidden_x11"

# 3) upstream's own build with its normal flags (the functional oracle). Its
#    Makefile appends to CFLAGS/LDFLAGS, so pass ours through the environment.
env CFLAGS="$COVERAGE_FLAGS" LDFLAGS="$COVERAGE_FLAGS" \
    make -j"$MAYHEM_JOBS" CC="$CC" X11_INCLUDE=/usr/include 2bwm hidden
