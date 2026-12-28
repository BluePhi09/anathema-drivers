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
