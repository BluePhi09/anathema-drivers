#!/bin/bash
# SPDX-License-Identifier: MIT
# The ring code of AnathemaBGE and AnathemaMSK with ring indices from the card's memory that no chip should write.
cd "$(dirname "$0")/../.." || exit 1
out=$(mktemp -d) bad=0
mkdir -p "$out"/{IOKit,libkern,sys,machine,mach}
for h in IOKit/IOLib.h libkern/OSByteOrder.h libkern/OSAtomic.h machine/endian.h mach/mach_time.h; do echo '#include "fakekit.h"' > "$out/$h"; done
echo '#include <errno.h>' > "$out/sys/errno.h"
for d in "BGE bge brgphy" "MSK msk eephy"; do
	set -- $d
	${CXX:-clang++} -std=gnu++17 -g -O1 -fsanitize=address -w -fpermissive -I"$out" -Itests/net -IAnathema$1 tests/ring/$2.cpp Anathema$1/$3.cpp -o "$out/t" &&
		{ echo -n "$1 "; timeout 60 "$out/t"; } || bad=1
done
rm -r "$out"
exit $bad
