#!/bin/bash
# The controller's own way with the station address, taken out of the source, over a card that is busy at times.
# SPDX-License-Identifier: BSD-3-Clause      test_station_mac.sh FOLDER-FOR-THE-PROGRAM [COMPILER FLAGS]
set -e; cd "$(dirname "$0")"; t=$1; shift; s=${SRC:-../src/AnxWiFiController.cpp}
body() { awk -v f="$1" 'index($0, f) == 1 {on=1} on {print} on && /^}/ {n++; exit} END {exit !n}' "$s"; }
{ body 'IOReturn AnxWiFiController::setStationMac('; body 'int AnxWiFiController::giveStationMac('; } > "$t/station_mac.inc"
# asked for before every join, and before a scan
body 'IOReturn AnxWiFiController::reqAssociate(' | awk '/giveStationMac\(\)/ {g=1} /be->join\(/ {exit !g}'
# a join given up there leaves no key or password on the stack
body 'IOReturn AnxWiFiController::reqAssociate(' | awk '/giveStationMac\(\)/ {g=1} g && /anxWipe\(p\./ {n++} g && /return/ {exit n != 2}'
body 'IOReturn AnxWiFiController::reqScan(' | awk '/stationMac.give\(be\)/ {g=1} /be->startScan\(/ {exit !g}'
${CXX:-clang++} -std=gnu++17 -Wall -Werror "$@" -I"$t" test_station_mac.cpp -o "$t/test_station_mac"
"$t/test_station_mac"
