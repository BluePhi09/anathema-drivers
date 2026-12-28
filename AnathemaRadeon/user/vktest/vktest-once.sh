#!/bin/sh
# Runs vktest step by step, once, when the GPU was started for programs (boot argument radeonapps=1), and keeps the
# output in /Library/Logs/anathema-vktest.log. The marker is written before the first step, so a hang or panic does not
# repeat at the next boot; delete it (vktest-ran-9) to run again. ANVK_* are for the host test.
P=${ANVK_DIR:-/Library/Anathema/Vulkan}
LOG=${ANVK_LOG:-/Library/Logs/anathema-vktest.log}
args=${ANVK_BOOTARGS-$(sysctl -n kern.bootargs)}
case " $args " in *" radeonapps=1 "*|*" radeonapps=2 "*) ;; *) exit 0 ;; esac
[ -e "$P/vktest-ran-9" ] && exit 0
: > "$P/vktest-ran-9" || exit 1
say() { echo "$(date '+%H:%M:%S') $*" >> "$LOG"; sync; }
say "vktest-once: waiting ${ANVK_SETTLE:-60} s for the system to settle"
sleep "${ANVK_SETTLE:-60}"
for stop in list device fill copy compute; do
    say "vktest --stop-after $stop"
    ANDRM_DEBUG=1 "$P/bin/vktest" --stop-after "$stop" >> "$LOG" 2>&1 &
    pid=$!
    n=0
    while kill -0 $pid 2>/dev/null; do
        if [ $n -ge "${ANVK_LIMIT:-60}" ]; then
            say "vktest-once: no result after $n s, stopping here"
            kill -9 $pid 2>/dev/null
            exit 1
        fi
        sleep 1
        n=$((n + 1))
        sync
    done
    wait $pid
    r=$?
    say "vktest --stop-after $stop: exit $r"
    [ $r = 0 ] || exit 1
done
say "vktest-once: all steps passed"
# the first look for a Metal device, where the Metal package is installed (boot-arg anametal=1, AnathemaAccel.kext)
M=${ANVK_METAL:-/Library/Anathema/Metal}
case " $args " in *" anametal=1 "*)
    if [ -x "$M/mtldevs" ]; then
        say "mtldevs"
        ANATHEMA_METAL=1 "$M/mtldevs" >> "$LOG" 2>&1 &
        pid=$!
        n=0
        while kill -0 $pid 2>/dev/null && [ $n -lt "${ANVK_LIMIT:-60}" ]; do sleep 1; n=$((n + 1)); sync; done
        kill -9 $pid 2>/dev/null && say "mtldevs: no result after $n s"
        wait $pid
        say "mtldevs: exit $?"
    fi ;;
esac
# the first drawing on the GPU, where the package carries vkgfx (upstream's Venus test built against RADV)
[ -x "$P/bin/vkgfx" ] || exit 0
for t in info compute render xfer; do
    say "vkgfx $t"
    out=
    [ $t = render ] && out=/Library/Logs/anathema-render.ppm
    "$P/bin/vkgfx" $t $out >> "$LOG" 2>&1 &
    pid=$!
    n=0
    while kill -0 $pid 2>/dev/null; do
        if [ $n -ge "${ANVK_LIMIT:-60}" ]; then
            say "vkgfx $t: no result after $n s, stopping here"
            kill -9 $pid 2>/dev/null
            exit 1
        fi
        sleep 1
        n=$((n + 1))
        sync
    done
    wait $pid
    say "vkgfx $t: exit $?"
done
