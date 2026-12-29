#!/bin/bash
# Builds NVClean.kext on Linux (clang/LLVM 17 or later, make, xz, zstd, git, curl).
#
#   ./build.sh            -> $NVC_WORK/NVClean.kext   (NVC_WORK defaults to ~/nvw)
#
# Needs anathema-kextld (from the Anathema repository: cargo build --release -p anathema-kextld); point
# ANATHEMA_KEXTLD at it. NVIDIA's sources and MacKernelSDK are fetched at pinned versions into $NVC_WORK, the GSP
# firmware from NVIDIA's driver package (tools/fetch_firmware.sh, checked by SHA-256). None of it is committed here.
# SPDX-License-Identifier: MIT
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
W=${NVC_WORK:-$HOME/nvw}
J=${JOBS:-$(nproc)}
NV_TAG=620.70.06
SDK_COMMIT=3f750085caa17ec3a7880f11c11bf4f48cd6a164
KEXTLD=${ANATHEMA_KEXTLD:-$W/target/release/anathema-kextld}
mkdir -p "$W"

# ---- sources -----------------------------------------------------------------------------------------------------
if [ ! -d "$W/ogkm" ]; then
	git clone -q --depth 1 --branch "$NV_TAG" https://github.com/NVIDIA/open-gpu-kernel-modules.git "$W/ogkm"
fi
[ "$(git -C "$W/ogkm" describe --tags 2>/dev/null)" = "$NV_TAG" ] || { echo "ogkm is not at $NV_TAG" >&2; exit 1; }
if [ ! -d "$W/MacKernelSDK" ]; then
	git clone -q https://github.com/acidanthera/MacKernelSDK.git "$W/MacKernelSDK"
	git -C "$W/MacKernelSDK" checkout -q "$SDK_COMMIT"
fi
[ "$(git -C "$W/MacKernelSDK" rev-parse HEAD)" = "$SDK_COMMIT" ] || { echo "MacKernelSDK is not at $SDK_COMMIT" >&2; exit 1; }
# NVC_NO_FIRMWARE=1: a build to be distributed carries no NVIDIA firmware (owner policy: NVIDIA's licence lets its
# binaries be redistributed only on its terms); the driver then reads every image from /private/var/db/nvclean, put
# there on the user's own machine (README). A local build embeds Turing's images, as before.
if [ "${NVC_NO_FIRMWARE:-0}" = 1 ]; then
	export NVC_EMBED=""
else
	{ [ -f "$W/fw/gsp_tu10x.bin" ] && [ -f "$W/fw/ucodes_ga10x.bin" ]; } || "$HERE/tools/fetch_firmware.sh" "$W/fw"
fi
# (one command a line: set -e does not see a failure before &&)
# host checks: the family and register tables, and the page-table decoding, on this machine before anything is built
cc -O1 -Wall -o "$W/hostcheck" "$HERE/tools/hostcheck.c"
"$W/hostcheck"
c++ -std=gnu++17 -O1 -Wall -Wno-unused-parameter -I"$HERE/tools/synccheck" -o "$W/synccheck" "$HERE/tools/synccheck.cpp" \
	"$HERE/src/kext/gpusync.cpp"
