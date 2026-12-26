# for a list of tests, sourced: goes on after a red one, names all of them at the end and then ends with 1. Under set -e everything
# behind the first red test was silently left out. A test that didn't compile is red too
RED=()
red_at() { RED+=("$1:$2: ${3:0:150}${m:+ [${m%% *}]}${card:+ [$card]}"); echo "RED $1:$2" >&2; }
red_end() {
	local rc=$?; trap - ERR
	[ ${#RED[@]} = 0 ] || { echo "RED, ${#RED[@]} in $1:"; printf '  %s\n' "${RED[@]}"; rc=1; } >&2
	return $rc
}
trap 'red_at "${BASH_SOURCE[0]}" $LINENO "$BASH_COMMAND"' ERR
trap 'exit 130' INT TERM
