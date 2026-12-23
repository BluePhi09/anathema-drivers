#!/usr/bin/env bash
# build.sh DIR: NVK (Mesa's Vulkan driver for NVIDIA) with destinal's AnathemaGPU backend, nvkprobe and nvkwork, for x86_64 macOS, on Linux
# without Apple's SDK. Everything it makes and fetches stays in DIR (about 2 GB); the result is DIR/out. Run it again to go on where it stopped.
#
# Everything fetched is pinned: Mesa and the port by commit, the rest by checksum or version.
#   Mesa         41b693e0d018 (a git commit names its content, so any mirror will do: MESA_URL)
#   the port     agent/nvk-darwin 6ccd8ffe, tools/m27/nvk, from destinal's fork (patch, nvkprobe, nvkwork): PORT_REF, or PORT for a folder. Not older: 17e725d6 stops under
#                Metal at an assertion in nvkmd_va_bind_mem, an image of 2 MiB or more was bound beyond its memory
#   macOS's C headers and libSystem's list of symbols: Zig 0.17.1, which has them from Apple's open source releases (APSL)
#   Rust 1.100.1 with its library for x86_64-apple-darwin: rustup, into DIR
#   cbindgen 0.29.0 (Debian 13's is too old)
# IOKit and CoreFoundation: sdk/ here, own headers with the few calls the port makes.
# Needs (Debian 13): git curl xz-utils python3-mako python3-yaml python3-packaging meson ninja-build bison flex bindgen pkgconf glslang-tools
#   clang-19 lld-19 llvm-19 llvm-19-dev libclang-19-dev libclang-cpp19-dev libclc-19 libclc-19-dev llvm-spirv-19 libllvmspirvlib-19-dev
#   spirv-tools libdrm-dev libelf-dev zlib1g-dev, and rustup
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); [ $# = 1 ] || { sed -n '2,3p' "$0"; exit 2; }
mkdir -p "$1"; W=$(cd "$1" && pwd); J=${JOBS:-$(nproc)}; LLVM=${LLVM:-/usr/lib/llvm-19/bin}; export PATH=$W/bin:$PATH:$LLVM
MESA=41b693e0d018946032c0e8f1d2a17367264eb883; MESA_URL=${MESA_URL:-https://gitlab.freedesktop.org/mesa/mesa.git https://github.com/chaotic-cx/mesa-mirror.git}
PORT_REF=${PORT_REF:-6ccd8ffe}; PORT_URL=${PORT_URL:-https://github.com/destinal/anathema.git}; RUST=1.100.1; T=x86_64-apple-macos13
ZIG=https://ziglang.org/download/0.17.1/zig-x86_64-linux-0.17.1.tar.xz; ZIG_SHA=3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a
CXX_NAMES='__ZSt9terminatev, ___cxa_begin_catch, ___gxx_personality_v0'
say() { echo "== $*"; }; die() { echo "build.sh: $*" >&2; exit 1; }
for t in git curl python3 meson ninja bison flex bindgen glslangValidator clang ld64.lld llvm-ar llvm-nm llvm-strip rustup; do command -v $t > /dev/null || die "$t is missing (see the list on top of this file)"; done
mkdir -p "$W"/{bin,dl,log}

[ -e "$W/port.ok" ] || { say "the port"; rm -rf "$W/port"; mkdir "$W/port"
	if [ -n "${PORT:-}" ]; then cp -r "$PORT/." "$W/port/"; else
		git -C "$here" cat-file -e "$PORT_REF^{commit}" 2> /dev/null || git -C "$here" fetch -q "$PORT_URL" agent/nvk-darwin
		r=$(git -C "$here" rev-parse --show-toplevel); git -C "$r" archive "$PORT_REF" tools/m27/nvk | tar x -C "$W/port" --strip-components=3; fi
	touch "$W/port.ok"; }
[ -e "$W/mesa.ok" ] || { say "Mesa $MESA"; rm -rf "$W/mesa"; git init -q "$W/mesa"
	for u in $MESA_URL; do timeout 600 git -C "$W/mesa" -c http.lowSpeedLimit=1000 -c http.lowSpeedTime=30 fetch -q --depth 1 "$u" $MESA && break; done
	git -C "$W/mesa" -c advice.detachedHead=false checkout -q $MESA || die "Mesa could not be fetched"
	git -C "$W/mesa" apply "$W/port/0001-nvk-over-the-anathemagpu-user-client.patch"; touch "$W/mesa.ok"; }
[ -e "$W/rust.ok" ] || { say "Rust $RUST"; RUSTUP_HOME=$W/rustup rustup toolchain install $RUST --profile minimal -t x86_64-apple-darwin --no-self-update > "$W/log/rust" 2>&1 || die "see log/rust"; touch "$W/rust.ok"; }
export SDKROOT=$W/sdk RUSTUP_HOME=$W/rustup RUSTUP_TOOLCHAIN=$RUST CARGO_HOME=$W/cargo
[ -x "$W/bin/cbindgen" ] || { say "cbindgen"; cargo install -q -j "$J" --root "$W/cbindgen" --locked cbindgen --version 0.29.0 > "$W/log/cbindgen" 2>&1 || die "see log/cbindgen"; cp "$W/cbindgen/bin/cbindgen" "$W/bin/"; }

[ -e "$W/sdk.ok" ] || { say "headers and link stubs"; [ -f "$W/dl/zig.tar.xz" ] || curl -fsS -o "$W/dl/zig.tar.xz" $ZIG
	echo "$ZIG_SHA  $W/dl/zig.tar.xz" | sha256sum -c --quiet || die "zig.tar.xz is not the file expected"
	rm -rf "$W/zig" "$W/sdk"; mkdir -p "$W/zig" "$W/sdk/usr/lib"
	tar xf "$W/dl/zig.tar.xz" -C "$W/zig" --strip-components=1 --wildcards '*/lib/libc/include/any-darwin-any' '*/lib/libc/darwin' '*/lib/libcxx/include'
	cp -r "$W/zig/lib/libc/include/any-darwin-any" "$W/sdk/usr/include"; # lld 19 stops at a name it does not know: arm64e.x1 goes from the lists of targets
	python3 -I -c 'import re, sys; sys.stdout.write(re.sub(r",\s*arm64e\.x1-\w+|arm64e\.x1-\w+,\s*", "", sys.stdin.read()))' < "$W/zig/lib/libc/darwin/libSystem.tbd" > "$W/sdk/usr/lib/libSystem.tbd"
	for l in c m; do ln -s libSystem.tbd "$W/sdk/usr/lib/lib$l.tbd"; done
	# C++, for five small files: LLVM's headers as Zig has them, a configuration of our own, and the names those files import
	mkdir -p "$W/sdk/usr/include/c++"; cp -r "$W/zig/lib/libcxx/include" "$W/sdk/usr/include/c++/v1"
	cp "$here/sdk/c++/__config_site" "$W/sdk/usr/include/c++/v1/"
	# Zig took the line out that reads it
	grep -rl 'zig patch: instead of including __config_site' "$W/sdk/usr/include/c++/v1" | xargs sed -i 's|^/\* zig patch: instead of including __config_site.*|#include <__config_site>|'
	printf -- '--- !tapi-tbd\ntbd-version: 4\ntargets: [ x86_64-macos ]\ninstall-name: /usr/lib/libc++.1.dylib\nexports:\n  - targets: [ x86_64-macos ]\n    symbols: [ %s ]\n...\n' "$CXX_NAMES" > "$W/sdk/usr/lib/libc++.tbd"
	for f in IOKit CoreFoundation; do D=$W/sdk/System/Library/Frameworks/$f.framework; mkdir -p "$D"; cp -r "$here/sdk/$f" "$D/Headers"
		{ printf -- '--- !tapi-tbd\ntbd-version: 4\ntargets: [ x86_64-macos ]\ninstall-name: /System/Library/Frameworks/%s.framework/Versions/A/%s\nexports:\n  - targets: [ x86_64-macos ]\n    symbols: [ ' $f $f
		  { grep -oE '\b(IO|kCFType|CF)[A-Za-z0-9]+(\(| *;)' "$here/sdk/$f/"*.h | tr -d '(; ' | grep -vE 'Ref$|^CFIndex|^CFNumberType$|CallBacks$|^CFSTR|^IOReturn$|^IOOptionBits$' || true; [ $f = IOKit ] || echo "kCFTypeDictionaryKeyCallBacks kCFTypeDictionaryValueCallBacks __CFConstantStringClassReference"; } |
			sed 's/.*://' | tr ' ' '\n' | sort -u | sed 's/^/_/' | paste -sd, ; printf ' ]\n...\n'; } > "$D/$f.tbd"; done
	touch "$W/sdk.ok"; }

off="-Dgallium-drivers= -Dplatforms= -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dzstd=disabled -Dxmlconfig=disabled
	-Dexpat=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dbuild-tests=false -Dvideo-codecs= -Dtools="
# Mesa's own compilers for the shaders inside the driver run here, on Linux
[ -x "$W/bin/vtn_bindgen2" ] || { say "Mesa's shader compilers"; rm -rf "$W/tools"
	meson setup "$W/tools" "$W/mesa" --buildtype=release -Dvulkan-drivers= -Dllvm=enabled -Dshared-llvm=enabled -Dmesa-clc=enabled -Dinstall-mesa-clc=true -Dprecomp-compiler=enabled \
		-Dinstall-precomp-compiler=true $off > "$W/log/tools.setup" 2>&1 || die "see log/tools.setup"
	ninja -C "$W/tools" -j "$J" src/compiler/clc/mesa_clc src/compiler/spirv/vtn_bindgen2 > "$W/log/tools" 2>&1 || die "see log/tools"
	cp "$W/tools/src/compiler/clc/mesa_clc" "$W/tools/src/compiler/spirv/vtn_bindgen2" "$W/bin/"; }

[ -e "$W/mac/build.ninja" ] || { say "configure for macOS"; rm -rf "$W/mac"
	c="'-target', '$T', '-isysroot', '$W/sdk', '-Wno-nullability-completeness', '-ffile-prefix-map=$W=.'"
	cat > "$W/mac.ini" <<X
[binaries]
c = ['clang', $c]
cpp = ['clang++', $c]
objc = ['clang', $c]
objcpp = ['clang++', $c]
c_ld = 'lld'
cpp_ld = 'lld'
objc_ld = 'lld'
objcpp_ld = 'lld'
ar = 'llvm-ar'
strip = 'llvm-strip'
rust = ['rustc', '--target', 'x86_64-apple-darwin', '--remap-path-prefix', '$W=.']
[built-in options]
c_link_args = ['-Wl,-S']
cpp_link_args = ['-Wl,-S']
[host_machine]
system = 'darwin'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
X
	export BINDGEN_EXTRA_CLANG_ARGS="-target $T -isysroot $W/sdk"
	meson setup "$W/mac" "$W/mesa" --cross-file "$W/mac.ini" --buildtype=release -Dvulkan-drivers=nouveau -Dllvm=disabled -Dmesa-clc=system -Dprecomp-compiler=system \
		-Dspirv-tools=disabled -Dzlib=disabled -Dshader-cache=disabled $off > "$W/log/mac.setup" 2>&1 || { rm -f "$W/mac/build.ninja"; tail -5 "$W/log/mac.setup"; die "see log/mac.setup"; }; }
export BINDGEN_EXTRA_CLANG_ARGS="-target $T -isysroot $W/sdk"
say "NVK for macOS"; ninja -C "$W/mac" -j "$J" src/nouveau/vulkan/libvulkan_nouveau.dylib > "$W/log/mac" 2>&1 || { grep -E '^FAILED|error|undefined|>>>' "$W/log/mac" | cut -c1-220 | head -30; die "see log/mac"; }

say "nvkprobe and nvkwork"; mkdir -p "$W/out"; cp "$W/mac/src/nouveau/vulkan/libvulkan_nouveau.dylib" "$W/out/"
C=(clang -target $T -isysroot "$W/sdk" -fuse-ld=lld -Wl,-adhoc_codesign -Wl,-S -O1 -Wall -Wno-nullability-completeness -ffile-prefix-map="$W"=. -I"$W/mesa/include")
"${C[@]}" -o "$W/out/nvkprobe" "$W/port/probe/nvkprobe.c"; "${C[@]}" -o "$W/out/nvkwork" "$W/port/work/nvkwork.c"
# What nothing here implements is null at run time, which Mesa expects of its own entry points (weak names). Any other name without a library
# would only be missed on a Mac.
llvm-nm -m -u "$W/out/libvulkan_nouveau.dylib" > "$W/log/imports"
bad=$(grep 'dynamically looked up' "$W/log/imports" | grep -v 'weak external' || true); [ -z "$bad" ] || die "names without a library: $bad"
! grep -aqF "$W" "$W"/out/* || die "the folder's name is in the result"
(cd "$W/out" && ls -l && sha256sum *)
