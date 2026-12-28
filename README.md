# The drivers

As [kexts.json](../../../crates/anathema-core/data/kexts.json) has them on 2026-12-28; that file decides, this table is a copy. "Tested" is the best
that has been seen, on at least one machine or card, not on every card named. An empty "open" means only that the list names nothing.

| Driver | For | Tested on | Installed | Open |
|---|---|---|---|---|
| [AnathemaAMFI](AnathemaAMFI) | programs' signatures and entitlements | somebody's PC | yes |  |
| [AnathemaSandbox](AnathemaSandbox/README.md) | the rules for programs, permission questions and downloads | emulated device only | yes |  |
| [AnathemaACPIPlatform](AnathemaACPIPlatform) | the platform: interrupts, clock, power | somebody's PC | yes |  |
| [AnathemaAccel](AnathemaAccel) | the display pipe without a graphics driver | somebody's PC | yes |  |
| [AnathemaDriveGuard](AnathemaDriveGuard) | keeps macOS off the drives of a firmware RAID | emulated device only | yes |  |
| [AnathemaVMD](AnathemaVMD) | NVMe drives behind Intel VMD; left out without AnathemaDriveGuard 1.1.0 or newer | emulated device only | yes | no real PC has run it, but it isn't marked new: the second collection would lack the driver of the drive macOS may lie on. anx_off=vmd leaves it out of a start |
| [AnathemaRAID](AnathemaRAID) | a whole Intel RAID (mirror or stripe) as one drive, read only; left out without AnathemaDriveGuard 1.2.0 or newer | emulated device only | yes | no real RAID has met it, but it isn't marked new: it has no card of its own, looks at every drive's last sectors and never writes. anraid=0 leaves it out of a start |
| [AnathemaUSB1](AnathemaUSB1) | USB 1.1 controllers of old PCs (UHCI, OHCI): keyboards and mice plugged straight into the PC | emulated device only | yes | no real PC has run it yet |
| [AnathemaUSB2](AnathemaUSB2) | USB 2.0 controllers of PCs from before about 2013 (memory for Apple's own driver) | emulated device only | yes | no real PC has run it yet |
| [AnathemaUSBMap](AnathemaUSBMap) | USB ports | somebody's PC | yes |  |
| [AnathemaEM](AnathemaEM/README.md) | Intel gigabit Ethernet: 82540EM to I219, I210, I350 | somebody's PC | yes |  |
| [AnathemaIGC](AnathemaIGC/README.md) | Intel 2.5 gigabit Ethernet: I225, I226 | emulated device only | yes |  |
| [AnathemaRE](AnathemaRE) | Realtek gigabit Ethernet: RTL8111, RTL8168 | somebody's PC | yes |  |
| [AnathemaRGE](AnathemaRGE) | Realtek 2.5 and 5 gigabit Ethernet: RTL8125, RTL8126 | somebody's PC | yes |  |
| [AnathemaALC](AnathemaALC/README.md) | Killer E2200 to E2500 and Atheros AR816x, AR817x Ethernet | emulated device only | yes | no real PC has run it yet |
| [AnathemaBGE](AnathemaBGE/README.md) | Broadcom gigabit Ethernet: BCM57765 family | emulated device only | yes | no real PC has run it yet |
| [AnathemaAQ](AnathemaAQ/README.md) | Aquantia 2.5 to 10 gigabit Ethernet | emulated device only | yes | no real PC has run it yet |
| [AnathemaIX](AnathemaIX/README.md) | Intel 10 gigabit Ethernet: 82599, X540, X550 | emulated device only | yes | no real PC has run it yet |
| [AnathemaMSK](AnathemaMSK) | Marvell Yukon 2 gigabit Ethernet | emulated device only | yes | no real PC has run it yet |
| [AnathemaVMX](AnathemaVMX/README.md) | the network card of VMware's virtual machines (vmxnet3) | emulated device only | yes | no real PC has run it yet |
| [AnathemaRNDIS](AnathemaRNDIS) | internet from a phone on the USB cable, for phones that use RNDIS (Android before 14) | emulated device only | yes | no real phone has run it yet |
| [AnathemaAXEN](AnathemaAXEN) | USB Ethernet adapters with an ASIX AX88178A or AX88179 | emulated device only | no | waits for the loader's reset of the USB controllers to be seen with a real keyboard: without it QEMU's controller wrote into the kernel's memory, a panic in 15 of 15 VMs with this driver (2026-12-23); simulated only |
| [AnathemaHDA](AnathemaHDA/README.md) | sound on the mainboard (HD Audio) | somebody's PC | yes |  |
| [AnathemaSD](AnathemaSD) | SD card readers: Realtek PCI Express readers and standard ones (SDHCI) | emulated device only | yes | no real PC has run it yet |
| [AnathemaFB](AnathemaFB) | displays of virtual machines | emulated device only | yes |  |
| [AnathemaPS2](AnathemaPS2) | laptop keyboards and PS/2 touchpads | somebody's PC | yes |  |
| [AnathemaI2CHID](AnathemaI2CHID) | laptop touchpads on I2C | somebody's PC | yes |  |
| [AnathemaAMDGPIO](AnathemaAMDGPIO) | interrupts of AMD laptops' touchpads | emulated device only | yes |  |
| [AnathemaGbE](AnathemaGbE) | Intel gigabit Ethernet, the older driver | emulated device only | only if the bundle has it | AnathemaEM drives the same cards |
| [AnathemaWiFi](AnathemaWiFi/README.md) | Wi-Fi as an Ethernet interface: Intel, MediaTek, Qualcomm, Atheros AR9380 and its relatives, Realtek RTL8852AE, 8852CE, 8821CE, 8822BE, 8822CE, 8723DE | emulated device only | only if the bundle has it | for trying a card; AnxWiFi80211 is the one with Wi-Fi in System Settings, and both match the same cards |
| [AnxWiFi80211](AnxWiFi80211/README.md) | Wi-Fi: Intel, MediaTek, Qualcomm, Atheros AR9380 and its relatives, Realtek RTL8852AE, 8852CE, 8821CE, 8822BE, 8822CE, 8723DE; the firmware comes on the installer's drive | real card in a virtual machine | yes | no real PC has run it yet |
| [AnathemaBTFirmware](AnathemaBTFirmware) | gives Intel's, Realtek's, MediaTek's and Qualcomm Atheros's (AR3012) USB Bluetooth controllers their firmware, which comes on the installer's drive | emulated device only | only if the bundle has it | no real PC has run it yet; no real controller has had its firmware from it yet |
| [NVClean](NVClean/README.md) | NVIDIA graphics: RTX 30 (GA104, GA107) and RTX 50; the firmware comes on the installer's drive | real card in a virtual machine | yes |  |
| [AnathemaMetalNub](AnathemaMetalNub/README.md) | test route from programs to an NVIDIA card | somebody's PC | no | NVClean needs no second route in an installation |
| [AnathemaRadeon](AnathemaRadeon/README.md) | graphics and laptop panel of AMD's Ryzen 5000 processors (Cezanne, 1002:1638) | real card in a virtual machine | yes | no real PC has run it yet |
| [AnathemaHSW](AnathemaHSW/README.md) | graphics of Intel's 4th generation Core processors (HD 4600) | real card in a virtual machine | no | no real PC has run it yet; not in 0.2.0 until its run on a real PC has passed |
| [AnathemaPlatform](AnathemaPlatform) | laptop battery, lid and brightness | emulated device only | yes |  |
| [AnathemaCPPC](AnathemaCPPC) | AMD processors reach their full clock sooner | somebody's PC | no | it ran on one processor, a Ryzen AI 7 350; the laptop stick (M27_LAPTOP=1) has it |
| [AnathemaUSBConsole](AnathemaUSBConsole) | a console on a USB serial adapter | emulated device only | no | a tool for developers |
| [AnathemaPVSCSI](AnathemaPVSCSI/README.md) | the disk controller of VMware's virtual machines (PVSCSI) | emulated device only | no | no real PC has run it yet; not chosen for an installation yet |

Not drivers: `shared` (code several drivers use), `portable` (building on Linux), `tests` and `tools` (host tests and checks), `thirdparty-net` (fetches
and builds other people's network kexts), `drivers` (drivers sent in, see [CONTRIBUTING.md](CONTRIBUTING.md)).

# A new kext

Add it to [kexts.json](../../../crates/anathema-core/data/kexts.json), which says whether an installation gets it; the
core's tests fail until it is there. `always` means: linked into every collection, starts only for its own hardware and
does nothing on any other PC. If it drives a network card, `compat.json` needs the card's ids too (a test compares them).
A driver no real PC has run yet is `new`: it asks `anxOff("name")` ([shared/anx_off.h](shared/anx_off.h)) before it touches its
card, `compat.json` says "new", and a PC with that card gets a second collection without the new drivers. If three starts
in a row do not reach macOS, the loader goes back to that one by itself. Take `new` out when somebody's PC has run it.
`anx_off=msk,ix` in the boot arguments (`anathema/xargs.txt` on the boot partition) leaves drivers out by hand. Sound and every wired
network driver ask for it too: the loader uses it for one start when a driver panics three times in a row (hda, re, rge, igc, em, gbe).
`build-all.sh OUTDIR` builds every kext an installation gets, for a bundle.

# AnathemaAccel: a software GPU for QEMU's VGA framebuffer

27's WindowServer presents only through IOPresentment, which needs an accelerator and an AGDC service for the
GPU. This kext gives QEMU's `-vga std` device both, so 27 can drive an unaccelerated framebuffer.

- `AnathemaAGDC` (`AGDC.h`): AppleGraphicsDeviceControl subclass. Its vendor hook answers IOPresentment's AGDC
  attributes (0x1 vendor info, 0x980 GPU capability, 0x921 logical device capabilities, 0x2001).
- `AnathemaGA` (`AnathemaGA.cpp`, `RuntimeVT.h`): IOGraphicsAccelerator2 subclass and its helpers (event
  machine, display machine, surface, resource, memory map, system memory). Built with runtime vtables: each
  constructor installs a copy of the family class's exported vtable with only our vendor slots patched, so the
  inherited slots run Apple's code without 300-slot class declarations. Slot numbers and hook names come from
  the family vtables and Tahoe's Intel ICL driver.
- The personality carries `IOAccelDisplayPipeCapabilities`, and `populateAccelConfig` sets config byte 0x47,
  the two switches that let IOPresentment open a display pipe.
- IOAcceleratorFamily2 needs the entitlement shim the other graphics kexts have (its `copyClientEntitlement`
  import renamed to `OSBoolean::withBoolean` in an `ext_ovr` copy), or each display pipe allows one client.

Build: `build.sh`, then `../mkkc_ana.sh TAG` (rebuilds the collection with this kext appended, refuses if any
existing kext moved, deploys debian's stick). The kext folder must be the first `--ext`.

State: IOPresentment creates its presentment object and WindowServer takes the display (black screen), then
aborts: CoreDisplay finds "capabilities with no devices". Next: AGDC attribute 0x711 (display pipeline
capabilities, 6508 bytes in/out), then scanout (copy each transaction's surface into VGA memory).

# AnathemaUSBMap: the loader's USB port map for Apple's xHCI driver

AppleUSBXHCI creates at most 15 root ports per controller, in supported-protocol order, and drops the rest
(`createPorts: ports limit reached`). A Lynx Point xHCI (8086:8c31) has 21 (15 USB2 + 6 USB3), so 5 USB3 ports and one
USB2 port never exist. Apple's driver ignores USBMap-style `ports` dictionaries (27.3 has no reader for them), but
`AppleUSBXHCIPCI::createPort` has a device-tree path. When the IOPCIDevice carries an IORegistryEntry in
`IOPCIDeviceDeviceTreeEntry`, a port is created only if a child of that entry has the port's number in
`usb-port-number`, and the child's `UsbConnector` sets the port type. Skipped ports do not count toward the 15.

- The loader (`crates/anathema-xboot/src/usbmap.rs`) picks the ports per xHCI at boot:
  - it reads the protocol caps and the ACPI `_UPC`/`_PLD` of the controller's port devices in the DSDT and SSDTs
  - at most 15 ports: nothing changes. Over 15 it drops ports that the tables plainly call non-connectable, then
    fills the 15 places with: ports with a device on them and the other half of their connector, every USB3 port, the
    USB2 halves of USB3 connectors, other external USB2 ports, internal USB2 ports. A USB3 port macOS does not create
    still takes a USB3 device's SuperSpeed link, so that device shows up nowhere. Details: [docs/usb-port-map.md](../../../docs/usb-port-map.md)
  - it reads the tables without running them, so where a method has conditions or a value is changed later it knows
    nothing and the port stays
  - it writes `IODeviceTree:/anathema-usb/xhci@B,D,F` with one `port@N` child per kept port. A port above 15 gets a
    `usb-port-location`, a free number from 1 to 15: its place in the location ID, which has four bits for it. Without
    one macOS says `createPort: failed to attach or start port 17`
- This probe-only kext matches every xHCI (score 100000, before Apple's drivers start), sets the property when a
  node with the same `pci-location` exists, and never attaches.
- Overrides on the stick's EFI partition:
  - `\anathema\usbmap.txt` with lines like `00:14.0 1-6,9,16-21` or `8086:8c31 1-6=usb2,16-21=usb3` (hex
    bus:dev.fn or vendor:device, 1-based xHCI port numbers, optional connector types)
  - `\anathema\no-usb-map` turns the map off
- The loader logs its decisions (`usb map 00:14.0: ...`) to the screen, COM1 and `\anathema\boot.log`. On real
  hardware it also keeps a copy of the firmware's DSDT/SSDTs in `\anathema\firmware-acpi\`.

Build: `build.sh`. The 27.3 stick build (`r273/pipeline/70-stick.sh`) builds it into the collection.

# AnathemaEM: Intel gigabit Ethernet (em(4) port)

A port of OpenBSD's em(4) (its shared code compiled as it is, apart from three marked fixes): the I210/I211,
I350, 82576, 82574, 82540EM and the chipset LAN (82577/82578, 82579, I217, I218, I219 up to Panther Lake). One queue
pair, MSI-X on the I210/I350/82576 and MSI elsewhere, checksum offload, 1000/100/10 media. Built by the portable 27.3
stick with `M27_NET=1`, in place of AnathemaGbE (`M27_NET_GBE=1` picks AnathemaGbE instead); tested on QEMU models
only. See `AnathemaEM/README.md`.

# AnathemaIGC: Intel I225/I226 2.5 gigabit Ethernet

A port of OpenBSD's igc(4): one queue pair, one MSI-X vector, checksum offload, 2500/1000/100/10 media. Built by the
27.3 stick with `M27_NET_IGC=1` (with `M27_NET=1`); tested on QEMU's emulated I226-V only. See `AnathemaIGC/README.md`.

# AnathemaIX: Intel 82599/X520, X540 and X550 10 gigabit Ethernet

A port of OpenBSD's ix(4): one queue pair, MSI-X (a queue vector and a link vector), checksum offload,
10G/5G/2.5G/1G/100M media, and SFP+ modules (optics and direct-attach cables) on the 82599. Built by the 27.3 stick
with `M27_NET_IX=1` (with `M27_NET=1`); tested on QEMU's emulated X550-T, X540-T2 and 82599/X520 only. See `AnathemaIX/README.md`.

# AnathemaBTFirmware: firmware for USB Bluetooth controllers

Intel's (8087:*), Realtek's, MediaTek's (MT7921, MT7922, MT7925) and Qualcomm Atheros's (AR3012) controllers forget their firmware when they lose power; Intel's from 2018 on are nothing but
a boot loader without it. This kext takes the USB device before any other driver, asks the chip what it is, loads the
file from the Data volume (`/private/var/db/anathema/firmware`, as the Wi-Fi drivers do) and has the device enumerated
anew. Then, and at once when nothing is needed, `start()` returns false and the device is free: a standard controller of the
Bluetooth USB class. It is no Bluetooth driver.

- `btfw*.c`: the chips' side after FreeBSD's iwmbtfw, rtlbtfw and ath3kfw (BSD) and Linux's btmtk.c (ISC), without IOKit.
  MediaTek's chips get no USB reset after loading; the device carries the property `AnathemaBTReady` instead.
  Qualcomm's leave the bus by themselves once loaded and come back with a release number above 1. `AnathemaBTFirmware.cpp`: USB.
- `test/model.c`: controllers that refuse what a real one would. `test/run.sh` tests against them, `test/run.sh FIRMWARE`
  with the real files too, `test/oracle` runs FreeBSD's own programs on the same model, `test/mutate.py` breaks the code in
  100 places and wants every one found, `test/qemu/dev-btfw.c` is the model as a USB device of QEMU.
- `ids.py` writes the USB ids into Info.plist, one entry a vendor and maker: Realtek's and MediaTek's own by class, all others by id.
- Unloaded by hand in the middle of a load it finishes the load first; `kmutil unload` is refused for these seconds.
- Refused with a line in the log: Realtek files with a security key, Intel controllers that want an `-iml` file first.
- `ioreg -rc AnathemaBTFirmware` shows `AnathemaBTState`; boot argument `anx_off=btfirmware` leaves it out.

# AnathemaUSBConsole: the kernel log on a USB serial adapter

For PCs without a COM port. With the boot-arg `anusbcon=1` it sends the kernel's message buffer from the start of the
boot, then each new line, to the first FTDI or Silicon Labs CP210x adapter it finds. The adapter is set to 8N1, no
flow control, 115200 baud or `anusbcon_baud=`. Without the boot-arg it leaves the adapter alone. Usage, wiring and
the reading side are in [docs/usb-console.md](../../../docs/usb-console.md).

- `usbser_proto.h`: the adapters' setup requests. The CP210x requests are as in OpenBSD's uslcom(4); the FTDI
  divisor follows FTDI's AN232B-05.
- `logtail.h`: follows xnu's `msgbufp` into a ring of its own, which the USB side drains. Text is dropped and
  counted rather than making the kernel wait.
- `test.cpp` checks both on the host: `c++ -std=c++17 -o t test.cpp && ./t`.
- It cannot send the panic text (see the comment at the top of `AnathemaUSBConsole.cpp`).

Build: `build.sh` (on Linux `portable/build.sh AnathemaUSBConsole`). It goes into the collection as an optional kext
(asset `AnathemaUSBConsole.kext`, bundle id `net.summyt.anathema.usbconsole`).

## Building on Linux

Every `build.sh` here also runs on Linux, unchanged, through `portable/build.sh DIR`: it puts stand-ins for
`clang`, `clang++` and `xcrun` first in PATH. Compiles go to LLVM clang with `-target x86_64-apple-macos` (for
`-arch x86_64`), the `-Xlinker -kext` link goes to `anathema-kextld` (crates/anathema-kc/src/kextld.rs), and `xcrun
--show-sdk-path` names the SDK that `fetch_kernel_headers.py` made (`$WORK/sdk/MacOSX.sdk`, or `SDK=`). That script
shows Apple's SDK license and downloads nothing until you type AGREE; it keeps only Kernel.framework/Headers.

anathema-kextld links what clang emits for kexts into the form kcbuild.py applies: everything inside the kext is
resolved, imports are left as external UNSIGNED 64 (pointers, GOT slots) and BRANCH relocations, internal pointers as
local rebases. Unwind sections are dropped, as in Apple's kexts. Like Apple's linker it merges identical C strings,
turns GOT loads of symbols defined in the kext into `lea` (no slot), and keeps local symbols, so panic backtraces with
keepsyms=1 name static functions. `cargo test -p anathema-kc --test kextld` checks it against clang's output when
clang is installed.

### Linux builds compared with Mac builds

Byte-for-byte equality with a Mac build isn't possible while the compilers differ (Apple clang there, LLVM clang
here), so the comparison is of what the linker controls. Mac builds (Xcode `ld -kext`) of all six kexts, compared on
2026-12-13 with the same kexts built through `portable/build.sh` (export and import names identical, not just counts,
as are `Info.plist` and `kmod_info`; every local symbol kextld writes is in the Mac build with the same type):

| Kext | exports | imports | GOT slots | ext UNSIGNED64 | local rebases | `__cstring` bytes | local symbols |
|---|---|---|---|---|---|---|---|
| ACPIPlatform | 1047 = | 594 = | 26 = | 1653 = | 409 = | 22612 = | 114 of Mac's 119 |
| Accel | 192 = | 370 = | 16 = | 1515 = | 79 vs 100 | 2536 = | 142 of 144 |
| FB | 55 = | 369 = | 5 = | 349 = | 38 = | 1213 = | 26 = |
| GbE | 72 = | 423 = | 5 = | 401 = | 63 = | 956 = | 13 = |
| HDA | 69 = | 489 = | 7 = | 745 = | 29 = | 791 vs 843 | 15 = |
| USBMap | 20 = | 295 = | 5 = | 291 = | 12 = | 159 = | 12 = |

The three differences:

- **HDA, `__cstring` 791 vs 843: a different source, not the toolchain.** The Mac build came from branch
  `claude/drivers-f16c07`, whose `AnathemaHDA.cpp` adds one check and its log line (`skipping GPU audio function
  %04x:%04x`, 52 bytes with the `AnathemaHDA: ` prefix, newline and NUL). That branch's source built here gives
  `__cstring` 0x34b = 843 bytes; the source in this tree gives 0x317 = 791.
- **Accel, 21 more local rebases and 2 more locals in the Mac build: inlining.** `AnathemaGA::installVT` passes two
  function-static arrays (`slots`, 21 ints, and `fns`, 21 function pointers) to `anaInstallVT`. LLVM inlines that
  call and unrolls the loop, so each function pointer becomes a pc-relative `leaq` in the code (no relocation) and
  the slots become immediates; disassembling the Linux build shows the 21 `leaq`s. Apple clang keeps both arrays as
  data, `fns` in `__DATA,__const`: 21 pointers that need a rebase each, and two local symbols. The values written
  to the vtable are the same.
- **ACPIPlatform, 5 fewer locals: Apple clang's hot/cold splitting.** The Mac build's 5 extra locals are `.cold.1`
  parts of functions that Apple clang split off; LLVM clang doesn't split here (`-mllvm -hot-cold-split=true` did not
  produce them either), so the code stays in the parent function and there is no extra symbol. This one is from the
  comparison's symbol names only: there is no Mac build on hand to recheck, and the source has grown since (221
  locals now).

Code size is within about 2%, and `BRANCH` counts differ by up to 4 (inlining choices).

# AnathemaAMFI: dyld's launch policy without AppleMobileFileIntegrity

27.3's AMFI is linked codeless, so no MAC policy named "AMFI" exists. dyld asks one at every exec
(`__mac_syscall("AMFI", 0x5a, {flags, &out})`) and takes a failed call as "nothing allowed": no `@executable_path`,
`@loader_path` or `@rpath`, no `DYLD_` variables. Apple's programs load by absolute path and start anyway; an
ordinary app cannot load its own frameworks.

- `policy.c` registers a policy of that name with one hook, the policy syscall (slot 117, `ops + 0x3a8`, read from
  27.3's `__mac_syscall`), and answers call 0x5a only. Every other call returns ENOPOLICY, as before.
- The answer: nothing for set-id programs and programs with a `__RESTRICT` segment; @-paths and fallback paths for
  hardened-runtime or platform programs; everything for the rest. Entitlements are not consulted.
- **This relaxes a security check.** `sysctl kern.anx_dyld_flags=0`, or the boot argument `anx_dyld_flags=0`, gives
  the old deny-all answer back (-1 is the policy above).
- `70-stick-portable.sh` builds and links it when our kexts are built; `M27_AMFI_POLICY=0` leaves it out.
- The "Quarantine" stand-in is gone: Apple's x86_64 `Quarantine.kext` runs on AnathemaSandbox and answers the
  responsibility calls itself.

## The kernel's AMFI interface (amfi_iface.c, amfi_rules.c)

The kernel asks AMFI through a table its `amfi` global points at (xnu libkern/libkern/amfi/amfi.h), not through a MAC
policy, and calls it without a NULL check. The loader points `amfi` at a table that refuses everything (no entitlement
held, validation category NONE); AnathemaAMFI, when it starts, copies that table, puts its four answers in and switches
`amfi` to the copy with one 8-byte store (amfi_interface_register panics once `amfi` is set). The loader's call log
(boot arg `anx_amfi_trace=1`, tools/amfi_trace.c) found nothing calling before AnathemaAMFI starts (the first call
came about 0.3 s later) and only four slots called at all:

- 0x1c8 / 0x1d8 / 0x1e8, the entitlement queries (`IOTaskHasEntitlement`, `IOTaskHasStringEntitlement`,
  `copyClientEntitlement` / `IOTaskGetEntitlement`): answered from the XML entitlements in the program's own signature
  (not verified). The responsibility, task port, `com.apple.private.amfi.`, `com.apple.rootless.`,
  `com.apple.private.security.` and key bag families count only for platform code (the trust cache mark).
- 0x1a8, called by `_ubc_cs_blob_add`: validation category PLATFORM only for platform code while the mark is on, NONE
  for the rest (a category devid.c gave stays), and no team id for a signature no CMS backs.
- `tests/amfi_rules_test.c` (in `tests/run.sh`) runs them against a made-up kernel. These rules were the loader's
  until 2026-12 (tools/amfi_entitlement.c, tools/amfi_teamid.c).

## The build-time trust cache (AMFI call 0x5f)

`anchor apple` is decided in the asking process by Security.framework, and its first step asks the policy named "AMFI"
whether the code's cdhash is in a trust cache (`__mac_syscall("AMFI", 0x5f, &block)`). AnathemaAMFI answers that call
from a list of cdhashes made by our build, so our recompiled system programs (which Apple never signed) and the Apple
x86_64 binaries the image ships, unchanged or patched by our build, pass `anchor apple`, the keychain's "apple:" partition and every Apple-made
requirement of the form `identifier "x" and anchor apple`. Nothing else changes: no process is marked as a platform
binary, and every AMFI call other than 0x5a and 0x5f still gets ENOPOLICY.

- **This relaxes a security check.** On a Mac a cdhash counts only if Apple signed the trust cache that holds it; here
  the list is unsigned and comes from our build pipeline, so whoever controls the build, or can write the kext
  collection on the ESP, decides what passes `anchor apple`. Code Apple never signed (our m27aot builds) gets the
  access Apple's own programs have: Apple-made keychain ACLs, every item in the "apple:" partition, Apple-identity TCC
  records. `anchor apple generic` and certificate-field requirements are not affected (they still fail for ad-hoc code).
- What is listed (owner decisions D1 and Q1), each slice by the cdhash it has on the finished volume:
  - every x86_64 slice whose cdhash is one of the payload's m27aot outputs (`payload/aot/list.tsv` and its files,
    signed ad hoc by m27aot, page hashes intact), wherever the install step put it (m27-apply moves some aside);
  - every x86_64 slice that carries Apple's CMS signature (with the macOS software signing marker) and whose page
    hashes still match; dyld must be among them;
  - every Apple binary our build patched and re-signed ad hoc (importcheck's weakened imports, m27-apply's patches):
    the extracted 27.3 system (`SRC_ROOT`) has an Apple-signed original at the same path (system, Rosetta cryptex or
    Data template layer), under the same signing identifier.
  Left out: our own helpers (no Apple original at their path), unsigned files, third-party signatures. Each
  CodeDirectory of a listed slice contributes its cdhash (Security.framework and the kernel rank them differently).
- m27aot copies the original's designated requirement (only type 3; other types are logged, not copied) into its
  signatures only for builds that make a trust cache (`M27AOT_KEEP_REQS=1`, set by `r273/pipeline/config.sh` for
  Linux builds with `M27_TRUST_CACHE=1`, and always by `anathema-core`): without the list our ad-hoc code could not satisfy it. The CodeDirectory
  platform byte (27) is always copied; it feeds only `platform N` requirements and reporting.
- The loader (`crates/anathema-xboot/src/trustlist.rs`) starts a collection whose AnathemaAMFI reads a list only when the
  list is whole: the login window hangs when a list the system ran with is gone. A build without one
  (`M27_TRUST_CACHE=0`) starts with `anx_no_trust_list=1` in `xargs.txt`, which step 70 puts there; it does not let a
  damaged list through.
- Where the list comes from: `r273/pipeline/81-install-host.sh` runs `anathema-media m27-trust-cache` on the finished
  tree, after `m27-apply` and before `apfs-mkfs`, and writes `$WORK/trustcache.bin` (stamped with the new volume's UUID)
  and `$WORK/trustcache.tsv` (per slice: path, class or the reason it is out, cdhashes). The walk is sorted, so the same
  tree and UUID give the same bytes.
  `INSTALL=guest`: step 83 reads the volume the install guest wrote. The graphical installer and every other
  `anathema-core` build make it from the tree the volume is written from (`trustcache.bin` in the build folder); our own
  companion app is translated too but stays out.
- How it gets into the kext collection on those: AnathemaAMFI is built with room for 16384 programs and nothing in it
  (`tc_data.c`: a 16-byte mark, the room, the length 0), and `trustcache::embed` writes the list there, before the
  kext is linked (`anathema-core`) or into the finished collection (step 83). No list, a bad one, or a kext without the
  room: a warning in the build log, `AnathemaAMFI: no trust cache (...)` in the kernel log, and nothing is marked.
- How it gets into the kext collection on the host install (D6): step 70 passes the file to `build.sh` as `ANX_TRUST_CACHE`, which writes
  it into `tc_data.c` as a const array, so it is compiled into AnathemaAMFI's `__TEXT,__const` and linked into the
  collection with the kext: as protected as kernel code, and with no separate file to edit between boots. Step 70
  refuses a list whose UUID is not the boot-uuid's (`anathema-media trust-cache-info`), and after `kcbuild` checks
  that the collection holds the file's bytes exactly once. Changing a listed binary later (m27-apply without rebuilding
  the stick) makes it untrusted: fail closed. There is no way to add entries at run time.
- At start (`trustcache.c`) the kext checks magic, version, size, order and the SHA-256 trailer before the policy is
  registered; any fault rejects the whole table (log: `no trust cache (...)`, every query answers 0, nothing is marked). The format
  is in `crates/anathema-media/src/trustcache.rs`.
- Call 0x5f: copy in the caller's 24-byte block (+0 hash address, +8 hash length, +16 result), length outside 20..64
  is EINVAL, unreadable memory is EFAULT, else look up the first 20 bytes and write 1 or 0 as a 64-bit result; return 0.
- Read-only sysctls: `kern.anx_tc_entries`, `kern.anx_tc_uuid`, `kern.anx_tc_status` (0 = loaded), `kern.anx_tc_hits`,
  `kern.anx_tc_misses`. The first 24 queries per boot are logged with the caller's name and the cdhash's first bytes.
- Kernel platform marking (design P4), **on by default; the boot argument `anx_tc_platform=0` turns it off** (owner,
  2026-12-21: without it per-pid XPC services and .dmg do not work). The policy also fills `mpo_vnode_check_signature` (slot 304, byte offset 0x980, as in xnu-12377; on 27.3 the neighbouring
  Sandbox hooks 303, 305 and 306 are called for exactly their operations) and adds `CS_PLATFORM_BINARY` and `CS_SIGNED` to the flags of
  every signature whose cdhash is listed as m27aot output, Apple original or Apple binary we patched (not the entries
  flagged "do not mark"). The process that execs it is then a platform binary to the kernel. **This relaxes a security
  check**: code Apple never signed becomes platform code, for example for Quarantine's call 181, which lets only a
  platform binary with identifier `com.apple.xpc.proxy` hand responsibility to an XPC service it starts, and for the
  keychain's "*" access group. Limits: only cdhashes of the build-time list (never a path, name or identifier), the
  hook never refuses a signature, never clears a bit, never sets `CS_PLATFORM_PATH`, and leaves calls alone whose
  CPU type is not x86_64/any or whose flags argument is not the blob's own flags (a different hook layout). The
  validation category is set by `amfi_rules.c` (interface slot 0x1a8: PLATFORM only for marked code). Sysctls: `kern.anx_tc_platform`,
  `kern.anx_tc_sig_calls`, `kern.anx_tc_sig_marked`, `kern.anx_tc_sig_odd`; the first 16 marks are logged with the
  signing identifier. Side effects to expect on marked programs (xnu-12377): the strict IPC policy and EXC_GUARD
  defaults of platform restrictions version 3, the dyld answer for platform programs (no `DYLD_` variables).
- Tests: `AnathemaAMFI/tests/run.sh` (table checks, lookup, the call's argument handling on a simulated user address
  space; also run by `cargo test -p anathema-media`, which feeds it the pipeline's own output);
  `AnathemaAMFI/tests/vm_trust_cache.sh` is the in-guest test for a VM (codesign `anchor apple` on recompiled programs,
  a tampered copy fails, the sysctls); `tests/tctest.c` (built on Linux by `build_tctest.sh`) asks call 0x5f directly
  and runs Security's static and dynamic checks.
