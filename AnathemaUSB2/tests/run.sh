#!/bin/bash
# host tests of AnathemaUSB2.cpp: ASan with UBSan, then TSan.   SRC=FILE: another AnathemaUSB2.cpp (an old one must fail)
set -e
here=$(cd "$(dirname "$0")" && pwd); t=$(mktemp -d); mkdir -p "$t/IOKit" "$t/x/tests" "$t/shared"
for h in IOBufferMemoryDescriptor IODMACommand IOLib IOLocks IOMapper; do echo '#include "fake_iokit.h"' > "$t/IOKit/$h.h"; done
cp "$here"/fake_iokit.h "$here"/usb2_test.cpp "$t/x/tests/"; cp "${SRC:-$here/../AnathemaUSB2.cpp}" "$t/x/AnathemaUSB2.cpp"; cp "$here/../../shared/dma_low.h" "$here/../../shared/anx_off.h" "$t/shared/"
rc=0
for s in address,undefined thread; do
	${CXX:-clang++} -std=gnu++17 -g -O2 -Wall -Wno-unused-function -pthread -fsanitize=$s -fno-sanitize-recover=undefined -I"$t" -I"$t/x/tests" "$t/x/tests/usb2_test.cpp" -o "$t/test" && "$t/test" || rc=1
done
rm -r "$t"
exit $rc
