# . net.sh    functions for the guest (bash, root, kind net): cards on the taps of qemu-tap.sh, addresses by hand
vmx_if() { ioreg -r -c "$1" -l -w0 | sed -n 's/.*"BSD Name" = "\(.*\)"/\1/p' | head -1; }
vmx_up() { # CLASS NUMBER: the driver's interface gets 10.9.NUMBER.2; prints its name
	local i k; service /System/Library/LaunchDaemons/com.apple.notifyd.plist /System/Library/LaunchDaemons/com.apple.configd.plist
	for k in $(seq 150); do i=$(vmx_if $1); [ -n "$i" ] && ifconfig $i > /dev/null 2>&1 && break; sleep 0.2; done; [ -n "$i" ] || { echo "FAIL no interface of $1"; return 1; }
	ifconfig $i inet 10.9.$2.2 netmask 255.255.255.0 up; ifconfig $i inet6 fd09:$2::2 prefixlen 64; for k in $(seq 50); do ping -q -c 1 -t 1 10.9.$2.1 > /dev/null 2>&1 && break; sleep 0.2; done; echo $i; }
sums() { # NUMBER MB: that much down and up, MD5 on both ends, IPv4 and IPv6
	local h a b; for h in 10.9.$1.1 "[fd09:$1::1]"; do a=$(curl -g -sS -m 200 -D /tmp/n.h -o /tmp/n.d "http://$h:7004/$2"; tr -d '\r' < /tmp/n.h | sed -n 's/^X-Md5: //p'); b=$(md5 -q /tmp/n.d); [ -n "$a" ] && [ "$a" = "$b" ] && echo "PASS $h $2 MB down" || echo "FAIL $h down: $a is $b here"
		a=$(curl -g -sS -m 200 -T /tmp/n.d "http://$h:7004/"); [ "$a" = "$b" ] && echo "PASS $h $2 MB up" || echo "FAIL $h up: $b is '$a' there"; done; rm -f /tmp/n.d; }
