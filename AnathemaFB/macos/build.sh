#!/bin/bash
# build.sh [OUT] : svga3dtool for macOS, on Linux. SDK = a MacOSX.sdk (its headers and .tbd lists only).
set -e; cd "$(dirname "$0")"; S=${SDK:-$HOME/m27/sdk/MacOSX.sdk}
nice -n 39 clang -target x86_64-apple-macos13 -isysroot "$S" -fuse-ld=lld -Wl,-adhoc_codesign -O1 -Wall -Wextra -o "${1:-svga3dtool}" svga3dtool.c -framework IOKit -framework CoreFoundation
