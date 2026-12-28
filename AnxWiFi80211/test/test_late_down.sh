#!/bin/bash
# The controller's own link code, taken out of the source: a join that begins before the card has said that the old link is down.
# SPDX-License-Identifier: BSD-3-Clause      test_late_down.sh FOLDER-FOR-THE-PROGRAM [COMPILER FLAGS]
set -e; cd "$(dirname "$0")"; t=$1; shift
s=${SRC:-../src/AnxWiFiController.cpp}
body() { awk -v f="$1" 'index($0, f) == 1 {on=1} on {print} on && /^}/ {n++; exit} END {exit !n}' "$s"; }
{ body 'void AnxWiFiController::joinBegins('; body 'void AnxWiFiController::onLink('; } > "$t/late_down.inc"
[ "$(grep -c '^	joinBegins();' "$s")" = 2 ]; [ "$(grep -c 'phase = kJoining;' "$s")" = 1 ]	# macOS's join and the test hook's
${CXX:-clang++} -std=gnu++17 -Wall -Werror "$@" -I"$t" test_late_down.cpp -o "$t/test_late_down"
"$t/test_late_down"
