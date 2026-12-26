#!/bin/bash
# The controller's own restart code, taken out of the sources, on a card that starts when the test says so. SPDX-License-Identifier: BSD-3-Clause
# test_start_again.sh FOLDER-FOR-THE-PROGRAM [COMPILER FLAGS]
set -e; cd "$(dirname "$0")"; t=$1; shift
body() { awk -v f="$1" 'index($0, f) == 1 {on=1} on {print} on && /^}/ {n++; exit} END {exit !n}' ../src/AnxWiFiController.cpp; }
{ body 'void AnxWiFiController::restartLater('; body 'void AnxWiFiController::startFailed('; body 'void AnxWiFiController::restartTick('; body 'IOReturn AnxWiFiController::setPOWER('; } > "$t/start_again.inc"
${CXX:-clang++} -std=gnu++17 -Wall -Werror "$@" -I"$t" test_start_again.cpp -o "$t/test_start_again"
"$t/test_start_again"
