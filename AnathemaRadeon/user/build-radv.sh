#!/bin/bash
# build-radv.sh: RADV (Mesa's Vulkan driver for AMD, MIT; its own compiler ACO, no LLVM) for macOS over AnathemaRadeon.kext,
# cross-built on Linux: libdrm and libdrm_amdgpu with user/andrm.c standing for /dev/dri (patches/libdrm-anathema.patch), then
# Mesa (patches/mesa-radv-anathema.patch). Sources are fetched at pinned versions and checked; nothing of theirs is committed.
#   usage: SDK=path user/build-radv.sh
#   SDK   a whole macOS SDK (userland headers and .tbd stubs): tools/m27/kext/fetch_kernel_headers.py --full. Only read:
#         if the linker cannot read its .tbd files, the build uses a copy in OUT/sdk (tbd_for_lld.py)
#   OUT   work and output directory (default ~/m27/radv)
#   needs: clang/lld/llvm-ar 17+, meson >= 1.4, ninja, pkg-config, python3 with mako, yaml and packaging, glslangValidator >= 12.2
#   output: $OUT/anathema-radv-macos-x86_64.tar.gz (unpack at / as root)
# Built with LLVM 22 and the macOS 27.3 SDK; never run: no program has used it yet. The Vulkan loader is not part of it
# (tools/m27/virtio3d/build-vulkan.sh builds one).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
SDK=${SDK:?set SDK to a whole macOS SDK}
OUT=${OUT:-$HOME/m27/radv}
JOBS=${JOBS:-8}
PREFIX=/Library/Anathema/Vulkan
MESA=26.3.1 DRM=2.4.134
log() { printf '[%s] %s\n' "$(date +%H:%M:%S)" "$*" >&2; }
die() { log "ERROR: $*"; exit 1; }
for t in clang clang++ llvm-ar llvm-strip llvm-objdump llvm-install-name-tool meson ninja pkg-config python3 glslangValidator curl sha256sum; do
	command -v $t >/dev/null || die "missing tool: $t"
done
[ -f "$SDK/usr/lib/libSystem.tbd" ] && [ -f "$SDK/usr/include/stdio.h" ] || die "$SDK is not a whole macOS SDK"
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
	--libdir=lib -Damdgpu=enabled -Dintel=disabled -Dradeon=disabled -Dnouveau=disabled -Dvmwgfx=disabled \
	-Dtests=false -Dman-pages=disabled -Dvalgrind=disabled -Dcairo-tests=disabled >"$B/libdrm-setup.log" 2>&1 \
	|| { tail -20 "$B/libdrm-setup.log"; die "libdrm setup failed"; }
ninja -C "$B/libdrm" -j"$JOBS" >"$B/libdrm-build.log" 2>&1 \
	|| { grep -E "error|FAILED" "$B/libdrm-build.log" | head -30; die "libdrm build failed"; }
DESTDIR="$STAGE" meson install -C "$B/libdrm" --no-rebuild >>"$B/libdrm-build.log" 2>&1 || die "libdrm install failed"

log "Mesa $MESA (RADV)"
rm -rf "$B/mesa"
(cd "$S/mesa-$MESA" && meson setup "$B/mesa" --cross-file "$B/darwin-x86_64.ini" --buildtype=release --prefix=$PREFIX \
	-Dvulkan-drivers=amd -Dgallium-drivers= -Dplatforms=macos -Dglx=disabled -Degl=disabled -Dgbm=disabled \
	-Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dllvm=disabled -Dzstd=disabled -Dxmlconfig=disabled \
	-Dexpat=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dbuild-tests=false -Dvideo-codecs= \
	-Dspirv-tools=disabled -Dtools=) >"$B/mesa-setup.log" 2>&1 || { tail -20 "$B/mesa-setup.log"; die "mesa setup failed"; }
ninja -C "$B/mesa" -j"$JOBS" >"$B/mesa-build.log" 2>&1 \
	|| { grep -E "error|FAILED" "$B/mesa-build.log" | head -30; die "mesa build failed"; }
DESTDIR="$STAGE" meson install -C "$B/mesa" --no-rebuild >>"$B/mesa-build.log" 2>&1 || die "mesa install failed"

log "package"
[ -f "$STAGE$PREFIX/lib/libvulkan_radeon.dylib" ] || die "no libvulkan_radeon.dylib came out"
# meson leaves @rpath names and this machine's build path in them: give every library its installed path instead
L=$STAGE$PREFIX/lib
for d in "$L"/*.dylib; do
	[ -L "$d" ] && continue
	args=(-id "$PREFIX/lib/$(basename "$d")")
	for dep in $(llvm-objdump --macho --dylibs-used "$d" | awk '$1 ~ /^@rpath\// { print $1 }'); do
		args+=(-change "$dep" "$PREFIX/lib/${dep#@rpath/}")
	done
	for r in $(llvm-objdump --macho --private-headers "$d" | awk '$1 == "cmd" { c = $2 } c == "LC_RPATH" && $1 == "path" { print $2 }'); do
		args+=(-delete_rpath "$r")
	done
	llvm-install-name-tool "${args[@]}" "$d"
	! llvm-objdump --macho --dylibs-used "$d" | tail -n +2 | grep -q @rpath || die "$(basename "$d") still uses @rpath"
done
# install-name-tool can leave the string table where macOS 27's dyld will not load it
python3 "$here/fix_linkedit.py" "$STAGE$PREFIX"/lib/*.dylib
# where the Vulkan loader looks
mkdir -p "$STAGE/usr/local/share/vulkan/icd.d"
cp "$STAGE$PREFIX/share/vulkan/icd.d/radeon_icd.x86_64.json" "$STAGE/usr/local/share/vulkan/icd.d/anathema_radv_icd.x86_64.json"
# the test program, and libvulkan.1.dylib for programs that want the loader (Anathema's Metal layer does)
SDK="$SDK" bash "$here/vktest/build.sh" "$STAGE" "$S/mesa-$MESA/include"
tar -C "$STAGE" --owner=0 --group=0 --numeric-owner --exclude='*.pc' --exclude=include \
	-czf "$OUT/anathema-radv-macos-x86_64.tar.gz" .
log "done: $OUT/anathema-radv-macos-x86_64.tar.gz"
