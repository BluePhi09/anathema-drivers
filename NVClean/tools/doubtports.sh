#!/bin/bash
# doubtports.sh OGKM: the registers a read changes, from NVIDIA's own headers: every name there that is a data port, a FIFO or a lock has to be one nvc_doubt_port
# (src/nvos/doubt.h) knows, or a lost read of it would be repeated. A new release of theirs with another kind of name fails here.
# SPDX-License-Identifier: MIT
set -euo pipefail
H=$(cd "$(dirname "$0")/.." && pwd); R=$1/src/common/inc/swref/published
T=$(mktemp -d); trap 'rm -r "$T"' EXIT
# registers only (4R, 4A), with their addresses; X and CMINION are the switches' chips, PF0's mailbox lock is in PCI configuration space, IMEMC and the like only set the place
grep -rhE '^#define +NV_[A-Z0-9_]*((I|D|E)MEM[DT]|FIFO_DATA|MUTEX|SEMAPHORE_ACQUIRE|_POP)(_[A-Z]+)?(\([a-z]\))? .*/\* *[-RWC]{2}[-IXVC]?4[RA] *\*/' "$R" --include='*.h' |
	grep -vE 'NV_(CMINION|SOE)|NV_PF0_|PRIV_LEVEL_MASK' | sed -E 's|/\*.*||; s/^#define +//' | sort -u > "$T/list"
[ "$(wc -l < "$T/list")" -ge 6 ] || { echo "doubtports: FAILED, only $(wc -l < "$T/list") names found in $R" >&2; exit 1; }
{
	echo '#include <stdio.h>'; echo "#include \"$H/src/nvos/doubt.h\""
	echo 'static int bad, n; static void is(const char *w, unsigned a) { n++; if (!nvc_doubt_port(a)) { bad++; printf("doubtports: FAILED, %s (0x%x) would be read again\n", w, a); } }'
	echo 'int main(void) { unsigned i, b; static const unsigned falcon[] = { 0x110000, 0x840000, 0x10a000, 0x848000, 0x8f2000, 0x9a4000 };'
	while read -r name at; do
		case $name in
		*'('*) echo "for (i = 0; i < 4; i++) { unsigned a = $at; for (b = 0; b < (a < 0x1000 ? 6 : 1); b++) is(\"$name\", a + (a < 0x1000 ? falcon[b] : 0)); }" ;;
		*) echo "is(\"$name\", $at);" ;;
		esac
	done < <(sed -E 's/\((i)\) +/(\1) /; s/^([A-Z0-9_]+(\([a-z]\))?) +/\1 /' "$T/list")
	echo 'if (!bad) { printf("doubtports: ok, %d addresses of '"$(cut -d' ' -f1 "$T/list" | sort -u | wc -l)"' names\n", n); }
	return bad != 0; }'
} > "$T/t.c"
cc -std=gnu11 -Wall -o "$T/t" "$T/t.c"
"$T/t"
