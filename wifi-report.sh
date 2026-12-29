#!/bin/sh
# Writes wifi-report.txt next to this script (or to the file named): did our Wi-Fi driver start its card, find networks and join one?
#   sudo sh wifi-report.sh [FILE]      after joining a network the usual way, in System Settings
# It copies nothing: every line is made here from the fields listed below. No network name, no address of an access point, of this computer or
# of its card, no password and no user name can get in, also not hashed. Nothing is sent anywhere. Read the file before you give it to someone.
# For a test: WIFI_REPORT_TEST=DIR takes DIR/log, DIR/pci and DIR/airport instead of the system.
set -u
out=${1:-$(cd "$(dirname "$0")" && pwd)/wifi-report.txt}; t=${WIFI_REPORT_TEST:-}
[ -n "$t" ] || [ "$(id -u)" = 0 ] || { echo "wifi-report: start it with sudo"; exit 1; }
klog() { if [ -n "$t" ]; then cat "$t/log"; else   # the system log goes back further, but is not written on every system: whichever has more of our lines
    since=$(sysctl -n kern.boottime | sed 's/.*[{] sec = \([0-9]*\),.*/\1/')
    a=$(/usr/bin/log show --start "$(date -r "$since" '+%Y-%m-%d %H:%M:%S')" --style compact --predicate 'process == "kernel" AND (eventMessage CONTAINS "AnathemaWiFi: " OR eventMessage CONTAINS "rtw89: " OR eventMessage CONTAINS "rtw88: " OR eventMessage CONTAINS "ath9k: " OR eventMessage CONTAINS "ath10k: " OR eventMessage CONTAINS "dvm: ")' 2>/dev/null | grep -E 'AnathemaWiFi: |rtw8[89]: |ath(9|10)k: |dvm: ')
    b=$(dmesg 2>/dev/null | grep -E 'AnathemaWiFi: |rtw8[89]: |ath(9|10)k: |dvm: ')
    if [ "$(echo "$a" | wc -l)" -gt "$(echo "$b" | wc -l)" ]; then echo "$a"; else echo "$b"; fi
fi; }
pci() { if [ -n "$t" ]; then cat "$t/pci"; else ioreg -r -c IOPCIDevice -d 1 -l -w0; fi; }
airport() { if [ -n "$t" ]; then cat "$t/airport"; else system_profiler SPAirPortDataType 2>/dev/null; fi; }
# our lines as fields; whatever is not recognised is only counted
facts() { awk '
/(rtw8[89]|ath9k|ath10k|dvm): / && !/AnathemaWiFi: / { card = /dvm: / ? "intel: " : /ath10k: / ? "qualcomm: " : /ath9k: / ? "atheros: " : "realtek: "; sub(/^.*(rtw8[89]|ath9k|ath10k|dvm): /, ""); n++; if ($0 ~ /^C2H log/) { other++; next }   # the lines of the chip maker: numbers only, checked all the same
	gsub(/([0-9a-fA-F][0-9a-fA-F]:)+[0-9a-fA-F][0-9a-fA-F]/, "(address)"); gsub(/[^ -~]/, ""); say(card substr($0, 1, 170)); next }
{ if (!sub(/^.*AnathemaWiFi: /, "")) next; n++ }
/^rtw8852(c_fw-2|a_fw-1) [0-9. ]+ up in [0-9]+ ms, (no )?MSI: [0-9]+ interrupts, [0-9]+ times work found by polling$/ { starts++; say("card started, firmware " $2 ", " $5 " ms, " $0); next }
/^scan: [0-9]+ networks, [0-9]+ of them on 5 GHz, strongest -?[0-9]+ dBm$/ { scans++; last = $2 + 0; if (last > most) most = last; strong = " (" $4 " on 5 GHz, strongest " $(NF - 1) " dBm)"; next }
/^scan: no network$/ { scans++; last = 0; strong = ""; next }
/^WLAN[.][0-9A-Z.-]+ up in [0-9]+ ms, (no )?MSI: [0-9]+ interrupts, [0-9]+ times work found by polling$/ { starts++; say("card started, firmware " $1 ", " $4 " ms, " $0); next }
/^iwlwifi-[0-9a-z]+-6[.]ucode up in [0-9]+ ms, (no )?MSI: [0-9]+ interrupts, [0-9]+ times work found by polling$/ { starts++; say("card started, firmware " $1 ", " $4 " ms, " $0); next }
/^rtw8[0-9a-z]+_fw[.]bin [0-9.]+ up in [0-9]+ ms, (no )?MSI: [0-9]+ interrupts, [0-9]+ times work found by polling$/ { starts++; say("card started, firmware " $2 ", " $5 " ms, " $0); next }
/^link up \((open network|WPA2-PSK, CCMP keys in the card)\)$/ { ups++; say("joined, channel " ch ": " $0); next }
/^join: network not found$/ { say("join failed: the network was not found"); next }
/^(deauthenticated|disassociated), reason [0-9]+$/ { say("sent away by the access point, reason " $NF); next }
/^(after 30 s: |off: |the (Realtek )?card did not start|no usable BAR2|no message-signalled|the card has had work|a second Realtek|the radio |the AP |authenticat(ed|ion)|associat(ed|ion)|4-way handshake|restarting|once more|no DMA|cannot use|[0-9]+ lines of the Realtek)[^"]*$/ {
	gsub(/([0-9a-fA-F][0-9a-fA-F]:)+[0-9a-fA-F][0-9a-fA-F]/, "(address)"); say(substr($0, 1, 230)); next }
/^MT792[0-9] ready \(chip 0x[0-9a-f]+ rev 0x[0-9a-f]+\)$/ { say("card started: " $0); next }
/^MediaTek 14c3:[0-9a-f]+, BAR0 [0-9]+ KiB, interrupt [A-Za-z ()]+$/ { say("card found: " $0); next }
/^firmware [0-9A-Za-z._ ()-]+ running$/                      { say($0); next }
/^MAC .*, [0-9]+ streams, /     { sub(/^MAC [^ ]*( \([^)]*\))?, */, ""); if ($0 ~ /^[0-9]+ streams, paths 0x[0-9a-f]+, widest channel [0-9]+$/) say("antennas: " $0); next }
/^regulatory: country [A-Z0-9][A-Z0-9] \(/                { if ($0 ~ /^[a-zA-Z0-9:(), -]+$/) say($0); next }
/^transmit power on channel [0-9]+: [-a-zA-Z0-9.(), ]+$/  { say($0); next }
/^scan [0-9]+ done: [0-9]+ networks seen(, [0-9]+ of them on 5 GHz, strongest -?[0-9]+ dBm)?$/                { scans++; if ($4 + 0 > most) most = $4 + 0; last = $4 + 0; if ($0 ~ /strongest/) strong = " (" $7 " on 5 GHz, strongest " $(NF - 1) " dBm)"; next }
/^joining ("|a network|on channel)/                                              { joins++; if (match($0, /on channel [0-9]+/)) ch = substr($0, RSTART + 11, RLENGTH - 11); next }
/^link up \((open network|WPA2-PSK, CCMP keys in the chip)\)$/ { ups++; say("joined, channel " ch ": " $0); next }
/^join: (".*"|the network \(a name of [0-9]+ bytes\) was) not found$/                                  { say("join failed: the network was not found"); next }
/^join: (".*"|the network) is on channel [0-9]+, which this driver does not use$/ { say("join failed: a channel this driver does not use"); next }
/^(deauthenticated|disassociated) by .*, reason [0-9]+$/  { say("sent away by the access point, reason " $NF); next }
/^the firmware lost the access point.s beacons /          { say("the firmware reported lost beacons: " ($0 ~ /leaving$/ ? "left" : "ignored")); next }
/^LAR: regulatory domain "[A-Z0-9][A-Z0-9]" \([a-z0-9 ,]+\), [0-9]+ channels$/ { say($0); next }
/^(Intel|Killer) Wi[-A-Za-z0-9 ()]+ \(8086:[0-9a-f]+\/[0-9a-f]+, [A-Za-z ]+\) hw_rev 0x[0-9a-f]+ rf_id 0x[0-9a-f]+, BAR0 [0-9]+ KiB, interrupt [-A-Za-z ()]+$/ { say("card found: " $0); next }
/^firmware iwlwifi-[-A-Za-z0-9.]+: [-A-Za-z0-9.\/]+::[0-9a-f]+, [0-9]+ sections/ { sub(/,.*/, ""); say($0); next }
/^NVM version 0x[0-9a-f]+, SKU 0x[0-9a-f]+, tx\/rx antennas 0x[0-9a-f]+\/0x[0-9a-f]+, [0-9]+ channels, LAR (on|off), MAC / { sub(/, MAC .*/, ""); say($0); next }
/^(LAR: country|LAR: regulatory domain) "[A-Z0-9][A-Z0-9]"[ a-z0-9(),]*$/ { say($0); next }
/^so far [0-9]+ frames received, [0-9]+ not taken: [0-9a-z ,]+$/ { sofar = $0; next }
/^8086:[0-9a-f]+: the Intel 8260\/8265 driver has never run on a real card: off without boot-arg anxwifi_8000=1$/ { say($0); next }
/^broadcasts under WPA2(:| in the first 30 s:) [0-9a-zA-Z ,;_=().\x27]+$/ { say($0); next }
/^group key [0-3] kept in the driver \((ok|failed)\)$/ { say($0); next }
/^link up \(WPA2-PSK, CCMP keys in the firmware\)$/ { ups++; say("joined, channel " ch ": " $0); next }
/^(4-way handshake|EAPOL-Key from|association |associated, AID|authentication |authenticated$|external supplicant|data queue|command [0-9a-f]+[.][0-9a-f]+|SCD_QUEUE|TLC: |rates: |PNVM|MAC clock|MSI-X|NIC not|INIT image|no (MSI|MAC address in|usable|INIT|beacon|news|access)|the (AP goes|AP.s network|card|radio|INIT|image loader|OTP|NVM|persistence|bus master|receive DMA)|firmware (REPLY|chunk|paging|reports)|critical|cooled|smart FIFO|time event|temperature|multicast|runtime|leaving:|draining|cannot (use|allocate)|backend stopped|restart of|followed the AP|message 3|scan: |(Intel|Killer) [-A-Za-z0-9 ]+ needs iwl)[^"]*$/ {
	gsub(/([0-9a-fA-F][0-9a-fA-F]:)+[0-9a-fA-F][0-9a-fA-F]/, "(address)"); say(substr($0, 1, 170)); next }
/^(firmware ALIVE|no ALIVE from the firmware|firmware error|power on: |[0-9]+ channels may be used|scan done)[^"]*$/ { say(substr($0, 1, 170)); next }
/^(no answer|firmware command|firmware refused|firmware download|firmware start|the firmware|the host|power on|power off|regulatory|transmit power|scan [0-9]+: no|join: the|join: firmware|no frame|an MT7920|this is|DMA|the machine|reset|(pairwise|group) key)[^"]*$/ {
	gsub(/([0-9a-fA-F][0-9a-fA-F]:)+[0-9a-fA-F][0-9a-fA-F]/, "(address)"); if ($0 ~ /^firmware assert/) $0 = "firmware assert"; say(substr($0, 1, 170)); next }
{ other++ }
function say(s) { if (seen[s]++) return; if (++k <= 120) print s }
END { print "scans finished: " scans + 0 ", networks found: " last + 0 " in the last" strong ", " most + 0 " at most"
      if (sofar) print sofar
      print "joins tried: " joins + 0 ", worked: " ups + 0; print "driver lines: " n + 0 ", of them not shown: " other + 0
      for (s in seen) if (seen[s] > 1 && s !~ /^(regulatory|transmit|realtek: (Firmware|loaded))/) print seen[s] " times: " s }'; }
{
    echo "== system"; date -u '+%Y-%m-%d'; if [ -z "$t" ]; then sw_vers -buildVersion; sysctl -n machdep.cpu.brand_string; fi
    echo "== Wi-Fi cards (class 0x028000)"
    pci | awk '/\+-o / { flush() } { n = split($0, q, "\""); if (n < 3) next }
	q[2] ~ /^(vendor-id|device-id|revision-id|subsystem-vendor-id|subsystem-id|class-code)$/ && match($0, /<[0-9a-f]+>/) { v[q[2]] = substr($0, RSTART + 1, 4) }
	q[2] == "class-code" && match($0, /<[0-9a-f]+>/) { c = substr($0, RSTART + 1, 6) }
	function le(x) { return substr(x, 3, 2) substr(x, 1, 2) }
	function flush() { if (c == "008002") { print le(v["vendor-id"]) ":" le(v["device-id"]) " rev " substr(v["revision-id"], 1, 2) " subsystem " le(v["subsystem-vendor-id"]) ":" le(v["subsystem-id"]); any = 1 }; c = ""; split("", v) }
	END { flush(); if (!any) print "none" }'
    [ -n "$t" ] || { echo "== our driver in this start"; kmutil showloaded 2>/dev/null | grep -oE 'net\.summyt\.anathema\.(wifi|io80211)' | sort -u | grep . || echo "not loaded"; }
    echo "== what the driver said"; klog | facts
    echo "== the network joined now, as macOS sees it"
    airport | awk '/Current Network Information:/ { on = 1 } /^ *(Other )?Local Wi-Fi Networks:/ { on = 0; o = 1 }
	on && /^ *PHY Mode: 802\.11[a-z\/]*$/ || on && /^ *Transmit Rate: [0-9]+$/ || on && /^ *Channel: [0-9]+ \([0-9]GHz, [0-9]+MHz\)$/ || on && /^ *Signal \/ Noise: -?[0-9]+ dBm \/ -?[0-9]+ dBm$/ || on && /^ *Security: [A-Za-z0-9 \/]+$/ { sub(/^ */, ""); print; k = 1 }
	o && /^ *PHY Mode: / { others++ } END { if (!k) print "none"; print "other networks macOS lists: " others + 0 }'
    if [ -z "$t" ]; then
        # over Wi-Fi only: with a cable in as well, the default route is the cable's, and its answers looked like the card's
        i=$(networksetup -listallhardwareports 2>/dev/null | awk '/^Hardware Port: Wi-Fi$/ { getline; print $2; exit }'); g=$([ -z "$i" ] || ipconfig getoption "$i" router 2>/dev/null)
        echo "== 20 packets to the router, over Wi-Fi"; if [ -n "$g" ]; then ping -b "$i" -c 20 -i 0.2 -t 15 "$g" | grep -oE '[0-9]+ packets transmitted.*|([0-9.]+/){3}[0-9.]+ ms$'; else echo "Wi-Fi has no address from a router"; fi
    fi
} > "$out" 2>/dev/null
echo "wifi-report: wrote $out. Nothing was sent; read it before you pass it on"
