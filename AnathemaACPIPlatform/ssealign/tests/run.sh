#!/bin/sh
# Host tests of the handler on x86_64 Linux: run.sh [ROUNDS per instruction] [fuzz seconds]
set -e
cd "$(dirname "$0")"
CC=${CC:-clang}; out=${OUT:-$(mktemp -d)}
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
src="../decode.c ../step.c ../image.c ../run.S"
$CC -O2 -Wall -Wextra -Wno-missing-field-initializers -mno-mmx -mno-sse -no-pie -fno-pie cpu_test.c $src -o "$out/cpu_test"
"$out/cpu_test" "${1:-20000}"
# as on a processor whose cpuid keeps quiet about all it has beyond SSE2
"$out/cpu_test" 200 1 0x1fe
# the kernel side against hostile programs, then every guard taken out once
$CC -g -O1 -Wall -Wextra -Werror -Wno-format -DSA_HOST -mno-mmx $SAN trap_test.c $src -o "$out/trap_test"
"$out/trap_test"
python3 mutate.py
$CC -g -O1 -Wall -Wextra -DSTANDALONE $SAN fuzz.c $src -o "$out/fuzz_loop"
"$out/fuzz_loop" 3000000
if [ "${2:-0}" -gt 0 ]; then
	$CC -g -O1 $SAN -fsanitize=fuzzer fuzz.c $src -o "$out/fuzz"
	mkdir -p "$out/corpus"
	"$out/fuzz" -max_total_time="$2" -max_len=256 -print_final_stats=1 "$out/corpus" 2>&1 | tail -12
fi
