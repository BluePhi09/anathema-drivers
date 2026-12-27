#!/bin/bash
# The interface's and the controller's own stop code, taken out of the sources, against a base class that may be stopped only once
# (a second stop of IO80211InfraInterface is a kernel panic in macOS 27.3). SPDX-License-Identifier: BSD-3-Clause
# test_iface_stop.sh FOLDER-FOR-THE-PROGRAM [COMPILER FLAGS]
set -e; cd "$(dirname "$0")"; t=$1; shift
body() { awk -v f="$2" 'index($0, f) == 1 {on=1} on {print} on && /^}/ {n++; exit} END {exit !n}' "$1"; }
{ body ../src/AnxStaInterface.cpp 'void AnxStaInterface::stop('; body ${ISRC:-../src/AnxStaInterface.cpp} 'void AnxStaInterface::postNow('; body ../src/AnxWiFiController.cpp 'IOReturn AnxWiFiController::quietGated('; body ../src/AnxWiFiController.cpp 'void AnxWiFiController::teardown('; } > "$t/iface_stop.inc"
started=$(grep -c '^	baseStarted = true;' ../src/AnxStaInterface.cpp || true)
${CXX:-clang++} -std=gnu++17 -Wall -Werror -DBASE_STARTED="$started" "$@" -I"$t" test_iface_stop.cpp -o "$t/test_iface_stop"
"$t/test_iface_stop"
