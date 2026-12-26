# AnathemaVMX: VMware's vmxnet3 from FreeBSD's vmx(4)

An `IOEthernetController` for the paravirtual network card of VMware's products (15ad:07b0); QEMU has a model of it too
(`-device vmxnet3`). macOS 27.3 has no driver for it.

- `if_vmxreg.h`: FreeBSD's registers and shared structures, unchanged (ISC-style licence, its header kept).
- `AnathemaVMX.cpp`: the IOKit side, after FreeBSD's `if_vmx.c` (tree be7ed462ef97, 2026-12-23; same licence, header kept),
  with FreeBSD's function names in the comments. The differences are listed at its top.

One transmit and one receive queue on one interrupt (MSI-X, else MSI, else the line) with the device's own interrupt
moderation. Frames of up to 64 KB in as many 4 KB descriptors as they need: segmentation (TSO) for IPv4 and IPv6, TCP and
UDP checksums both ways, large receive (LRO), MTU up to 9000. No multiple queues (RSS), no VLAN tag offload.

LRO goes off by itself while the interface is in promiscuous mode (a bridge) or the system forwards packets, as merged
frames can't be sent on.

Boot arguments: `anvmxtso=0` and `anvmxlro=0` turn segmentation and large receive off, `anx_off=vmx` the whole driver.

Tests: `tests/net/run.py vmxnet3 vmxnet3-tap` (`--mutate` for deliberate mistakes). QEMU makes the pseudo header sums again
itself, so the test also reads the descriptors and headers before QEMU gets them.

From inside macOS: `tests/` here (`qemu-tap.sh` is QEMU with two taps and MTU 9000, `peer.py` the other end, `net.sh` and
`net.pl` the guest's side).

State (2026-12-25): works in macOS 27.3 on QEMU's vmxnet3 (5 GB of memory; 256 MB each way with the right MD5 over IPv4 and
IPv6 at MTU 1500 and 9000; both ways at once; five times down and up during a transfer). There it moved 447 to 1031 MB/s down
and 594 to 1453 up, AnathemaEM on an e1000e in the same machine 194 to 364 and 125 to 433 (a busy host, 2 runs of 2 rounds).
Single round trips are no faster (3181 to 7283 a second against 6478 to 8446).
Never run on VMware. Sleep, unload and shutdown: only without macOS (`tests/net/run.py`).

A few received frames in ten thousand are dropped under load because the device finds no free buffer; the log says so and
why. Twice as many buffers made no clear difference.
