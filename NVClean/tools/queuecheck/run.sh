#!/bin/bash
# queuecheck: the driver's own work queue code against threads. usage: run.sh <output folder>
# SPDX-License-Identifier: MIT
set -euo pipefail
T=$(cd "$(dirname "$0")" && pwd)
O=$1/queuecheck
mkdir -p "$O"
awk '/^\/\* ---- work queues/ { p = 1 } /^\/\* ---- PCI and I\/O/ { p = 0 } p' "$T/../../src/nvos/os.c" > "$O/parts.inc"
grep -q nvc_work_queue_destroy "$O/parts.inc"
cc -g -O1 -Wall -pthread -fsanitize=address,undefined -fno-sanitize-recover=undefined -I"$O" -o "$O/queuecheck" "$T/queuecheck.c"
ASAN_OPTIONS=detect_leaks=0 "$O/queuecheck"
