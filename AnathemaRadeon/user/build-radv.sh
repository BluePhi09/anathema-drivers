#!/bin/bash
# build-radv.sh: RADV (Mesa's Vulkan driver for AMD, MIT; its own compiler ACO, no LLVM) for macOS over AnathemaRadeon.kext,
# cross-built on Linux: libdrm and libdrm_amdgpu with user/andrm.c standing for /dev/dri (patches/libdrm-anathema.patch), then
# Mesa (patches/mesa-radv-anathema.patch). Sources are fetched at pinned versions and checked; nothing of theirs is committed.
#   usage: SDK=path user/build-radv.sh
#   SDK   a whole macOS SDK (userland headers and .tbd stubs): tools/m27/kext/fetch_kernel_headers.py --full. Only read:
#         if the linker cannot read its .tbd files, the build uses a copy in OUT/sdk (tbd_for_lld.py)
#   OUT   work and output directory (default ~/m27/radv)
#   NVK   the folder NVClean/tools/nvk of this repository (default ../../NVClean/tools/nvk): its patch 0004 and package.py (the licence check, through radv_licences.py)
#   needs: clang/lld/llvm-ar 17+, meson >= 1.4, ninja, pkg-config, python3 with mako, yaml and packaging, glslangValidator >= 12.2
#   output: $OUT/anathema-radv-macos-x86_64.tar.gz       for an installer's assets folder: the driver, its manifest, the licence texts
#           $OUT/anathema-radv-test-macos-x86_64.tar.gz  the same driver with vktest and a loader that knows only RADV (unpack at / as root)
#           $OUT/SHA256SUMS
# The driver is ONE file that asks for nothing but the system's own libraries, libdrm is inside: the installer puts it into the Metal
# layer's bundle, where a second library named by its path would not be found.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
SDK=${SDK:?set SDK to a whole macOS SDK}
OUT=${OUT:-$HOME/m27/radv}
JOBS=${JOBS:-8}
NVK=${NVK:-$here/../../NVClean/tools/nvk}
PREFIX=/Library/Anathema/Vulkan
MESA=26.3.1 DRM=2.4.134
log() { printf '[%s] %s\n' "$(date +%H:%M:%S)" "$*" >&2; }
die() { log "ERROR: $*"; exit 1; }
for t in clang clang++ llvm-ar llvm-strip llvm-objdump llvm-install-name-tool meson ninja pkg-config python3 glslangValidator curl sha256sum; do
	command -v $t >/dev/null || die "missing tool: $t"
done
[ -f "$SDK/usr/lib/libSystem.tbd" ] && [ -f "$SDK/usr/include/stdio.h" ] || die "$SDK is not a whole macOS SDK"
[ -f "$NVK/package.py" ] || die "no NVClean/tools/nvk at $NVK"
python3 -c 'import mako, yaml, packaging' || die "python3 needs mako, yaml and packaging (Mesa's generators)"
mkdir -p "$OUT/dl" "$OUT/src" "$OUT/build"
# the 27.3 SDK's stubs name a CPU the linker does not know
if grep -q 'arm64e\.x1-' "$SDK/usr/lib/libSystem.tbd"; then
	[ -d "$OUT/sdk" ] || python3 "$here/tbd_for_lld.py" "$SDK" "$OUT/sdk"
	SDK=$OUT/sdk
fi

fetch() { # name url sha256
	local f=$OUT/dl/$1
	if [ ! -f "$f" ] || [ "$(sha256sum <"$f" | cut -d' ' -f1)" != "$3" ]; then
		log "fetch $1"
		curl -fsSL -o "$f.part" "$2" && mv "$f.part" "$f"
	fi
	[ "$(sha256sum <"$f" | cut -d' ' -f1)" = "$3" ] || die "$1: sha256 mismatch"
}
fetch mesa-$MESA.tar.xz https://archive.mesa3d.org/mesa-$MESA.tar.xz \
	4e4e438eac7b840a9383988cbb7c08dad8041da544b9319fc26d319fa7348961
fetch libdrm-$DRM.tar.xz https://dri.freedesktop.org/libdrm/libdrm-$DRM.tar.xz \
	ac5e74d157830eb8bee44c6a6bf3ad49774ef0dd2a72bdad74a8f20308b52a95

