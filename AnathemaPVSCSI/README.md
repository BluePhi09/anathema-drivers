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

State: no disk seen in macOS yet, and never run on VMware itself.
