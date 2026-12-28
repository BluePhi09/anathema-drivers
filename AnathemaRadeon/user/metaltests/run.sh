#!/bin/sh
# In macOS, as root, with this folder's programs in /tmp/metaltests (a TEST machine): both tests, one line each
cd /tmp/metaltests || exit 2
./memory; m=$?
chown root:wheel org.anathema.frame11.plist; rm -f frame.out frame.err
launchctl bootout system/org.anathema.frame11 2>/dev/null # left by a run that was stopped
launchctl bootstrap system "$PWD/org.anathema.frame11.plist" || exit 2
i=0
while [ $i -lt 100 ] && ! launchctl print system/org.anathema.frame11 | grep -q 'last exit code = [0-9]'; do sleep 1; i=$((i + 1)); done
f=$(launchctl print system/org.anathema.frame11 | sed -n 's/.*last exit code = \([0-9]*\).*/\1/p'); launchctl bootout system/org.anathema.frame11
cat frame.out frame.err
echo "memory rc $m, two processes rc ${f:-none}"
[ "$m" = 0 ] && [ "$f" = 0 ]
