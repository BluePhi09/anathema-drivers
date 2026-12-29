#!/bin/bash
# host tests of AnathemaFB, each without optimization, with it (warnings differ) and with the sanitizers; CXX=clang++ for clang
set -e
cd "$(dirname "$0")"
T=$(mktemp -d); trap 'rm -r "$T"' EXIT
bash ./glue_parts.sh "$T"
# hw_test.cpp brings the bit of IOKit it needs itself
for f in IOKit/IOLib.h IOKit/IOMemoryDescriptor.h IOKit/IOBufferMemoryDescriptor.h IOKit/pci/IOPCIDevice.h IOKit/IOReturn.h IOKit/IOLocks.h IOKit/IOPlatformExpert.h libkern/OSAtomic.h IOKit/IOMessage.h IOKit/IOWorkLoop.h; do
	mkdir -p "$T/kit/${f%/*}"; : > "$T/kit/$f"
done
for o in -O0 -O2 -O3 "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"; do
	for t in "test.cpp" "svga_test.cpp" "vmrpc_test.cpp" "busymarks_test.cpp" "flip_test.cpp" "panel_pwm_test.cpp" "cached_map_test.cpp" "park_test.cpp" "awake_test.cpp" "sleep_order_test.cpp" "colour_test.cpp" "../shared/tests/colour_table_test.cpp" "intel_colour_test.cpp" "card_read_test.cpp" "glue_test.cpp -pthread -I$T" "hw_test.cpp -I$T/kit" "guest_account_test.cpp" "user_copy_test.cpp" "v3d_checks_test.cpp" "idisp_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp" "idisp_gen9_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp" "idisp_two_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp" "idisp_hsw_two_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp" "idisp_three_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp" "idisp_modes_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp" "adisp_test.cpp adisp.cpp" "amd_test.cpp adisp.cpp -I$T/kit"; do
		echo "== ${CXX:-c++} $o ${t%% *}"
		# shellcheck disable=SC2086
		${CXX:-c++} -std=gnu++17 -Wall -Wextra -Werror -Wno-multichar -mno-red-zone $o $t -o "$T/t"
		"$T/t"
	done
	# the checker of VMware's 3D commands (svga3d_mutants.py takes its checks out one by one)
	echo "== ${CXX:-c++} $o svga3d_check_test.cpp svga3d_objects_test.cpp svga3d_card_test.cpp"
	for t in svga3d_check_test.cpp svga3d_objects_test.cpp svga3d_card_test.cpp; do
		# shellcheck disable=SC2086
		${CXX:-c++} -std=gnu++17 -Wall -Wextra -Werror -Wno-address-of-packed-member -Wno-missing-field-initializers $o $t -o "$T/t"
		"$T/t"
	done
	# the exchange of the memory behind macOS's mappings, with xnu's rules for it (hosttest/colour)
	echo "== ${CXX:-c++} $o colour_screen_test.cpp"
	# shellcheck disable=SC2086
	${CXX:-c++} -std=gnu++17 -Wall -Wextra -Werror -Wno-unused-parameter -Ihosttest/colour $o -fno-sanitize=vptr colour_screen_test.cpp -o "$T/t"
	"$T/t"
	# the virtio driver's own code against a device that is gone, silent or odd, and without memory (hosttest/ stands in for IOKit)
	echo "== ${CXX:-c++} $o virtio_fault_test.cpp"
	# shellcheck disable=SC2086
	${CXX:-c++} -std=gnu++17 -Wall -Werror -Wno-multichar -Wno-address-of-packed-member -Ihosttest $o virtio_fault_test.cpp edid.cpp -o "$T/t"
	"$T/t"
done
for o in -O2 "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"; do
	echo "== ${CC:-cc} $o edid_modes_test.c"
	# shellcheck disable=SC2086
	${CC:-cc} -std=c11 -Wall -Wextra -Werror $o ../shared/tests/edid_modes_test.c -o "$T/t"
	"$T/t"
done
bash ./panel_pwm_test.sh
bash ./panel_light_test.sh
echo "all ok"
