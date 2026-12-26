# AnathemaPVSCSI

A driver for VMware's paravirtual disk controller (PCI 15ad:07c0, "PVSCSI"), after FreeBSD's `pvscsi(4)`. It hangs on
Apple's own IOSCSIParallelFamily, which 27.3's KDK still carries for x86_64; the kernel collection has to contain it.

| File | What | Licence |
|---|---|---|
| `src/pvscsireg.h` | the hardware definitions of FreeBSD `sys/dev/vmware/pvscsi/pvscsi.h` | BSD-2-Clause (VMware) |
| `src/pvscsi.h`, `src/pvscsi.cpp` | the driver without macOS, after FreeBSD `sys/dev/vmware/pvscsi/pvscsi.c` | BSD-2-Clause (VMware) |
| `AnathemaPVSCSI.cpp`, `tests/`, build files | written for Anathema | the repository's |

FreeBSD offers its files as BSD-2-Clause or GPL-2.0; they are taken here under BSD-2-Clause.

Rules it keeps: no command is reported as done before the controller says so; memory is given back only once the
controller can't write to it any more (abort, then device, bus and controller reset); before power-off every disk that was
written to gets a SYNCHRONIZE CACHE.

Tests: `tests/run.sh quick` runs the portable part against a made-up controller, `tests/run.sh` also over the mistakes in
`mistakes.txt`, each of which must be caught. `tests/qemu.sh` runs it against QEMU's pvscsi device without a guest.

`tests/macos/disk.pl` writes, reads back and compares from inside macOS, asks for bad sectors, flush and unmap, and measures.

State (2026-12-25): works in macOS 27.3 on QEMU's pvscsi device (1 GB written and compared on both sides, six processes at once,
bad sectors reported, flush arrives). Never run on VMware itself. Not shown in macOS: starting from such a disk, a lost command,
disks added and removed, sleep, power-off. QEMU answers macOS's unmap (WRITE SAME 16 with
the "no data" bit) with good status and changes nothing; the same command with 512 zero bytes does zero the disk, so it is QEMU, not us.

Against Apple's own NVMe driver in the same QEMU machine it is no faster: about the same with 4 KB pieces, slower with 1 MB
in a row. A VMware machine with an NVMe disk therefore needs no driver of ours; this one is for disks that hang on PVSCSI.
