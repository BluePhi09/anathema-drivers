#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
args=(-std=c++17 -Wall -Wextra -Werror)
if [[ ${SANITIZE:-1} == 1 ]]; then args+=(-fsanitize=address,undefined); fi
"${CXX:-c++}" "${args[@]}" tests/profile.cpp -o "$work/profile"
"$work/profile" "$@"
mkdir -p "$work"/IOKit/{usb,pci}
touch "$work"/IOKit/{IOLib.h,pci/IOPCIDevice.h,usb/IOUSBHostDevice.h}
"${CXX:-c++}" "${args[@]}" -I"$work" tests/lifecycle.cpp -o "$work/lifecycle"
"$work/lifecycle"
python3 -B tests/test_metadata.py
python3 -B tests/test_fixture.py
