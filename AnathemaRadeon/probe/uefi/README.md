<!-- SPDX-License-Identifier: MIT -->
# Radeon UEFI display probe

Use this standalone x86-64 UEFI application in a disposable VM to distinguish
three observations before any kernel loads.

* Is a PCI display function present, and did firmware expose a ROM buffer?
* For 1002:744c, does the PCI image chain include an x86-64 EFI header?
* Did UEFI publish a Graphics Output Protocol (GOP) handle with a framebuffer?

An EFI header does not establish that a valid driver loaded. A console splitter
can expose the same framebuffer twice. With multiple GPUs the handle count
does not identify the owner. Compare the framebuffer with the PCI resources
**at this boot stage**. The OS may reassign the BARs later.

Build with the x86_64-unknown-uefi Rust target installed.

```sh
cargo test --locked
cargo build --release --locked --target x86_64-unknown-uefi
```

Place `target/x86_64-unknown-uefi/release/radeon-gop.efi` at
`EFI/BOOT/BOOTX64.EFI` on a new disposable FAT volume. Boot that as the
only disk with OVMF, fresh variable storage and a private serial console.
Keep regular VM boot media and the host EFI partition separate.
Test virtual VGA first. For a passthrough comparison use a GPU already
isolated from the host desktop, without virtual VGA. Capture lines prefixed
with `radeon-gop:` on the firmware console. Some firmware routes text to
the display only. The application returns to firmware after three seconds.

The program reports the raw configuration dwords at 0x14 and 0x10.
They form a pair only for a 64-bit BAR0. The parser uses the PCI expansion
ROM headers described in [UEFI chapter 14](https://uefi.org/sites/default/files/resources/UEFI_Spec_2_8_C_Jan_2021.pdf#page=799).
The application never saves or executes ROM contents, probes BAR sizes,
sets a mode, or submits GPU commands. Firmware can initialize hardware
before the application starts. No firmware or machine-specific data is
required for the unit tests.

For 1002:744c the probe also prints the raw BAR4 and BAR5 dwords and
the PCI command register's I/O and memory decode bits. Compare them with
the hypervisor's active mappings at the same point in boot. For example,
BAR4 = 0x6001 with command = 0x0006 describes an I/O base of 0x6000 with
I/O decoding disabled. The hypervisor may report an unmapped range even
though the register contains an address. This observation alone does
not explain a missing GOP. The probe never enables either decoder.

This MIT diagnostic uses the MIT option for all three crates in its
dependency tree (uefi-raw, uguid and bitflags). Keep the lockfile and
review licenses before changing dependencies. Handle enumeration uses a
fixed buffer of 128 handles per protocol. A larger set returns a lookup
error rather than a partial count.

## Interpreting a bound card with no picture

For each PCI display function the probe counts BY_DRIVER and
BY_CHILD_CONTROLLER entries from OpenProtocolInformation. These are
open records, not necessarily distinct display connectors. When the
managing agent implements [UEFI Driver Health](https://uefi.org/specs/UEFI/2.10/11_Protocols_UEFI_Driver_Model.html#efi-driver-health-protocol),
the application queries that controller only. Status zero means the driver
reports healthy. It does not guarantee a detected monitor or a usable mode.
No repair, disconnect or reconnect is requested.

EDID protocol counts are system-wide. A handle can have an empty EDID.
The probe does not read or print monitor identification bytes. With one
passed-through GPU and no virtual adapter, a driver entry, zero child
entries and no EDID or GOP handles narrow the failure to a stage before
the guest OS can inherit a display. They cannot distinguish a cable issue
from a firmware or hardware initialization problem.