log "sources"
S=$OUT/src B=$OUT/build STAGE=$OUT/build/stage
rm -rf "$S/mesa-$MESA" "$S/libdrm-$DRM" "$STAGE"
tar -C "$S" -xf "$OUT/dl/mesa-$MESA.tar.xz"
tar -C "$S" -xf "$OUT/dl/libdrm-$DRM.tar.xz"
patch -d "$S/libdrm-$DRM" -p1 --forward -s <"$here/patches/libdrm-anathema.patch"
patch -d "$S/mesa-$MESA" -p1 --forward -s <"$here/patches/mesa-radv-anathema.patch"
patch -d "$S/mesa-$MESA" -p1 --forward -s <"$(ls "$NVK"/patches/0004-*.patch)"
cp "$here"/andrm.c "$here"/andrm.h "$here"/andrm_backend.h "$here"/andrm_iokit.c "$here"/AnathemaRadeonUser.h "$S/libdrm-$DRM/"

cat >"$B/darwin-x86_64.ini" <<INI
[binaries]
c = ['clang', '-target', 'x86_64-apple-macos13', '-isysroot', '$SDK']
cpp = ['clang++', '-target', 'x86_64-apple-macos13', '-isysroot', '$SDK']
objc = ['clang', '-target', 'x86_64-apple-macos13', '-isysroot', '$SDK']
c_ld = 'lld'
cpp_ld = 'lld'
objc_ld = 'lld'
ar = 'llvm-ar'
strip = 'llvm-strip'
pkg-config = 'pkg-config'
install_name_tool = 'llvm-install-name-tool'
[built-in options]
c_args = ['-ffile-prefix-map=$OUT=.']
cpp_args = ['-ffile-prefix-map=$OUT=.']
c_link_args = ['-Wl,-S', '-Wl,-adhoc_codesign', '-framework', 'IOKit', '-framework', 'CoreFoundation']
cpp_link_args = ['-Wl,-S', '-Wl,-adhoc_codesign', '-framework', 'IOKit', '-framework', 'CoreFoundation']
[properties]
sys_root = '$STAGE'
pkg_config_libdir = '$STAGE$PREFIX/lib/pkgconfig'
[host_machine]
system = 'darwin'
subsystem = 'macos'
kernel = 'xnu'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
INI

log "libdrm $DRM"
rm -rf "$B/libdrm"
meson setup "$B/libdrm" "$S/libdrm-$DRM" --cross-file "$B/darwin-x86_64.ini" --buildtype=release --prefix=$PREFIX \
	--libdir=lib -Ddefault_library=static -Damdgpu=enabled -Dintel=disabled -Dradeon=disabled -Dnouveau=disabled -Dvmwgfx=disabled \
	-Dtests=false -Dman-pages=disabled -Dvalgrind=disabled -Dcairo-tests=disabled >"$B/libdrm-setup.log" 2>&1 \
	|| { tail -20 "$B/libdrm-setup.log"; die "libdrm setup failed"; }
ninja -C "$B/libdrm" -j"$JOBS" >"$B/libdrm-build.log" 2>&1 \
	|| { grep -E "error|FAILED" "$B/libdrm-build.log" | head -30; die "libdrm build failed"; }
DESTDIR="$STAGE" meson install -C "$B/libdrm" --no-rebuild >>"$B/libdrm-build.log" 2>&1 || die "libdrm install failed"

log "Mesa $MESA (RADV)"
rm -rf "$B/mesa"
(cd "$S/mesa-$MESA" && meson setup "$B/mesa" --cross-file "$B/darwin-x86_64.ini" --buildtype=release --prefix=$PREFIX \
	-Dvulkan-drivers=amd -Dgallium-drivers= -Dplatforms= -Dglx=disabled -Degl=disabled -Dgbm=disabled \
	-Dopengl=false -Dzlib=disabled -Dshader-cache=disabled -Dgles1=disabled -Dgles2=disabled -Dllvm=disabled -Dzstd=disabled -Dxmlconfig=disabled \
	-Dexpat=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dbuild-tests=false -Dvideo-codecs= \
	-Dspirv-tools=disabled -Dtools=) >"$B/mesa-setup.log" 2>&1 || { tail -20 "$B/mesa-setup.log"; die "mesa setup failed"; }
V=src/amd/vulkan LIB=libvulkan_radeon.dylib
build() { ninja -C "$B/mesa" -j"$JOBS" $V/$LIB $V/radeon_icd.x86_64.json >"$B/mesa-build.log" 2>&1 \
	|| { grep -E "error|FAILED|undefined|>>>" "$B/mesa-build.log" | cut -c1-220 | head -30; die "mesa build failed"; }; }
