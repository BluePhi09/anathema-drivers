#!/bin/bash
# Host tests of the USB 1.1 driver on made-up controllers. ./run.sh [test [0|1]]; V=1 shows the driver's log.
set -e -o pipefail
cd "$(dirname "$0")"
out=${OUT:-$(mktemp -d)}
W="-std=gnu++17 -Wall -Wextra -Wno-unused-parameter -Wno-class-memaccess -Wno-unknown-warning-option"
nice -n 39 clang++ $W -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined test.cpp -o "$out/san" &
nice -n 39 clang++ $W -O2 test.cpp -o "$out/o2" &
wait %1; wait %2
ulimit -c 0
export ASAN_OPTIONS=detect_leaks=0
timeout "${LIMIT:-300}" "$out/o2" "$@"
timeout "${LIMIT:-300}" "$out/san" "$@" | tail -1