"$W/synccheck"
cc -std=gnu11 -O1 -Wall -o "$W/semacheck" "$HERE/tools/semacheck.c" -lpthread
"$W/semacheck"
c++ -std=gnu++17 -O1 -Wall -Wno-multichar -o "$W/scancheck" "$HERE/tools/scancheck.cpp"
"$W/scancheck"
c++ -std=gnu++17 -O1 -Wall -Wextra -o "$W/accelstatecheck" "$HERE/tools/accelstatecheck.cpp"
"$W/accelstatecheck"
c++ -std=gnu++17 -O1 -Wall -Wextra -o "$W/strikescheck" "$HERE/tools/strikescheck.cpp"
"$W/strikescheck"
c++ -std=gnu++17 -O1 -Wall -Wextra -o "$W/sleepcheck" "$HERE/tools/sleepcheck.cpp"
"$W/sleepcheck"
c++ -std=gnu++17 -O1 -Wall -Wextra -o "$W/bootpiccheck" "$HERE/tools/bootpiccheck.cpp"
"$W/bootpiccheck"
c++ -std=gnu++17 -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -o "$W/keepcheck" "$HERE/tools/keepcheck.cpp"
"$W/keepcheck"
bash "$HERE/tools/faultcheck/run.sh" "$W"
bash "$HERE/tools/queuecheck/run.sh" "$W"
c++ -std=gnu++17 -O1 -Wall -Wextra -o "$W/cutaddrcheck" "$HERE/tools/cutaddrcheck.cpp"
"$W/cutaddrcheck"
cc -std=gnu11 -O1 -Wall -Wextra -o "$W/doubtcheck" "$HERE/tools/doubtcheck.c" -lpthread
"$W/doubtcheck"
cc -std=gnu11 -O1 -Wall -Wextra -o "$W/plugcheck" "$HERE/tools/plugcheck.c"
"$W/plugcheck"
cc -std=gnu11 -O1 -Wall -Wextra -o "$W/gatecheck" "$HERE/tools/gatecheck.c" -lpthread
"$W/gatecheck"
cc -std=gnu11 -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -o "$W/pmcheck" "$HERE/tools/pmcheck.c"
"$W/pmcheck"
cc -std=gnu11 -O1 -Wall -Wextra -o "$W/modescheck" "$HERE/tools/modescheck.c"
"$W/modescheck"
make -s -f "$HERE/build/nvos.mk" NV="$W/ogkm" OUT="$W/out/nvos" "$W/out/nvos/plugsim"
"$W/out/nvos/plugsim"
make -s -f "$HERE/build/nvos.mk" NV="$W/ogkm" OUT="$W/out/nvos" "$W/out/nvos/swapsim"
"$W/out/nvos/swapsim"
make -s -f "$HERE/build/nvos.mk" NV="$W/ogkm" OUT="$W/out/nvos" "$W/out/nvos/headsim"
"$W/out/nvos/headsim"
bash "$HERE/tools/doubtports.sh" "$W/ogkm"
make -s -f "$HERE/build/nvos.mk" NV="$W/ogkm" OUT="$W/out/nvos" "$W/out/nvos/accelcheck"
"$W/out/nvos/accelcheck"
make -s -f "$HERE/build/nvos.mk" NV="$W/ogkm" OUT="$W/out/nvos" "$W/out/nvos/gputestcheck"
"$W/out/nvos/gputestcheck"
# its limits on how fast something goes only warn here: a computer that is busy with other work isn't a fault in the driver. The test by itself
# (tools/clientcheck/run.sh), or a build with NVC_SPEED=strict, fails on them
export NVC_SPEED=${NVC_SPEED:-warn}
"$HERE/tools/clientcheck/run.sh" "$W"
bash "$HERE/tools/abicheck.sh"
FAMILY=gb205 "$W/out/clientcheck/clientcheck"
FAMILY=turing "$W/out/clientcheck/clientcheck"
FAMILY=ampere "$W/out/clientcheck/clientcheck"
FAMILY=ada "$W/out/clientcheck/clientcheck"
bash "$HERE/tools/adacheck/run.sh" "$W"
[ -x "$KEXTLD" ] || { echo "anathema-kextld not found at $KEXTLD (set ANATHEMA_KEXTLD)" >&2; exit 1; }

# ---- NVIDIA's code and the OS layer under it (NVIDIA headers) ----------------------------------------------------
O=$W/out
make -s -f "$HERE/build/nvrm.mk" NV="$W/ogkm" OUT="$O/rm" -j"$J"
make -s -f "$HERE/build/nvkms.mk" NV="$W/ogkm" OUT="$O/kms" -j"$J"
make -s -f "$HERE/build/nvos.mk" NV="$W/ogkm" OUT="$O/nvos" -j"$J"

