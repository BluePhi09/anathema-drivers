#!/bin/bash
# Host tests: run.sh [FIRMWARE [seeds]]   (see oracle/run.sh for the folder, Qualcomm's and MediaTek's files in it too; without it only the files made by hand)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d); trap 'rm -r -- "$tmp"' EXIT
${CC:-gcc} -Wall -Wextra -Werror -o "$tmp/id" "$here/test_id.c"
"$tmp/id"
${CC:-gcc} -Wall -Wextra -Werror -o "$tmp/name" "$here/test_name.c"
"$tmp/name"
${CC:-gcc} -Wall -Wextra -Werror -o "$tmp/board" "$here/test_board.c"
"$tmp/board"
${CC:-gcc} -Wall -Wextra -Werror -o "$tmp/sleep" "$here/test_sleep.c"
"$tmp/sleep"
${CC:-gcc} -Wall -Wextra -Werror -o "$tmp/watch" "$here/test_watch.c"
"$tmp/watch"
python3 "$here/mkswitch.py" "$tmp/switch_cases.h"
${CC:-gcc} -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror -I"$tmp" -o "$tmp/switch" "$here/test_switch.c"
"$tmp/switch"
for t in settle hand btfw mtk qca; do
	${CC:-gcc} -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror -Wno-format-truncation \
	    -o "$tmp/$t" "$here/test_$t.c" "$here/model.c" "$here"/../btfw.c "$here"/../btfw_intel.c "$here"/../btfw_rtl.c "$here"/../btfw_mtk.c "$here"/../btfw_qca.c
done
[ -n "${ONLY:-}" ] || "$tmp/settle"
[ -n "${ONLY:-}" ] || "$tmp/hand"
case ${ONLY:-mtk} in mtk) "$tmp/mtk" ${1:+"$1"} ;; esac
case ${ONLY:-qca} in qca) "$tmp/qca" ${1:+"$1" "$here/expected-qca.txt"} ;; esac
[ -z "${ONLY:-}" ] || exit 0
[ $# -gt 0 ] || exit 0
for s in $(seq 1 "${2:-1}"); do "$tmp/btfw" "$1" "$here/expected.txt" "$s"; done
