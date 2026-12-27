#!/bin/bash
# Who holds whom when the driver goes: the controller's own start (up to the hardware), CoreCapture, teardown and free, taken out of the
# source, against counted references. Nothing may be left, or macOS refuses to unload the kext. SPDX-License-Identifier: BSD-3-Clause
# test_unload.sh FOLDER-FOR-THE-PROGRAM [COMPILER FLAGS]; SRC, ISRC, OSRC=FILE another AnxWiFiController.cpp, AnxStaInterface.cpp, anx_sleep_open.h; test_unload.sh FOLDER mutants
# the family's own leak (the reporter) is part of the model, so the leak checker must not judge: the test counts by itself
export ASAN_OPTIONS=detect_leaks=0
set -e; cd "$(dirname "$0")"; t=$1; shift; src=${SRC:-../src/AnxWiFiController.cpp} isrc=${ISRC:-../src/AnxStaInterface.cpp} osrc=${OSRC:-../include/anx_sleep_open.h}
body() { awk -v f="$2" 'index($0, f) == 1 {on=1} on {print} on && /^}/ {n++; exit} END {exit !n}' "$1"; }
if [ "$1" = mutants ]; then
	i=0; missed=0; mkdir -p "$t/m0"
	bash ./test_unload.sh "$t/m0" -fsanitize=address,undefined || { echo "the test fails without a mutant: nothing below would mean anything"; exit 1; }
	while IFS='|' read -r what edit; do
		i=$((i + 1)); mkdir -p "$t/m$i"; v=SRC f=$src
		case $edit in I:*) v=ISRC f=$isrc ;; O:*) v=OSRC f=$osrc ;; esac; edit=${edit#[IO]:}; perl -0pe "$edit" "$f" > "$t/m$i/m.cpp"
		cmp -s "$f" "$t/m$i/m.cpp" && { echo "mutant $i changes nothing: $what"; missed=$((missed + 1)); continue; }
		if ! env $v="$t/m$i/m.cpp" bash ./test_unload.sh "$t/m$i" -fsanitize=address,undefined -Wno-unused -DBUILD_ONLY > "$t/m$i/out" 2>&1; then
			echo "mutant $i does not compile: $what"; missed=$((missed + 1)); continue; fi
		if "$t/m$i/test_unload" > "$t/m$i/out" 2>&1; then echo "MISSED $i: $what"; missed=$((missed + 1)); else echo "caught $i: $what: $(grep -am1 'unload: line\|ERROR' "$t/m$i/out" | cut -c1-110)"; fi
	done <<'M'
log pipe owned by the controller|s/(logPipe = anx_CCPipe_withOwnerNameCapacity\()bus/${1}this/
data pipe owned by the controller|s/(dataPipe = anx_CCPipe_withOwnerNameCapacity\()bus/${1}this/
pipes only stopped, not terminated|s/\ts->terminate\(\);/\t(void)s;/g
data pipe only stopped|s/\t\tletPipeGo\(bus, dataPipe\);\n//
terminated after the stop|s/(\t\tletPipeGo\(bus, dataPipe\);\n)(\t\tanx_CCPipe_stopPipe\(dataPipe\);\n)/$2$1/
data pipe not kept open|s/\t\tholdPipe\(bus, dataPipe\);/\t\t;/
log pipe not kept open|s/\t\tholdPipe\(bus, logPipe\);/\t\t;/
pipes never closed|s/\t\tbus->close\(s\);\n//
the bus takes one user only|s/for \(auto &u : user\)\n\t\tif \(forClient && !u\)/for (auto &u : user)\n\t\tif (forClient \&\& !u \&\& !user[0])/
the bus forgets no user|s/\t\t\tu = nullptr;\n//
pipe not stopped|s/\t\tanx_CCPipe_stopPipe\(logPipe\);\n//
pipes left after a failed base start|s/(start failed"\);\n)\t\tstopCoreCapture\(\);\n/$1/
pipes left after a failed set-up|s/(setup failed"\);\n)\t\tstopCoreCapture\(\);\n/$1/
pipes left by teardown|s/\n\tstopCoreCapture\(\);[^\n]*//
reporter keeps its stream|s/\tif \(reporter\)\n\t\tanx_CCFaultReporter_freeResources\(reporter\);\n//
reporter emptied before the base is done|s/\tsuper::free\(\);\n(.*?)(\tif \(reporter\)\n\t\tanx_CCFaultReporter_freeResources\(reporter\);\n)/$2\tsuper::free();\n$1/s
data pipe never started|s/dataStarted = anx_CCPipe_startPipe\(dataPipe\);/dataStarted = true;/
log stream not released|s/\tOSSafeReleaseNULL\(ls\);\n//
data pipe not released|s/\tOSSafeReleaseNULL\(dp\);\n//
wrapper not released|s/\tOSSafeReleaseNULL\(wrapper\);\n//
work queue not released|s/\tOSSafeReleaseNULL\(q\);\n//
family's pipes left as they are|s/\t\tterminatePipes\(this\);[^\n]*\n//
family's pipes ended after its stop|s/(\t\tterminatePipes\(this\);[^\n]*\n)(\t\tsuper::stop\(provider\);\n)/$2$1/
agent keeps the log stream|s/\t\t\tanx_IO80211RNGAgent_freeResources\(rng\);\n//
no wait before the family's pipes end|s/\t\tanxSleepOpen\(wq, kPipeNotifyMs \+ 200\);\n(\t\tterminatePipes)/$1/
no wait before our log pipe ends|s/\tif \(logStarted\)[^\n]*\n\t\tanxSleepOpen\(wq, kPipeNotifyMs \+ 200\);\n//
the wait is shorter than the timer|s/kPipeNotifyMs \+ 200/kPipeNotifyMs - 200/g
glue left alone|I:s/\t\twl->runAction\(emptyGlue, glue\);/\t\t(void)0;/
glue emptied with the gate open|I:s/wl->runAction\(emptyGlue, glue\)/emptyGlue(glue, 0, 0, 0, 0)/
glue taken apart before its queued stop|I:s/!anxLoopTurn\(wl\)/false/
glue reference not given back|I:s/\tglue->release\(\);\n//
sleeps with the gate closed|O:s/IOCommandGate \*gate = wl && wl->inGate\(\) \?/IOCommandGate *gate = false ?/
does not wait for the marker|O:s/\(\(IOInterruptEventSource \*\)marker\)->interruptOccurred\(nullptr, nullptr, 0\);/(void)marker;/
gate source left on the loop|O:s/\tif \(g\)\n\t\twl->removeEventSource\(gate\);\n//
log pipe released twice|s/\tOSSafeReleaseNULL\(lp\);\n/\tlp->release();\n\tOSSafeReleaseNULL(lp);\n/
M
	echo "unload mutants: $i tried, $missed missed"; exit $((missed != 0))
fi
grep -v '^#' "$osrc" > "$t/sleep_open.inc"
{ grep '^enum { kPipeNotifyMs' "$src" || true; body "$isrc" 'static IOReturn emptyGlue(' || true; body "$isrc" 'static void endGlue(' || true; body "$isrc" 'void AnxStaInterface::stop('
  body "$src" 'static void terminatePipes(' || true
  for f in 'bool AnxWiFiBus::handleOpen(' 'void AnxWiFiBus::handleClose(' 'bool AnxWiFiBus::handleIsOpen(' 'static void holdPipe(' 'static void letPipeGo('; do body "$src" "$f"; done
  body "$src" 'void AnxWiFiController::free('; body "$src" 'bool AnxWiFiController::createWorkQueue('; body "$src" 'bool AnxWiFiController::createCoreCapture('
  body "$src" 'void AnxWiFiController::stopCoreCapture(' || true
  body "$src" 'IO80211FaultReporter *AnxWiFiController::getFaultReporterFromDriver('
  body "$src" 'bool AnxWiFiController::start(' | sed '/^	evSource = IOInterruptEventSource/,$d'; printf '\treturn true;\n}\n'
  body "$src" 'IOReturn AnxWiFiController::quietGated(' || true
  body "$src" 'void AnxWiFiController::teardown('; } > "$t/unload.inc"
only=; for f in "$@"; do [ "$f" = -DBUILD_ONLY ] && only=1; done
${CXX:-clang++} -std=gnu++17 -Wall -Werror -g "$@" -I"$t" test_unload.cpp -o "$t/test_unload"
[ -n "$only" ] || "$t/test_unload"
