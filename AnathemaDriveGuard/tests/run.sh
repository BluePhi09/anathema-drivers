#!/bin/bash
# The guard's host tests: the marks (test.cpp), the guard itself (guard_test.cpp), and the same with one mistake at a time, which has
# to be noticed. CXX: the compiler. SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
export ASAN_OPTIONS=detect_leaks=0              # the made-up drives stay until the end
LOW="nice -n 39"; command -v chrt >/dev/null && LOW="$LOW chrt -b 0"
build() { $LOW ${CXX:-clang++} -std=gnu++17 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -g "$@"; }
build -o "$T/marks" ../test.cpp; TMPDIR=$T $LOW "$T/marks"
build -Ifake -o "$T/guard" guard_test.cpp; $LOW "$T/guard"

# NAME, FILE, SED: the file with that change must make guard_test.cpp fail (not crash, and not stay as it was)
n=0
mistake() {
  mkdir -p "$T/src"; cp ../AnathemaDriveGuard.cpp ../guard.h ../raid_marks.h "$T/src/"
  sed -E "$3" "../$2" > "$T/src/$2"
  ! cmp -s "../$2" "$T/src/$2" || { echo "mistake '$1' changes nothing: adapt it to the source" >&2; exit 1; }
  build -w -Ifake "-DGUARD=\"$T/src/AnathemaDriveGuard.cpp\"" -o "$T/wrong" guard_test.cpp
  rc=0; $LOW "$T/wrong" > "$T/out" 2>&1 || rc=$?
  [ $rc = 1 ] && grep -q '^FAIL' "$T/out" || { [ "${4:-}" = crash ] && [ $rc != 0 ]; } || { echo "NOT NOTICED (exit $rc): $1" >&2; tail -5 "$T/out" >&2; exit 1; }
  n=$((n + 1))
}
C=AnathemaDriveGuard.cpp
mistake "never locks a drive" $C 's/\{ lockDrive\(drive\); w->release\(\); \}/w->release();/'
mistake "the start drive isn't spared" $C '/^static void settle/,/^}/s/^\tspareStartDrive\(\);//'
mistake "partitions that come later stay writable" $C 's/\{ lockOne\(media\); o->release\(\); \}/o->release();/'
mistake "says read-only, and isn't" $C 's/^\tm->\*Writable::flag\(\) = false;//'
mistake "a drive that reports changed parameters becomes writable" $C 's/OSDynamicCast\(IOMedia, drive\)\) lockDrive\(m\);/OSDynamicCast(IOMedia, drive)) (void)m;/'
mistake "watches a drive once more each time" $C 's/^\tif \(before\) before->release\(\);/\tif (0) {}/'
mistake "a drive that can't be read is an ordinary one" $C 's/failed \? kUnread : nullptr;/nullptr;/'
mistake "a start drive that can't be read" $C 's/^\t\t\tif \(known\) settle\(media\);/\t\t\tlockDrive(media);/'
mistake "one failed read locks a drive found fine" $C 's/if \(OSObject \*o = media->copyProperty\(kFine\)\) \{/if (OSObject *o = nullptr) {/'
mistake "one try only" $C 's/TRIES = 3/TRIES = 1/'
mistake "a stick with one block too many is locked" $C 's/dead == size - block\)/false)/'
mistake "removable drives aren't looked at" $C 's/if \(m->isEjectable\(\) \&\& !m->isWritable\(\)\)/if (m->isEjectable())/'
mistake "disk images are looked at" $C 's/^\treturn file;/\treturn false;/'
mistake "asks a broken drive again and again" $C 's/if \(dead != ~0ull \|\| /if (/'
mistake "andriveguard's serial numbers don't count" $C 's/if \(serialListed\(gArgument, serial\)\)/if (false)/'
mistake "one serial number frees every drive" $C 's/if \(serialListed\(gArgument, serial\)\)/if (true)/'
mistake "no list, no kernel" $C 's/early \&\& early->setObject/early->setObject/' crash
mistake "no lock, no kernel" $C 's/^\t\t\tif \(!gLock\) return nullptr;//' crash
mistake "Intel's mark one sector off" raid_marks.h 's/MARK\(2, 0, "496e74656c/MARK(3, 0, "496e74656c/'
echo "$n deliberate mistakes, all noticed"
