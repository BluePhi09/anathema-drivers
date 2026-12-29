# judge.sh, for the lists of mutants, sourced: what the run of one mutant says. Caught is only what the test NOTICED: it ended red and said why.
# A run that was cut short or died without a word shows nothing about the mutant; the lists used to count both as caught.
#	VARIABLES=... judge WHAT LOG SECONDS COMMAND...		0: noticed, SEEN says by what; 1: not, and it has said so
# SECONDS are the processor's, for a loaded computer is slow and that is no result; by the clock it's five times that, 1500 s at least (CLOCK=).
# A mutant whose fault IS a hang has "(hangs)" at the end of its name. It has to say something too or use up all SECONDS, which no load does for
# it: the unchanged driver, which must have passed before, needs a small part of them.
NOTICED='^ *FAIL|^FAULT|^card:|Sanitizer|runtime error|KIT|kit: |complains|fit behind|^UNSET'
judge() {
	local what=$1 log=$2 cpu=$3 clock r; shift 3; clock=${CLOCK:-$((cpu > 300 ? cpu * 5 : 1500))}
	(ulimit -St "$cpu"; exec timeout "$clock" "$@") > "$log" 2>&1; r=$?
	SEEN=$(grep -aEm1 "$NOTICED" "$log" | cut -c1-110)
	[ $r != 0 ] || { echo "NOT caught: $what"; return 1; }
	[ -z "$SEEN" ] || return 0
	case $r,$what in
	152,*'(hangs)') SEEN="no end in $cpu s of the processor" ;;
	124,*|137,*|142,*|143,*|152,*) echo "NO RESULT, ran out of time ($r): $what"; return 1 ;;
	*) echo "NO RESULT, ended with $r without a word: $what"; return 1 ;;
	esac
} 2> /dev/null
