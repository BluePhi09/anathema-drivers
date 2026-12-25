#!/usr/bin/env bash
# build.sh DIR NVK: the Metal layer (tools/m27/metal) with NVK below it, as a folder for a FAT32 stick, built on Linux. Result: DIR/stick/metal with the
# files, "i" (install.sh), "m" (run.sh), the tests and the checksums; and DIR/AnathemaMetalNub.kext, for the kernel collection next to NVClean.
#   DIR   work folder (3 GB); run it again to go on where it stopped
#   NVK   the folder "out" of tools/nvk/build.sh
# Environment:
#   SDK              the full macOS SDK. Its licence is Apple's: it is not fetched here. lld 19 stops at "arm64e.x1" in the .tbd files; take the name out first
#   SDK_HEADERS      MacKernelSDK's Headers (build.sh of NVClean fetches it)      ANATHEMA_KEXTLD  anathema-kextld
#   LLVM_TARGETS=... more LLVM libraries (lavapipe needs them, see docs/METAL-TU116.md)      JOBS
# Pinned by checksum: LLVM 23.1.5, Vulkan-Headers and Vulkan-Loader 1.4.363, SPIRV-Headers 1.4.335.0.
# Needs (Debian 13): curl xz-utils cmake ninja-build glslang-tools spirv-tools clang-19 lld-19 llvm-19 python3-numpy
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); [ $# = 2 ] || { sed -n '2,6p' "$0"; exit 2; }
mkdir -p "$1"; W=$(cd "$1" && pwd); NVK=$(cd "$2" && pwd); J=${JOBS:-$(nproc)}; m27=$(cd "$here/../../../.." && pwd); : "${SDK:?}" "${SDK_HEADERS:?}" "${ANATHEMA_KEXTLD:?}"
export PATH=$PATH:${LLVM:-/usr/lib/llvm-19/bin}; V=23.1.5
# where the parts go on the disk: the layer and AnathemaMetalNub look only for folders with their own build's mark (../../../../metal/mark.sh)
MARK=$(bash "$m27/metal/mark.sh"); P=/Library/Anathema/Vulkan-$MARK; X=/System/Library/Extensions/AnathemaMetal-$MARK.bundle/Contents
say() { echo "== $*"; }; die() { echo "build.sh: $*" >&2; exit 1; }
for t in curl cmake ninja glslangValidator spirv-opt spirv-val clang++ ld64.lld llvm-ar llvm-nm python3; do command -v $t > /dev/null || die "$t is missing (see the list on top of this file)"; done
[ -f "$SDK/usr/lib/libSystem.tbd" ] || die "no SDK at $SDK"; mkdir -p "$W"/{dl,log,shim,lc}
get() { [ -f "$W/dl/$1" ] || { curl -fsSL -o "$W/dl/$1.part" "$2"; mv "$W/dl/$1.part" "$W/dl/$1"; }; echo "$3  $W/dl/$1" | sha256sum -c --quiet || die "$1 is not the file expected"; }
get llvm.tar.xz https://github.com/llvm/llvm-project/releases/download/llvmorg-$V/llvm-project-$V.src.tar.xz fb50b1eac93ddeb3aa8dab4cfe324dff74f4a9c2bdee6160c9e36188f8d06a6e
get vkh.tar.gz https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.363.tar.gz cbaf687d3c59b9666fe080e7f8396b6b4f4d344a768ee6b337c59852f4526b68
get vkl.tar.gz https://github.com/KhronosGroup/Vulkan-Loader/archive/refs/tags/v1.4.363.tar.gz cc520304a4d8de9a6a1699553d6090aef0c25f87ef6cbc16b7c84ebd99093264
get spv.tar.gz https://github.com/KhronosGroup/SPIRV-Headers/archive/refs/tags/vulkan-sdk-1.4.335.0.tar.gz 1c47ca6342ebe86f57b46b8dbeb266fa655a1ca8e10d07e45370ff2d9c36312e
unpack() { [ -e "$W/$1/.ok" ] || { mkdir -p "$W/$1"; tar xf "$W/dl/$1.tar.gz" -C "$W/$1" --strip-components=1; touch "$W/$1/.ok"; }; }
unpack vkh; unpack vkl; unpack spv
[ -e "$W/llvm-src/.ok" ] || { mkdir -p "$W/llvm-src"; tar xf "$W/dl/llvm.tar.xz" -C "$W/llvm-src" --strip-components=1 llvm-project-$V.src/{llvm,cmake,third-party,libc}; touch "$W/llvm-src/.ok"; }

mac() { cat <<X
set(CMAKE_SYSTEM_NAME Darwin)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_OSX_SYSROOT $SDK)
set(CMAKE_OSX_ARCHITECTURES x86_64)
set(CMAKE_OSX_DEPLOYMENT_TARGET 13.0)
set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_ASM_COMPILER clang)
set(CMAKE_C_COMPILER_TARGET x86_64-apple-macos13)
set(CMAKE_CXX_COMPILER_TARGET x86_64-apple-macos13)
set(CMAKE_ASM_COMPILER_TARGET x86_64-apple-macos13)
set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_AR $(command -v llvm-ar))
set(CMAKE_RANLIB $(command -v llvm-ranlib))
set(CMAKE_INSTALL_NAME_TOOL $(command -v llvm-install-name-tool))
set(CMAKE_FIND_ROOT_PATH $SDK $W/hdr)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
X
}
[ -f "$W/mac/build.ninja" ] || mac > "$W/mac.cmake"