# ---- the IOKit side (MacKernelSDK headers) -----------------------------------------------------------------------
S=$W/MacKernelSDK/Headers
K=$O/kext
mkdir -p "$K"
F=(-target x86_64-apple-macos12 -mkernel -fno-builtin -nostdinc "-I$S" "-I$HERE/../AnathemaAccel" -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -O2
   -Wall -Wno-unused-parameter -Wno-inconsistent-missing-override "-ffile-prefix-map=$HERE=nvclean")
# MacKernelSDK has no i386/trap.h: the fix for its trap macro (an LLVM clang need) applies only where the header exists
[ -f "$S/i386/trap.h" ] && F+=(-include "$HERE/build/xnu_trap.h")
# AnathemaFB keeps a copy of the display pipe's contract (the stick builds its folder alone): the two must not drift
cmp -s "$HERE/../AnathemaAccel/AnaScanout.h" "$HERE/../AnathemaFB/AnaScanout.h" ||
	{ echo "AnathemaFB/AnaScanout.h differs from AnathemaAccel/AnaScanout.h: copy it over" >&2; exit 1; }
# the build's identity in the record: unfinished starts are counted per build (a hash of the sources)
BID=$(cd "$HERE" && find src build build.sh ../AnathemaAccel/AnaScanout.h -type f | LC_ALL=C sort | xargs cat | sha256sum | cut -c1-12)
F+=("-DNVC_BUILD_ID=\"$BID\"")
# the kernel stack is 16 KiB and RM's calls nest deeply under the GPU user client's
for f in mk keep persist accelkeep panic bootpic gpu fb gpusync gpulimit surffence scanpipe cardcopy gpuclient; do
	case $f in gpusync | gpulimit | surffence | gpuclient) FL=384 ;; *) FL=1024 ;; esac
	clang++ "${F[@]}" -Wframe-larger-than=$FL -Werror=frame-larger-than= -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -mllvm -disable-atexit-based-global-dtor-lowering \
		-c "$HERE/src/kext/$f.cpp" -o "$K/$f.o"
done
for f in info kmod_glue; do clang "${F[@]}" -c "$HERE/src/kext/$f.c" -o "$K/$f.o"; done

# ---- firmware ------------------------------------------------------------------------------------------------------
"$HERE/tools/embed_firmware.sh" "$W/fw" "$O/fw"
(cd "$O/fw" && clang -target x86_64-apple-macos12 -c firmware.s -o firmware.o)
clang -target x86_64-apple-macos12 -mkernel -ffreestanding -nostdinc "-I$S" "-I$HERE/src" -O2 -c "$O/fw/firmware_table.c" \
	-o "$O/fw/firmware_table.o"

# ---- link and bundle -------------------------------------------------------------------------------------------------
OBJS=("$O/rm/nv-kernel.o" "$O/kms/nv-modeset-kernel.o" "$O/kms/shaders.o" "$O/kms/kapi_mem.o" "$O"/nvos/*.o "$K"/*.o "$O/fw/firmware.o"
      "$O/fw/firmware_table.o")
"$KEXTLD" -o "$O/NVClean" "${OBJS[@]}"
B=$W/NVClean.kext
rm -rf "$B"
mkdir -p "$B/Contents/MacOS"
cp "$HERE/src/kext/Info.plist" "$B/Contents/"
cp "$O/NVClean" "$B/Contents/MacOS/"

# ---- checks ----------------------------------------------------------------------------------------------------------
# no build paths, user or host names in the binary
"$HERE/tools/leakcheck.sh" "$O/NVClean" "$HERE/src" "$W/ogkm" "$HOME" "$W" || exit 1
if [ "${NVC_NO_FIRMWARE:-0}" = 1 ]; then
	# nothing of NVIDIA's firmware may be in it: no embedded image (the names in the table are only the pins')
	if grep -q incbin "$O/fw/firmware.s"; then
		echo "NVC_NO_FIRMWARE=1 but firmware is embedded" >&2; exit 1
	fi
	echo "NVClean.kext: no NVIDIA firmware inside (NVC_NO_FIRMWARE=1): it reads it from /private/var/db/nvclean"
fi
echo "NVClean.kext: $(du -sh "$B" | cut -f1) in $B"