rm -f "$B/nulls"
build
# a second round without the names nothing implements, which macOS would look for in every program that starts Vulkan (NVK's patch 0004)
llvm-nm -m -u "$B/mesa/$V/$LIB" | sed -n 's/.*weak external _\([A-Za-z0-9_]*\) (dynamically looked up)$/\1/p' >"$B/nulls"
[ -s "$B/nulls" ] || die "no names without an implementation: has Mesa changed?"
log "again without the $(wc -l <"$B/nulls") names nothing implements"
find "$B/mesa" -name '*entrypoints.c' -delete
VK_ENTRYPOINTS_MISSING=$B/nulls build

log "package"
D=$B/mesa/$V/$LIB
llvm-nm -m -u "$D" | grep "dynamically looked up" | head -3 | grep . && die "names are left that no library has"
llvm-objdump --macho --dylibs-used "$D" | tail -n +3 | grep -v "^[[:space:]]*/usr/lib/\|^[[:space:]]*/System/Library/" && die "it needs a library that is not the system's"
llvm-objdump --macho --private-headers "$D" | grep -q "cmd LC_CODE_SIGNATURE" || die "it is not signed"
llvm-objdump --macho --private-headers "$D" | grep -q "cmd LC_RPATH" && die "it looks for libraries on this machine's paths"
grep -a -q "$OUT" "$D" && die "a path of this machine is in it"
pack() { # folder tarball
	find "$1" -type d -exec chmod 755 {} +; find "$1" -type f ! -path '*/bin/*' ! -name '*.dylib' -exec chmod 644 {} +
	find "$1" -name '*.dylib' -exec chmod 755 {} +
	tar -C "$1" --sort=name --format=ustar --mtime=@0 --owner=0 --group=0 --numeric-owner -cf - . | gzip -n9 >"$2"
}
P=$B/pkg L=$B/pkg$PREFIX/LICENSES/radv
rm -rf "$P"; mkdir -p "$P$PREFIX/lib" "$L" "$P/usr/local/share/vulkan/icd.d"
cp "$D" "$P$PREFIX/lib/"
cp "$B/mesa/$V/radeon_icd.x86_64.json" "$P/usr/local/share/vulkan/icd.d/anathema_radv_icd.x86_64.json"
grep -q "\"$PREFIX/lib/$LIB\"" "$P/usr/local/share/vulkan/icd.d/anathema_radv_icd.x86_64.json" || die "the manifest names another place"
python3 -I "$here/radv_licences.py" "$NVK" "$B/mesa" "$S/mesa-$MESA" "$L" $V/$LIB >"$B/licences.log" || { tail -30 "$B/licences.log"; die "the licences are not in order"; }
sed -n '1,/^ \*\//p' "$S/libdrm-$DRM/amdgpu/amdgpu_device.c" >"$L/libdrm.txt"
grep -q "Permission is hereby granted" "$L/libdrm.txt" || die "no licence text of libdrm"
{ echo "RADV, Mesa's Vulkan driver for AMD's graphics chips, with libdrm inside, built for Anathema (https://anathema.summyt.net)."
  echo "Source: Mesa $MESA (https://archive.mesa3d.org) and libdrm $DRM (https://dri.freedesktop.org/libdrm) with these patches from AnathemaRadeon/user/patches and NVClean/tools/nvk/patches:"
  (cd "$here/patches" && sha256sum ./*.patch; cd "$NVK/patches" && sha256sum 0004-*.patch); } >"$L/SOURCE.txt"
pack "$P" "$OUT/anathema-radv-macos-x86_64.tar.gz"
# the test package: the test program, and libvulkan.1.dylib for programs that want the loader
T=$B/pkg-test
rm -rf "$T"; cp -a "$P" "$T"
SDK="$SDK" bash "$here/vktest/build.sh" "$T" "$S/mesa-$MESA/include"
pack "$T" "$OUT/anathema-radv-test-macos-x86_64.tar.gz"
(cd "$OUT" && sha256sum anathema-radv-macos-x86_64.tar.gz anathema-radv-test-macos-x86_64.tar.gz >SHA256SUMS)
log "done: $OUT/anathema-radv-macos-x86_64.tar.gz"
