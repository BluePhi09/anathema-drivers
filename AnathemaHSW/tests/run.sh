#!/bin/bash
# host tests of the portable core and of the user client's backend on the simulated chip; OUT = where the programs go
set -e
cd "$(dirname "$0")"; B=${OUT:-.}
F="-std=gnu++17 -g -O1 -Wall -fsanitize=address,undefined"
${CXX:-c++} $F hgt_test.cpp ../hgt.cpp ../hgt_eu.cpp ../hgt_parse.cpp -o "$B/hgt_test"
${CXX:-c++} $F accel_test.cpp ../accel_hsw.cpp ../hgt.cpp ../hgt_eu.cpp ../hgt_parse.cpp -o "$B/accel_test"
${CXX:-c++} $F cut_test.cpp ../hgt.cpp ../hgt_eu.cpp ../hgt_parse.cpp -o "$B/cut_test"
${CXX:-c++} $F parse_test.cpp ../hgt_parse.cpp -o "$B/parse_test"
${CXX:-c++} $F desk_test.cpp -o "$B/desk_test"
"$B/desk_test"
"$B/hgt_test" "$@"
"$B/cut_test" "$@"
"$B/accel_test"
mkdir -p "$B/inc/IOKit" "$B/inc/sys"; for h in IOKit/IOLib IOKit/IOLocks IOKit/IOUserClient sys/kauth sys/proc; do echo '#include "limit_kern.h"' > "$B/inc/$h.h"; done
${CXX:-c++} $F -DAGPU_USER_QUARTERS=3 -DAGPU_USER_ID=hswUserOf -I"$B/inc" -I. limit_test.cpp -o "$B/limit_test"
"$B/limit_test"

"$B/parse_test" 5
