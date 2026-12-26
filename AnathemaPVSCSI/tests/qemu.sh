#!/bin/bash
# The driver's portable part against QEMU's own pvscsi device, without a guest (15 s). QEMU=program
set -e
cd "$(dirname "$0")"; O=$(mktemp -d "${TMPDIR:-/var/tmp}/anapv.XXXXXX"); trap 'rm -r -- "$O"' EXIT
truncate -s 1G "$O/disk.raw"
nice -n 39 chrt -b 0 ${CXX:-clang++} -std=gnu++17 -O2 -w qemu_device.cpp ../src/pvscsi.cpp -o "$O/q"
nice -n 39 chrt -b 0 timeout ${LIMIT:-90} "$O/q" "${QEMU:-qemu-system-x86_64}" "$O/disk.raw"
