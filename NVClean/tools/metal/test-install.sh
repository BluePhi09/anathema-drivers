#!/bin/sh
# test-install.sh: install.sh on Linux in a folder instead of a disk: installs into the folders with the build's mark, checks, takes it back, leaves another
# build's folders alone, and refuses a list without marks.
set -eu
here=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); trap 'rm -r "$T"' EXIT; R=$T/root; S=$T/stick; M=0123456789abcdef; O=fedcba9876543210
mkdir -p "$T/bin" "$S/files" "$R/System/Library/Extensions/AnathemaMetal-$O.bundle" "$R/Library/Anathema/Vulkan-$O/lib" "$R/private/var/db"
echo old > "$R/Library/Anathema/Vulkan-$O/lib/libvulkan.1.4.363.dylib"
for c in 'id:echo 0' 'chown:' 'mount:' 'sw_vers:echo 26C62' 'shasum:shift 2; exec sha256sum "$@"' 'cp:[ "$1" = -X ] && shift; exec /usr/bin/env -i /bin/cp "$@"'; do printf '#!/bin/sh\n%s\n' "${c#*:}" > "$T/bin/${c%%:*}"; done; chmod +x "$T"/bin/*
sed "s,/System/Library,$R&,g; s,/Library/Anathema/Vulkan-,$R&,g; s,/private/var/db,$R&,g" "$here/install.sh" > "$S/i"
list() { : > "$S/sums"; for x in Vulkan:lib/libvulkan.1.4.363.dylib Vulkan:lib/libvulkan_nouveau.dylib Vulkan:LICENSES/a Metal:Info.plist Metal:Frameworks/libanametal.dylib Metal:MacOS/AnathemaMetalGate; do
	f=$(basename "$x"); echo "$1 $f" > "$S/files/$f"; case $x in Vulkan:*) t=$R/Library/Anathema/Vulkan$1/${x#*:};; *) t=$R/System/Library/Extensions/AnathemaMetal$1.bundle/Contents/${x#*:};; esac
	printf '%s  files/%s %s\n' "$(sha256sum < "$S/files/$f" | cut -c1-64)" "$f" "$t" >> "$S/sums"; done; }
i() { PATH=$T/bin:$PATH METAL_FOR=26C62 sh "$S/i" "$@"; }
fail() { echo "FAIL: $*"; exit 1; }
list ''; if i > "$T/out"; then fail "a list without marks was installed"; fi; grep -q 'missing or damaged' "$T/out" || fail "wrong reason: $(cat "$T/out")"
list "-$M"; i > "$T/out" || fail "install: $(cat "$T/out")"; i check > /dev/null || fail "check"
V=$R/Library/Anathema/Vulkan-$M; [ "$(readlink "$V/lib/libvulkan.1.dylib")" = libvulkan.1.4.363.dylib ] && [ -x "$V/lib/libvulkan_nouveau.dylib" ] || fail "the loader's link"
list "-$O"; i undo > "$T/out" || fail "undo with another build's stick: $(cat "$T/out")"      # the installed list counts, not the stick's
[ ! -e "$V" ] && [ ! -e "$R/System/Library/Extensions/AnathemaMetal-$M.bundle" ] || fail "undo left something: $(find "$R" -name "*$M*")"
[ "$(cat "$R/Library/Anathema/Vulkan-$O/lib/libvulkan.1.4.363.dylib")" = old ] || fail "another build's folder was touched"
echo "install.sh: all passed"
