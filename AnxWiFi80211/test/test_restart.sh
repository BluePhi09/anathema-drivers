#!/bin/bash
# The controller's own restart code, taken out of the source, over a card that fails in all the ways a card may.
# SPDX-License-Identifier: BSD-3-Clause      test_restart.sh FOLDER-FOR-THE-PROGRAM [COMPILER FLAGS]
set -e; cd "$(dirname "$0")"; t=$1; shift
body() { awk -v f="$1" 'index($0, f) == 1 {on=1} on {print} on && /^}/ {n++; exit} END {exit !n}' "${SRC:-../src/AnxWiFiController.cpp}"; }
{ body 'void AnxWiFiController::restartLater('; body 'void AnxWiFiController::startFailed('; body 'void AnxWiFiController::restartTick('; } > "$t/restart.inc"
grep -q 'case kEvqFatal:.*restartLater(s->a != kWiFiErrSlept)' ../src/AnxWiFiController.cpp
${CXX:-clang++} -std=gnu++17 -Wall -Werror "$@" -I"$t" test_restart.cpp -o "$t/test_restart"
"$t/test_restart"
