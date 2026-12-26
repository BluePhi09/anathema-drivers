#!/bin/bash
# qemu-tap.sh ARGS...    QEMU in a network namespace of its own (no root needed) with two tap devices that take 64 KB frames and unfinished checksums, and peer.py behind them:
#     t0 = 10.9.0.1/24 fd09:0::1/64, t1 = 10.9.1.1/24 fd09:1::1/64. In ARGS: -netdev tap,id=n0,ifname=t0,script=no,downscript=no,vnet_hdr=on. The process number stays QEMU's.
export TAPDIR=$(dirname "$(realpath "$0")")
exec unshare -rn bash -c 'ip link set lo up; for i in 0 1; do ip tuntap add t$i mode tap vnet_hdr && ip link set t$i mtu 9000 up && ip addr add 10.9.$i.1/24 dev t$i && ip addr add fd09:$i::1/64 dev t$i nodad; done || exit 1
python3 -I "$TAPDIR/peer.py" & exec qemu-system-x86_64 "$@"' bash "$@"
