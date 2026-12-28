#!/bin/bash
# Build one of our kexts on Linux: runs the kext's own build.sh with portable/{clang,clang++,xcrun} first in PATH,
# so the compile is LLVM clang against the SDK's Kernel.framework headers and the link is anathema-kextld.
#
# usage: portable/build.sh [KEXT_SOURCE_DIR]     (default: the current directory; build.sh writes Name.kext there)
#   SDK      the SDK root fetch_kernel_headers.py made (default ${WORK:-~/m27}/sdk/MacOSX.sdk)
#   KDK      the Kernel Debug Kit's folder, for the check that no name is missing (names.py)
#   KEXTLD   anathema-kextld (default: the repo's target/release build, else PATH)
set -e
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../../.." && pwd)
dir=${1:-.}
sdk=${SDK:-${WORK:-$HOME/m27}/sdk/MacOSX.sdk}
[ -d "$sdk/System/Library/Frameworks/Kernel.framework/Headers/IOKit" ] ||
	{ echo "no Kernel.framework headers under $sdk: run tools/m27/kext/fetch_kernel_headers.py" >&2; exit 1; }
kextld=${KEXTLD:-$repo/target/release/anathema-kextld}
[ -x "$kextld" ] || kextld=$(command -v anathema-kextld) ||
	{ echo "no anathema-kextld: cargo build --release -p anathema-kc" >&2; exit 1; }
real=$(PATH=$(echo "$PATH" | tr : '\n' | grep -vxF "$here" | paste -sd:) command -v clang) ||
	{ echo "no clang in PATH" >&2; exit 1; }
cd "$dir"
stamp=$(mktemp); trap 'rm -f "$stamp"' EXIT
ANATHEMA_SDK=$sdk ANATHEMA_KEXTLD=$kextld ANATHEMA_REAL_CLANG=$real ANATHEMA_REAL_CLANGXX=${real}++ PATH="$here:$PATH" bash ./build.sh
# a part that is compiled but not linked builds without a word and doesn't load in macOS. KDK: the Kernel Debug Kit's folder
found=$(find . -maxdepth 3 -name '*.kext' -newer "$stamp" -print | sort)
[ -z "$found" ] || python3 -I "$here/names.py" $found