L=(-DCMAKE_BUILD_TYPE=Release -DLLVM_ENABLE_ASSERTIONS=OFF -DLLVM_TARGETS_TO_BUILD=X86 -DLLVM_ENABLE_RTTI=ON -DLLVM_ENABLE_EH=OFF -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF
	-DLLVM_INCLUDE_DOCS=OFF -DLLVM_ENABLE_BINDINGS=OFF -DLLVM_ENABLE_{ZLIB,ZSTD,LIBXML2,LIBEDIT,LIBPFM,FFI,CURL,HTTPLIB}=OFF)
[ -f "$W/llvm.ok" ] || {
	say "LLVM's table generator"; [ -f "$W/host/build.ninja" ] || cmake -S "$W/llvm-src/llvm" -B "$W/host" -G Ninja "${L[@]}" -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ > "$W/log/host.cfg" 2>&1 || die "see log/host.cfg"
	nice ninja -C "$W/host" -j "$J" llvm-tblgen llvm-min-tblgen LLVMSupport LLVMTargetParser > "$W/log/host" 2>&1 || die "see log/host"
	say "LLVM for macOS, static"; [ -f "$W/mac/build.ninja" ] || cmake -S "$W/llvm-src/llvm" -B "$W/mac" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$W/mac.cmake" "${L[@]}" -DLLVM_HOST_TRIPLE=x86_64-apple-darwin22.0.0 \
		-DLLVM_DEFAULT_TARGET_TRIPLE=x86_64-apple-darwin22.0.0 -DLLVM_TABLEGEN="$W/host/bin/llvm-tblgen" -DLLVM_NATIVE_TOOL_DIR="$W/host/bin" -DLLVM_CONFIG_PATH=/bin/true -DLLVM_BUILD_TOOLS=OFF -DLLVM_BUILD_UTILS=OFF \
		-DLLVM_INCLUDE_UTILS=OFF -DCMAKE_C{,XX}_FLAGS="-ffile-prefix-map=$W=." > "$W/log/mac.cfg" 2>&1 || { rm -f "$W/mac/build.ninja"; die "see log/mac.cfg"; }
	nice ninja -C "$W/mac" -j "$J" LLVM{BitReader,Core,Linker,Passes,TransformUtils,ScalarOpts,ipo,Analysis,Support} ${LLVM_TARGETS:-} > "$W/log/mac" 2>&1 || die "see log/mac"
	# an llvm-config that runs here and answers for these libraries; those not built are marked as not there
	mkdir -p "$W"/pfx/{bin,lib,include}; cp -r "$W"/llvm-src/llvm/include/{llvm,llvm-c} "$W/pfx/include/"; cp -r "$W/mac/include/llvm" "$W/pfx/include/"; ln -sf "$W"/mac/lib/*.a "$W/pfx/lib/"; cp -L --remove-destination "$W/llvm-src/llvm/LICENSE.TXT" "$W/pfx/"
	cp "$W"/mac/tools/llvm-config/*.inc "$W/lc/"; python3 -I - "$W/lc/LibraryDependencies.inc" "$W/pfx/lib" <<'Y'
import os, re, sys
f, l = sys.argv[1:]; s = open(f).read()
s = re.sub(r'(\{ "[^"]*", "(LLVM[^"]*)", )true,', lambda m: m[1] + ('true,' if os.path.exists(f'{l}/lib{m[2]}.a') else 'false,'), s); open(f, 'w').write(s)
Y
	clang++ -std=c++17 -O1 -I"$W/lc" -I"$W/host/include" -I"$W/llvm-src/llvm/include" "$W/llvm-src/llvm/tools/llvm-config/llvm-config.cpp" -o "$W/pfx/bin/llvm-config" "$W"/host/lib/libLLVM{TargetParser,Support,Demangle}.a -lpthread -ldl
	"$W/pfx/bin/llvm-config" --link-static --libs passes > /dev/null; touch "$W/llvm.ok"; }

# built once and kept for other marks: its prefix is only where it would look for manifests of its own, so it has no mark
[ -f "$W/loader.ok" ] || { say "the Vulkan loader"; cmake -S "$W/vkh" -B "$W/vkh-b" -G Ninja -DCMAKE_INSTALL_PREFIX="$W/hdr" > "$W/log/vkh" 2>&1; cmake --install "$W/vkh-b" >> "$W/log/vkh"; mac > "$W/mac2.cmake"
	cmake -S "$W/vkl" -B "$W/vkl-b" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$W/mac2.cmake" -DCMAKE_BUILD_TYPE=Release -DVULKAN_HEADERS_INSTALL_DIR="$W/hdr" -DCMAKE_PREFIX_PATH="$W/hdr" -DCMAKE_INSTALL_PREFIX=/Library/Anathema/Vulkan -DBUILD_TESTS=OFF \
		-DAPPLE_STATIC_LOADER=OFF -DCMAKE_BUILD_WITH_INSTALL_NAME_DIR=ON -DCMAKE_INSTALL_NAME_DIR=/Library/Anathema/Vulkan/lib -DCMAKE_SHARED_LINKER_FLAGS="-fuse-ld=lld -Wl,-adhoc_codesign" -DCMAKE_C_FLAGS="-ffile-prefix-map=$W=." > "$W/log/vkl" 2>&1 && nice ninja -C "$W/vkl-b" -j "$J" >> "$W/log/vkl" 2>&1 || die "see log/vkl"
	DESTDIR=$W/vkl-i cmake --install "$W/vkl-b" >> "$W/log/vkl"; touch "$W/loader.ok"; }

say "the Metal layer"
cat > "$W/shim/glslc" <<'X'
#!/usr/bin/env bash
# what build-macos.sh asks of glslc (not in Debian), with glslangValidator: GLSL to a list of numbers
set -e; while [ $# -gt 0 ]; do case $1 in -o) out=$2; shift;; -*) ;; *) in=$1;; esac; shift; done
t=$(mktemp -d); glslangValidator --target-env vulkan1.3 -S comp -o "$t/a" "$in" > "$t/log" || { cat "$t/log" >&2; exit 1; }
spirv-opt -O --target-env=vulkan1.3 "$t/a" -o "$t/b"; spirv-val --target-env vulkan1.3 "$t/b"; od -An -v -tx4 "$t/b" | sed 's/ \([0-9a-f]\{8\}\)/0x\1,/g' > "$out"; rm -r "${t:?}"
X
chmod +x "$W/shim/glslc"
# LLVM's headers name themselves in their messages: without the folder
CCC_OVERRIDE_OPTIONS="# +-ffile-prefix-map=$W=." PATH=$W/shim:$PATH LLVM_MACOS=$W/pfx SPIRV_HEADERS=$W/spv/include SPIRV_LICENSE=$W/spv/LICENSE VULKAN_HEADERS=$W/hdr/include OUT=$W/metal JOBS=$J bash "$m27/metal/build-macos.sh" > "$W/log/metal" 2>&1 || { grep -m9 "error" "$W/log/metal"; die "see log/metal"; }
for p in mtlbench mtlpic; do clang -target x86_64-apple-macos15 -isysroot "$SDK" -fuse-ld=lld -Wl,-adhoc_codesign -O2 -fobjc-arc "$m27/kext/AnathemaMetalNub/tools/$p.m" -o "$W/metal/$p" -framework Foundation -framework Metal -framework CoreText -framework CoreGraphics -framework ImageIO; done
rm -rf "${W:?}/nub" "${W:?}/AnathemaMetalNub.kext"; bash "$m27/kext/AnathemaMetalNub/build.sh" "$W/nub" > "$W/log/nub"; mv "$W/nub/AnathemaMetalNub.kext" "$W/"

say "the folder for the stick"
O=$W/stick/metal; rm -rf "${W:?}/stick" "${W:?}/cases"; mkdir -p "$O"/{files,bin} "$W/cases"; : > "$O/sums"
add() { cp "$1" "$O/files/$2"; printf '%s  files/%s %s\n' "$(sha256sum < "$1" | cut -c1-64)" "$2" "$3" >> "$O/sums"; }     # FILE NAME-ON-THE-STICK PLACE
B=$W/metal/AnathemaMetal.bundle
# the plug-in's own program last: without it nothing of the rest is used
# as the linker wrote it: the installed one went through llvm-install-name-tool, which leaves the names at an address dyld refuses
add "$W/vkl-b/loader/libvulkan.1.4.363.dylib" libvulkan.1.4.363.dylib $P/lib/libvulkan.1.4.363.dylib
add "$NVK/libvulkan_nouveau.dylib" libvulkan_nouveau.dylib $P/lib/libvulkan_nouveau.dylib
printf '{\n    "ICD": {\n        "api_version": "1.4.370",\n        "library_arch": "64",\n        "library_path": "%s/lib/libvulkan_nouveau.dylib"\n    },\n    "file_format_version": "1.0.1"\n}\n' $P > "$W/icd.json"
add "$W/icd.json" nvk-icd.json /usr/local/share/vulkan/icd.d/anathema_nvk_icd.x86_64.json
add "$W/vkl/LICENSE.txt" lic-loader.txt $P/LICENSES/Vulkan-Loader-LICENSE.txt
[ ! -f "$NVK/../mesa/docs/license.rst" ] || add "$NVK/../mesa/docs/license.rst" lic-mesa.rst $P/LICENSES/mesa-license.rst
add "$B/Contents/Resources/LICENSES/LLVM-LICENSE.TXT" lic-llvm.txt $X/Resources/LICENSES/LLVM-LICENSE.TXT
add "$B/Contents/Resources/LICENSES/SPIRV-Headers-LICENSE" lic-spirv.txt $X/Resources/LICENSES/SPIRV-Headers-LICENSE
add "$B/Contents/Info.plist" Info.plist $X/Info.plist
add "$B/Contents/Frameworks/libanametal.dylib" libanametal.dylib $X/Frameworks/libanametal.dylib
add "$B/Contents/MacOS/AnathemaMetalGate" AnathemaMetalGate $X/MacOS/AnathemaMetalGate
cp "$here/install.sh" "$O/i"; cp "$here/run.sh" "$O/m"; for p in mtldevs mtltest rttest r2test mtlwin mtlbench mtlpic; do cp "$W/metal/$p" "$O/bin/"; done
python3 "$m27/metal/tests/gen.py" "$W/cases" > "$W/log/cases"; tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner -I "gzip -n" -cf "$O/cases.tgz" -C "$W" cases
# macOS opens nothing that has no signature (one made by the linker, ad hoc, is enough), and 27.3's dyld nothing whose names don't start at a multiple of 8
for f in "$O"/bin/* "$O"/files/*.dylib "$O/files/AnathemaMetalGate"; do h=$(llvm-objdump --macho --private-headers "$f"); grep -q LC_CODE_SIGNATURE <<< "$h" || die "$(basename "$f") is not signed"
	n=$(awk '$1 == "stroff" { print $2; exit }' <<< "$h"); [ -n "$n" ] && [ $((n % 8)) = 0 ] || die "$(basename "$f"): dyld would refuse it, the names are at $n"; done
! grep -rlF -e "$W" -e "$HOME" "$O" || die "a private path is in these files"
(cd "$O" && find . -type f ! -name SHA256 | sort | xargs sha256sum > SHA256 && ls -l . bin files)
sha256sum "$W/AnathemaMetalNub.kext/Contents/MacOS/AnathemaMetalNub"
