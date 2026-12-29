#!/bin/bash
# Every test of this folder that runs on a Linux x86_64 host; CI runs this (.github/workflows/radeon.yml).
#   AnathemaRadeon/tests/run.sh SRC OUT     SRC: filled by fetch_sources.sh
# Needs clang and llvm-nm, llvm-objdump, llvm-objcopy, llvm-symbolizer on PATH. env CC, CXX, JOBS.
# Not run here: cez_mac.c (the pretend chip's programs inside macOS, against the built kext) and the QEMU device
# that uses cez.c and cez_cp.c (tests/cez/README.md).
set -euo pipefail
src=$(cd "${1:?usage: run.sh SRC OUT}" && pwd)
mkdir -p "${2:?usage: run.sh SRC OUT}"
out=$(cd "$2" && pwd)
T=$(cd "$(dirname "$0")" && pwd)
R=$(dirname "$T")
CC=${CC:-clang} CXX=${CXX:-clang++}
export JOBS=${JOBS:-$(nproc)} DRMKMOD=$src/drm-kmod FBSD_SYS=$src/freebsd-src/sys
export UBSAN_OPTIONS=print_stacktrace=1
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all -g"

echo "== rules of single files"
cd "$T"
for t in screens_test gate_rules smu_rules; do
  $CC -Wall -Werror $SAN -pthread -I"$R" -o "$out/$t" $t.c
  "$out/$t"
done
for t in test_edp_aux test_radeon_bl; do
  $CXX -std=gnu++17 -Wall -Werror $SAN -o "$out/$t" $t.cpp
  "$out/$t"
done
$CC -Wall -Werror $SAN -I"$R/user" -pthread -o "$out/andrm_test" andrm_test.c "$R/user/andrm.c"
"$out/andrm_test"

echo "== the layer's self-tests"
python3 -I "$R/build.py" --host-test "$out/layer"

echo "== amdgpu on the pretend Cezanne"
python3 -I "$R/build.py" --chip-test "$out/chip"

# one run of the program: log name, then settings and arguments
cez() {
  local n=$1
  shift
  if env XB_FIRMWARE_DIR="$src/linux-firmware" radeontrace=0 radeonapps=1 "$@" >"$out/$n.log" 2>&1; then
    echo "ok      $n"
  else
    echo "FAILED  $n"
    touch "$out/$n.failed"
  fi
}
ulimit -c 0
rm -f "$out"/*.failed
P=$out/chip/cez
runs=()
start() {
  while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n || true; done
  cez "$@" &
  runs+=("$1")
}
for s in discovery selftest; do start $s "$P" $s; done
for t in prog spaces compute register stray again reggfx regcomp straygfx straycomp alias closed length endless stubborn stuck double queue lost exit hog brim; do
  start $t "$P" sdma $t
done
start noreport radeonprivint=0 "$P" sdma reggfx
for t in fuzz work; do start $t CEZ_SEED=1 CEZ_CALLS=2000 "$P" sdma $t; done
wait
# the log tells work a closed program left behind (stopped on purpose) from a job that hung; amdgpu's own line calls both "timeout"
says() { # LOG with|without TEXT
  if grep -q "$3" "$out/$1.log"; then [ "$2" = with ]; else [ "$2" = without ]; fi || { echo "$1.log: expected $2 '$3'" >>"$out/$1.log"; touch "$out/$1.failed"; }
}
says exit with "work left behind by process"
says exit without "a job that hung"
says endless with "a job that hung, of process"
bad=0
for n in "${runs[@]}"; do
  [ -e "$out/$n.failed" ] || continue
  bad=1
  echo "---- $n"
  tail -30 "$out/$n.log"
done
[ $bad = 0 ] || exit 1
echo "all AnathemaRadeon host tests passed (${#runs[@]} runs on the pretend chip)"
