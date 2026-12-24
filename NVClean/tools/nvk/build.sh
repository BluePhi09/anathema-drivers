#!/usr/bin/env bash
# build.sh DIR: NVK (Mesa's Vulkan driver for NVIDIA) over the AnathemaGPU user client, for x86_64 macOS, on any Linux, without Apple's SDK.
# The same bytes on every machine and in every folder: the compilers come from debian.lock and run in a sandbox without network, always at /build.
# Everything it makes and fetches stays in DIR (about 5 GB). Run it again to go on where it stopped; after a change here, take a new DIR.
#
# DIR/out gets
#   anathema-nvk-macos-x86_64.tar.gz   for an installer's assets folder: the driver, its manifest for the Vulkan loader, the licence texts
#   libvulkan_nouveau.dylib, nvkprobe, nvkwork   the driver alone, and two test programs (run.sh)
#   nvk-files.json                     the files in the tarball with hash, size, mode and cdhash, for an updater
#   SHA256SUMS
#
# Everything fetched is pinned:
#   Mesa         41b693e0d018 (a git commit names its content, so any mirror will do: MESA_URL), plus patches/ in the order of their names
#   compilers    Debian 13's clang 19, meson and so on, cbindgen from sid: debian.lock, SHA-256 of each package, from snapshot.debian.org (rootfs.py)
#   Rust 1.99.1  with its library for x86_64-apple-darwin, from static.rust-lang.org by SHA-256
#   Rust crates  the ones Mesa's own subprojects/*.wrap name, by the SHA-256 there
#   macOS's C headers and libSystem's list of symbols (27.0's): Zig 0.17.1, which has them from Apple's open source releases (APSL)
# IOKit and CoreFoundation: sdk/ here, own headers with the few calls the port makes.
# Needs: bash curl git python3 (3.12+) tar xz bubblewrap. JOBS=N, TYPE=debugoptimized (with Mesa's assertions; the release is built without).
set -euo pipefail
MESA=41b693e0d018946032c0e8f1d2a17367264eb883; MESA_URL=${MESA_URL:-https://gitlab.freedesktop.org/mesa/mesa.git https://github.com/chaotic-cx/mesa-mirror.git}
RUST=1.99.1 RUST_DATE=2026-10-15 T=x86_64-apple-macos13 PREFIX=/Library/Anathema/Vulkan
ZIG=zig-x86_64-linux-0.17.1 ZIG_SHA=3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a
# the mirrors first, as ziglang.org asks of scripts
ZIG_URL=${ZIG_URL:-https://zig.squirl.dev https://zig.linus.dev/zig https://pkg.machengine.org/zig https://ziglang.org/download/0.17.1}
CXX_NAMES='__ZSt9terminatev, ___cxa_begin_catch, ___gxx_personality_v0'
say() { echo "== $*"; }; die() { echo "build.sh: $*" >&2; exit 1; }
here=$(cd "$(dirname "$0")" && pwd)

fetch() { # file sha256 url...
	local f=$1 sha=$2 u; shift 2
	for u in "$@"; do
		if [ -f "$f" ] && echo "$sha  $f" | sha256sum -c --quiet 2> /dev/null; then return; fi
		curl -fsSL --retry 5 --retry-all-errors --speed-limit 20000 --speed-time 30 -o "$f.part" "$u" && mv "$f.part" "$f" || true
	done
	echo "$sha  $f" | sha256sum -c --quiet || die "$f is not the file expected"
}

outside() {
	[ $# = 1 ] || { sed -n '2,4p' "$0"; exit 2; }
	for t in curl git python3 tar xz bwrap sha256sum; do command -v $t > /dev/null || die "$t is missing (see the list on top of this file)"; done
	mkdir -p "$1"; W=$(cd "$1" && pwd); mkdir -p "$W/w"/{dl,log} "$W/dl"
	recipe=$(cd "$here" && cat build.sh rootfs.py package.py debian.lock patches/*.patch $(find sdk probe work -type f | LC_ALL=C sort) | sha256sum | cut -d' ' -f1)
	[ ! -e "$W/recipe" ] || [ "$(cat "$W/recipe")" = "$recipe${TYPE:-}" ] || die "$W was begun with another version of these files: take a new folder"
	echo "$recipe${TYPE:-}" > "$W/recipe"

	[ -e "$W/root.ok" ] || { say "compilers"; rm -rf "$W/root"; python3 "$here/rootfs.py" make "$W/root" "$W/dl"; touch "$W/root.ok"; }
	[ -e "$W/w/mesa.ok" ] || { say "Mesa $MESA"; rm -rf "$W/w/mesa"; git init -q "$W/w/mesa"
		for u in $MESA_URL; do timeout 900 git -C "$W/w/mesa" -c http.lowSpeedLimit=1000 -c http.lowSpeedTime=30 fetch -q --depth 1 "$u" $MESA && break; done
		git -C "$W/w/mesa" -c advice.detachedHead=false -c core.autocrlf=false checkout -q $MESA || die "Mesa could not be fetched"
		for p in "$here"/patches/*.patch; do git -C "$W/w/mesa" apply "$p" || die "$p does not apply"; done
		touch "$W/w/mesa.ok"; }
	say "Rust, Zig's headers, crates"
	local r=https://static.rust-lang.org/dist/$RUST_DATE
	fetch "$W/w/dl/rustc.tar.gz" 85e7c0e6f21636f714e2a42966011364a6cc56b6548126d32144d6ba90904966 $r/rustc-$RUST-x86_64-unknown-linux-gnu.tar.gz
	fetch "$W/w/dl/std-linux.tar.gz" d1290c05994a59c029e562cb75be1bddc6fb11a4c501e1b7b0f61d119c6cbb12 $r/rust-std-$RUST-x86_64-unknown-linux-gnu.tar.gz
	fetch "$W/w/dl/std-darwin.tar.gz" 5cc4606fdd6c9226be51f59a333942cc8a203e74f7da38d47aaaf44b986bfe3c $r/rust-std-$RUST-x86_64-apple-darwin.tar.gz
	fetch "$W/w/dl/zig.tar.xz" $ZIG_SHA $(for u in $ZIG_URL; do echo "$u/$ZIG.tar.xz"; done)
	mkdir -p "$W/w/mesa/subprojects/packagecache"
	local wrap url file hash
	for wrap in "$W/w/mesa"/subprojects/*-rs.wrap; do
		url=$(sed -n 's/^source_url *= *//p' "$wrap"); file=$(sed -n 's/^source_filename *= *//p' "$wrap"); hash=$(sed -n 's/^source_hash *= *//p' "$wrap")
		case $url in https://static.crates.io/*|https://crates.io/*) fetch "$W/w/mesa/subprojects/packagecache/$file" "$hash" "$url";; esac
	done

	# No network, no environment, nothing of this machine but the kernel
	bwrap --unshare-all --die-with-parent --clearenv --ro-bind "$W/root" / --bind "$W/w" /build --ro-bind "$here" /nvk --dev /dev --proc /proc --tmpfs /tmp \
		--hostname anathema --chdir /build --setenv HOME /build --setenv LC_ALL C.UTF-8 --setenv TZ UTC --setenv SOURCE_DATE_EPOCH 0 \
		--setenv PATH /build/bin:/build/rust/bin:/usr/lib/llvm-19/bin:/usr/bin:/usr/sbin \
		--setenv JOBS "${JOBS:-$(nproc)}" --setenv TYPE "${TYPE:-release}" /usr/bin/bash /nvk/build.sh --inside
	mkdir -p "$W/out"; cp "$W/w/out"/* "$W/out/"
	(cd "$W/out" && ls -l && cat SHA256SUMS)
}

inside() {
	W=/build; cd $W; umask 022; mkdir -p bin; export RUSTC=$W/rust/bin/rustc SDKROOT=$W/sdk
	[ -e rust.ok ] || { rm -rf rust; mkdir rust
		tar xf dl/rustc.tar.gz -C rust --strip-components=2 --wildcards '*/rustc/*'
		tar xf dl/rustc.tar.gz -C rust --strip-components=1 --wildcards 'rustc-*/COPYRIGHT' 'rustc-*/LICENSE-*'
		for f in linux darwin; do tar xf dl/std-$f.tar.gz -C rust --strip-components=2 --wildcards '*/rust-std-*/*'; done; touch rust.ok; }

	[ -e sdk.ok ] || { say "headers and link stubs"; rm -rf zig sdk; mkdir -p zig sdk/usr/lib
		tar xf dl/zig.tar.xz -C zig --strip-components=1 --wildcards '*/lib/libc/include/any-darwin-any' '*/lib/libc/darwin' '*/lib/libcxx/include'
		cp -r zig/lib/libc/include/any-darwin-any sdk/usr/include
		# lld 19 stops at a name it does not know: arm64e.x1 goes from the lists of targets
		python3 -I -c 'import re, sys; sys.stdout.write(re.sub(r",\s*arm64e\.x1-\w+|arm64e\.x1-\w+,\s*", "", sys.stdin.read()))' < zig/lib/libc/darwin/libSystem.tbd > sdk/usr/lib/libSystem.tbd
		for l in c m; do ln -s libSystem.tbd sdk/usr/lib/lib$l.tbd; done
		# C++, for five small files: LLVM's headers as Zig has them, a configuration of our own, and the names those files import
		mkdir -p sdk/usr/include/c++; cp -r zig/lib/libcxx/include sdk/usr/include/c++/v1
		cp /nvk/sdk/c++/__config_site sdk/usr/include/c++/v1/
		# Zig took the line out that reads it
		grep -rl 'zig patch: instead of including __config_site' sdk/usr/include/c++/v1 | xargs sed -i 's|^/\* zig patch: instead of including __config_site.*|#include <__config_site>|'
		printf -- '--- !tapi-tbd\ntbd-version: 4\ntargets: [ x86_64-macos ]\ninstall-name: /usr/lib/libc++.1.dylib\nexports:\n  - targets: [ x86_64-macos ]\n    symbols: [ %s ]\n...\n' "$CXX_NAMES" > sdk/usr/lib/libc++.tbd
		for f in IOKit CoreFoundation; do D=sdk/System/Library/Frameworks/$f.framework; mkdir -p "$D"; cp -r "/nvk/sdk/$f" "$D/Headers"
			{ printf -- '--- !tapi-tbd\ntbd-version: 4\ntargets: [ x86_64-macos ]\ninstall-name: /System/Library/Frameworks/%s.framework/Versions/A/%s\nexports:\n  - targets: [ x86_64-macos ]\n    symbols: [ ' $f $f
			  { grep -hoE '\b(IO|kCFType|CF)[A-Za-z0-9]+(\(| *;)' "/nvk/sdk/$f/"*.h | tr -d '(; ' | grep -vE 'Ref$|^CFIndex|^CFNumberType$|CallBacks$|^CFSTR|^IOReturn$|^IOOptionBits$' || true; [ $f = IOKit ] || echo "kCFTypeDictionaryKeyCallBacks kCFTypeDictionaryValueCallBacks __CFConstantStringClassReference"; } |
				tr ' ' '\n' | sort -u | sed 's/^/_/' | paste -sd, ; printf ' ]\n...\n'; } > "$D/$f.tbd"; done
		touch sdk.ok; }

	local off="-Dgallium-drivers= -Dplatforms= -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dzstd=disabled -Dxmlconfig=disabled
		-Dexpat=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dbuild-tests=false -Dvideo-codecs= -Dtools="
	# the commit, for vulkaninfo: there is no git in here to ask
	export MESA_GIT_SHA1_OVERRIDE=$MESA
	# Mesa's own compilers for the shaders inside the driver run here, on Linux
	[ -e tools.ok ] || { say "Mesa's shader compilers"; rm -rf tools
		meson setup tools mesa --buildtype=release --wrap-mode=nodownload -Dvulkan-drivers= -Dllvm=enabled -Dshared-llvm=enabled -Dmesa-clc=enabled -Dinstall-mesa-clc=true \
			-Dprecomp-compiler=enabled -Dinstall-precomp-compiler=true $off > log/tools.setup 2>&1 || { tail -5 log/tools.setup; die "see log/tools.setup"; }
		nice -n 39 ninja -C tools -j "$JOBS" src/compiler/clc/mesa_clc src/compiler/spirv/vtn_bindgen2 > log/tools 2>&1 || { tail -5 log/tools; die "see log/tools"; }
		cp tools/src/compiler/clc/mesa_clc tools/src/compiler/spirv/vtn_bindgen2 bin/; touch tools.ok; }

	export BINDGEN_EXTRA_CLANG_ARGS="-target $T -isysroot $W/sdk"
	[ -e mac.ok ] || { say "configure for macOS ($TYPE)"; rm -rf mac
		local c="'-target', '$T', '-isysroot', '$W/sdk', '-Wno-nullability-completeness', '-ffile-prefix-map=$W=.'"
		cat > mac.ini <<-X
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
			rust = ['$RUSTC', '--target', 'x86_64-apple-darwin', '--remap-path-prefix', '$W=.']
			[built-in options]
			c_link_args = ['-Wl,-S']
			cpp_link_args = ['-Wl,-S']
			[host_machine]
			system = 'darwin'
			cpu_family = 'x86_64'
			cpu = 'x86_64'
			endian = 'little'
		X
		# no shader cache on disk: the Metal layer keeps its own, and WindowServer should not write one in every program's name
		meson setup mac mesa --cross-file mac.ini --buildtype="$TYPE" --prefix=$PREFIX --wrap-mode=nodownload -Dvulkan-drivers=nouveau -Dllvm=disabled -Dmesa-clc=system \
			-Dprecomp-compiler=system -Dspirv-tools=disabled -Dzlib=disabled -Dshader-cache=disabled $off > log/mac.setup 2>&1 || { tail -5 log/mac.setup; die "see log/mac.setup"; }
		touch mac.ok; }
	say "NVK for macOS"
	build() { nice -n 39 ninja -C mac -j "$JOBS" src/nouveau/vulkan/libvulkan_nouveau.dylib src/nouveau/vulkan/nouveau_icd.x86_64.json > log/mac 2>&1 ||
		{ grep -E '^FAILED|error|undefined|>>>' log/mac | cut -c1-220 | head -30; die "see log/mac"; }; }
	[ ! -e nulls.ok ] || export VK_ENTRYPOINTS_MISSING=$W/nulls
	build
	# Mesa leaves the entry points nothing implements undefined and weak: null at run time. macOS finds that out by looking for each of the 1930 names in every library
	# of the process, half a second of processor time in every program that starts Vulkan, card or not. So a second round with their list (patch 0004).
	[ -e nulls.ok ] || { say "again without the names nothing implements"
		llvm-nm -m -u mac/src/nouveau/vulkan/libvulkan_nouveau.dylib | sed -n 's/.*weak external _\([A-Za-z0-9_]*\) (dynamically looked up)$/\1/p' > nulls; [ -s nulls ] || die "no names without an implementation: has Mesa changed?"
		find mac -name '*entrypoints.c' -delete; touch nulls.ok; export VK_ENTRYPOINTS_MISSING=$W/nulls; build; }

	say "test programs, package"; rm -rf out pkg; mkdir -p out pkg$PREFIX/lib pkg$PREFIX/LICENSES/nvk pkg/usr/local/share/vulkan/icd.d
	local C=(clang -target $T -isysroot $W/sdk -fuse-ld=lld -Wl,-adhoc_codesign -Wl,-S -O1 -Wall -Wno-nullability-completeness -ffile-prefix-map=/nvk=. -I$W/mesa/include)
	"${C[@]}" -o out/nvkprobe /nvk/probe/nvkprobe.c; "${C[@]}" -o out/nvkwork /nvk/work/nvkwork.c
	local d=pkg$PREFIX/lib/libvulkan_nouveau.dylib m=pkg/usr/local/share/vulkan/icd.d/anathema_nvk_icd.x86_64.json l=pkg$PREFIX/LICENSES/nvk
	cp mac/src/nouveau/vulkan/libvulkan_nouveau.dylib $d; cp mac/src/nouveau/vulkan/nouveau_icd.x86_64.json $m; cp $d out/
	python3 -I /nvk/package.py licences mac mesa rust $l > log/licences || { cat log/licences; die "the licences are not in order: see log/licences"; }
	{ echo "NVK, Mesa's Vulkan driver for NVIDIA GPUs, built for Anathema (https://anathema.summyt.net), $TYPE."
	  echo "Source: Mesa $MESA (https://gitlab.freedesktop.org/mesa/mesa) with these patches from tools/m27/kext/NVClean/tools/nvk/patches:"
	  (cd /nvk/patches && sha256sum *.patch); } > $l/SOURCE.txt
	check $d $m
	find pkg -type d -exec chmod 755 {} +; find pkg -type f -exec chmod 644 {} +; chmod 755 $d out/libvulkan_nouveau.dylib out/nvkprobe out/nvkwork
	tar -C pkg --sort=name --format=ustar --mtime=@0 --owner=0 --group=0 --numeric-owner -cf - . | gzip -n9 > out/anathema-nvk-macos-x86_64.tar.gz
	python3 -I /nvk/package.py files pkg > out/nvk-files.json
	(cd out && sha256sum anathema-nvk-macos-x86_64.tar.gz libvulkan_nouveau.dylib nvkprobe nvkwork nvk-files.json > SHA256SUMS)
}

check() { # driver manifest: what would only be missed on a Mac, or by somebody else
	local bad f
	llvm-nm -m -u "$1" > log/imports
	bad=$(grep 'dynamically looked up' log/imports || true); [ -z "$bad" ] || die "names without a library: $(head -5 <<< "$bad")"
	bad=$(llvm-objdump --macho --dylibs-used "$1" | tail -n +2 | awk '{ print $1 }' |
		grep -vxE '@rpath/libvulkan_nouveau.dylib|/usr/lib/(libSystem\.B|libc\+\+\.1)\.dylib|/System/Library/Frameworks/(IOKit|CoreFoundation)\.framework/Versions/A/(IOKit|CoreFoundation)' || true)
	[ -z "$bad" ] || die "a library nobody said macOS has: $bad"
	[ "$(llvm-objdump --macho --dylib-id "$1" | tail -1)" = @rpath/libvulkan_nouveau.dylib ] || die "another install name"
	[ "$(llvm-nm --defined-only --extern-only "$1" | awk '{ print $3 }' | sort | paste -sd' ')" = "_vk_icdGetInstanceProcAddr _vk_icdGetPhysicalDeviceProcAddr _vk_icdNegotiateLoaderICDInterfaceVersion" ] || die "other exports than the loader's three"
	llvm-objdump --macho --private-headers "$1" > log/headers
	grep -q 'minos 13.0' log/headers || die "another minimum of macOS"
	for f in LC_UUID LC_CODE_SIGNATURE; do grep -q $f log/headers || die "no $f"; done
	grep -q "\"library_path\": *\"$PREFIX/lib/libvulkan_nouveau.dylib\"" "$2" || die "the manifest names another library: $(cat "$2")"
	# no place of this build and nobody's home, in either kind of text
	for f in "$1" "$2" out/nvkprobe out/nvkwork; do
		bad=$(python3 -I -c 'import re, sys
b = open(sys.argv[1], "rb").read()
for t in [b.decode("latin-1")] + [m.group().decode("utf-16-le") for m in re.finditer(rb"(?:[\x20-\x7e]\0){5,}", b)]:
    for m in re.finditer(r"[\x20-\x7e]*(/build/|/nvk/|/home/|/Users/|/root/)[\x20-\x7e]*", t): print(m.group()[:200])' "$f")
		[ -z "$bad" ] || die "paths in $f: $(head -3 <<< "$bad")"; done
}

if [ "${1:-}" = --inside ]; then inside; else outside "$@"; fi
