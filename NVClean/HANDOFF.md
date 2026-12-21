# NVClean: where it stands and how to continue

NVClean is a clean-room, MIT-licensed display driver for NVIDIA Turing cards on macOS 27.3 under Anathema. It runs
NVIDIA's own open kernel modules (620.70.06) and GSP firmware under a macOS OS layer written for this driver.

m1guelkx started it on a GTX 1650 and is away from 18 to about 21 December 2026. Anyone may continue on this branch.

## Result so far

**On 18 December 2026 it lit a GTX 1650 at its native mode, and macOS reached the desktop. That is one boot.**

| | |
|---|---|
| PC | Ryzen 5 5500, BIOSTAR A520MHP, 32 GB, Above 4G Decoding on |
| Card | GTX 1650, `10de:2188` (TU116), DisplayPort, Samsung Odyssey G30B |
| System | 27.3 build 26C5056a (the release candidate, not 26C62), Darwin 27.3.0, 12 threads |
| Build id | `8487728b4d03`: the `src/`, `build/` and `build.sh` in the commit that added this file |
| Boot line | the usual one, with `npci=0x3000 dart=0` and no `nvc_*` arguments |

From the record of that boot (seconds since the driver loaded):

```
build 8487728b4d03
result ok
stage display up
13.813 display: monitor 0x400 on head 0, EDID 256 bytes
13.839 display: preferred mode 1920x1080, 143.981 Hz, 346500 kHz pixel clock, connector DP
13.858 display: surface memory allocated: 8323072 bytes, pitch 7680, compressible 0
13.902 display: 4 of 4 test writes read back
15.028 display: lit 1920x1080 on head 0, surface 0xc0480000 pitch 7680 (8255 ms)
15.031 display steps: 572 taken, 0 ms of pauses, at least 5944 bytes of stack never used
```

Photos show the desktop, Dock, Terminal, and System Settings > Displays with "Odyssey G30B" and "1080p (Default)".

### What has not been shown

- **Reliability.** The final build has had one boot on a real card. No repeat boots, cold-boot series or long session.
- **Any other card**, including other Turing cards. Any other PC. HDMI. 26C62.
- **The failure paths on real hardware:** undoing a failed mode set, the time limit, `nvc_60hz=1`, and the panic
  screen. They were tested in QEMU only, with the GPU faked. QEMU has no NVIDIA card.
- The final build passed a 60 Hz boot and a boot to the login screen in QEMU. The rest of the QEMU tests were not
  repeated on it; the panic, 144 Hz and undo tests passed on the build just before it.
- `cpus=1`, several monitors, hot-plug, changing the mode, sleep and wake.

There is **no graphics acceleration**. WindowServer draws in software.

## Blackwell (run in a VM only, without the display)

On an RTX 5060 Ti passed through to a macOS 27.3 VM, GSP starts and the GPU user client's smoke test has passed once (copy engine
only); the display has **not run** ([docs/VFIO-TESTPLAN.md](docs/VFIO-TESTPLAN.md)). What Blackwell support adds, all from NVIDIA's
open modules 620.70.06 (details in [docs/DESIGN.md](docs/DESIGN.md), "Card families" and "Large BAR1"):

- GB20x cards are told by `PMC_BOOT_42` (Turing still by device ID). They use `gsp_ga10x.bin` + `ucodes_ga10x.bin`,
  pinned by SHA-256, read from `/private/var/db/nvclean/` because they do not fit in the kext collection (README).
- RM boots GSP through FSP on Blackwell (`kgspBootstrap_GH100`); nothing in the OS layer changes for it.
- The registers the driver touches itself have a Blackwell table: BAR1 bind at 0xB80F60/64, PRAMIN window at 0x10FD40,
  page-table format 3. Turing's table is the old values, checked by `tools/hostcheck.c`.
- Large BAR1: RM is limited to the first 256 MB of a larger BAR1, with static BAR1 off; the CPU-reachable part of BAR1
  is worked out from the root port window and the address width. `nvc_bar1mb` changes it.
- Ampere and Ada would use the same firmware and Turing's registers: refused unless `nvc_untested=1`.

- `nvc_mock=1`: a test hook for a mock NVIDIA device in QEMU (no GSP, no display engine). NVIDIA's code is not run;
  NVClean's own BAR1 test (every power of two up to the BAR size, read back and through PRAMIN) and a display start at
  the boot mode with the real hand-over run instead, as numbered steps (`nvc_pause`, `nvc_stop`), with
  `nvc_mock_fail=` / `nvc_mock_hang=` (stages `start`, `bar1test`, `surface`, `pattern`, `modeset`). Off by default.
- Found with the mock: macOS 27.3's PCI configurator gives a BAR1 of 2 GiB or more an unusable address, so NVClean
  leaves the card alone. Large resizable BARs may need the loader to shrink BAR1 to 256 MiB before macOS starts
  (BLACKWELL-TESTS.md); until then, resizable BAR off.

Test plan for the first card: [docs/BLACKWELL-TESTS.md](docs/BLACKWELL-TESTS.md).

Smoke test for a GTX 1650 (TU116) before anything of this branch merges: [docs/TU116-SMOKE.md](docs/TU116-SMOKE.md).

### Provenance: notes from a team that read another driver were used

This branch and destinal's later NVClean branches **did use** facts-only notes (nv-cleanroom/spec 01-04 on destinal's
side) written by a separate team that had read NullMoth's driver. No code, names or structure of that driver are in
NVClean, and nobody who wrote NVClean code read it; but the notes did inform facts and some design choices, and they
were released to the writers before NVClean's owner had agreed to such notes. The conditions agreed on hub #1833:

1. Every fact taken from the notes names the line in NVIDIA's open modules 620.70.06 (or another public source) that
   confirms it; that is the source of record. Facts without one are removed. For this branch:
   [docs/SOURCES.md](docs/SOURCES.md).
2. Every design choice the notes influenced is listed for review: [docs/NOTES-INFLUENCE.md](docs/NOTES-INFLUENCE.md).
3. This section, and the README, say so.
4. `4033433` on `agent/nvclean` (build `8487728b4d03`) stays as it is; nothing here rewrites it.
5. Nothing merges into `agent/nvclean` until that exact build has booted to the desktop on the GTX 1650 again.

## What you need

| You have | You can |
|---|---|
| GTX 16 or RTX 20 (Turing) | Run it as it is. Only the GTX 1650 is tested |
| RTX 30, 40 or 50 | Not run it yet: the driver refuses the card. Adding it is a task below |
| No NVIDIA card | Work on the user-space interface design, port NVK, review, or test in QEMU that a boot still works |

Also: a PC that already boots Anathema 27.3, a USB stick, and Linux (Debian or WSL) to build. No Mac is needed.

## The clean-room rule

This driver is MIT. NullMoth's driver is under PolyForm Noncommercial: none of its code, names or structure may come
in. Nobody who wrote NVClean code has read it, but facts-only notes from a team that had read it were used on
destinal's branches (see "Provenance" above); each such fact now has a public source of record.
**If you have read NullMoth's source, please don't write code here.** You can still test and report. Don't copy its code,
names or details into issues, commits or prompts for an AI agent.

Allowed sources: NVIDIA's open kernel modules (MIT), Mesa's NVK and nouveau, Apple's open source (xnu, IOGraphics),
MacKernelSDK, this repository, and your own test results. [docs/DESCRIPTION.md](docs/DESCRIPTION.md) is the brief the
driver was written from. Its section 7 is about the first author's own setup.

Never commit NVIDIA's firmware, a built kext or a kext collection. `build.sh` downloads the firmware and checks it.
A build that is given to anyone else is made with `NVC_NO_FIRMWARE=1` (no firmware inside; the driver reads it from
`/private/var/db/nvclean/`, see README and THIRD_PARTY.md). This is a proposal to m1guelkx, whose driver this is.

## Build

In Debian or another Linux, from the repository root:

```
cargo build --release -p anathema-kextld
ANATHEMA_KEXTLD=$PWD/target/release/anathema-kextld tools/m27/kext/NVClean/build.sh
```

The result is `~/nvw/NVClean.kext`. It contains NVIDIA's firmware, so don't upload it. The build id is a hash of the
sources, so an unchanged checkout must give `8487728b4d03`.

## Put it in a kext collection

macOS here loads no kext from disk: the kext must be linked into `xkc.bin`.

`anathema-core` **does not know NVClean yet.** The tested collection was linked with a private hook on an older `main`.
The equivalent on today's `main` should be:

1. Add `("NVClean.kext", "net.summyt.anathema.nvclean")` to `OPTIONAL_KEXTS` in `crates/anathema-core/src/kc.rs`, and
   raise the array length and `LINK_REV`.
2. Put `NVClean.kext` in the assets folder and run the kernel step.

**This has not been tried on current `main`.** Check these:

- The tested collection had `AnathemaACPIPlatform` from `cf41a522` (#165) or it would not have worked: without it macOS
  puts the card's BAR3 on PCI configuration space. #165 is in `main`.
- The link reports no new unresolved symbols compared with the same collection without NVClean.
- The collection ends below `0x6000000` in memory (it loads at `0x2000000`). The tested one ended at `0x44ee040`.
- `tools/kc_nosyms.py` was needed on the older linker. The linker in `main` now empties every kext's symbol table itself.

## Boot it safely

1. Boot the collection in QEMU first. That only proves the driver doesn't break a boot.
2. On the PC, put it on the stick as `\anathema\xkc-try.bin` with `\anathema\xargs-try.txt`. The loader uses them for one
   boot, then goes back to your working setup. See [docs/boot-report.md](../../../../docs/boot-report.md).
3. Film the screen. It stands still while the card starts: about 11 seconds in the working boot, at most about 100.
4. Read the record afterwards, also after a crash:

```
grep -E "^(build|result|stage)|display" /private/var/db/nvclean.state
tail -40 /private/var/db/nvclean.state
```

`result running` means that boot died during the start, and the last line is the step it died in. If another boot with
this driver came after it, read `nvclean.prev.state`. `nvc=0` turns the driver off. [README.md](README.md) lists every
boot argument.

Use a test installation. A crash can damage the file system.

## What went wrong on the way

Each of these cost at least one boot, so check them first if you see something similar.

| Symptom | Cause | Fix |
|---|---|---|
| GSP starts, then WindowServer crash loop or a reset | macOS put BAR3 on PCI configuration space (MCFG) | `AnathemaACPIPlatform` with #165. The driver checks this and refuses. Moving a BAR in the driver hung or reset the PC |
| Every BAR1 access reads `0xbad0acXX`, frozen screen | The console drew into BAR1 while RM switched it to virtual mode | Nothing may draw from before `rm_init_adapter` until the new surface is lit |
| Silent restart at RM control `0x801e01` | `rm_init_dynamic_power_management` was never called, so a mutex was null | Call it after `rm_init_private_state` |
| Silent restart after `rm alloc 0x40` | `NvKmsKapiAllocateMemoryParams.compressible` was null, and NVIDIA writes through it | Fill in every request as nvidia-drm does. Zero is not always a default |
| Panic about a second after the new screen (QEMU) | The console moved to a wider screen before its old buffers were freed | Release the console first, then move it |
| Panic looks like a hardware reset | Nothing is drawn during the start | `panic.cpp` draws the panic log itself (seen in QEMU only) |

[docs/DESIGN.md](docs/DESIGN.md) explains the design and the reasons in detail.

## What to do next

**Needs a Turing card**

1. Boot it ten times in a row, warm and cold, and report every `result` line.
2. Try other Turing cards, HDMI, other resolutions and `nvc_60hz=1`.
3. Test a forced failure on a real card: `nvc_stop=N` should bring the boot screen back.
4. Make it robust: monitor hot-plug, mode changes, sleep and wake.

**Needs an RTX 30, 40 or 50**

5. Add the card family: its GSP firmware from the same NVIDIA package (pinned by SHA-256), the family checks in
   `fb.cpp` and `nv.c`, and the Turing registers that `check.c`, `gpu.c` and `panic.cpp` touch directly. On one PC with an
   RTX 30 card, CPU writes far into a large BAR1 were lost. The driver detects that but has no fix.

**Needs no NVIDIA card to start**

6. Add NVClean to `anathema-core` as described above, off by default.
7. Design the user-space interface: an `IOUserClient` on `NVCleanGPU` for memory, channels, submission and waits. Agree on
   it with whoever ports NVK and with destinal's AnathemaMetal work before writing it.
8. Port NVK (Mesa's Vulkan driver) to build on macOS against that interface. Metal would sit on top of Vulkan.

**Don't publish an accelerator until a Metal driver stands behind it.** WindowServer aborts at start if the framebuffer
claims one and Metal can't create a device.

## Security notes

- The driver runs NVIDIA's signed firmware on the card, and the card can read and write system memory. The tested boot
  line has `dart=0`, so no IOMMU limits it.
- The kext is linked into the collection, so macOS checks no signature on it, as with every Anathema kext.
- It writes one text file as the kernel, `/private/var/db/nvclean.state`, readable by every user. It holds PCI
  addresses, register values and kernel addresses. Read it before you post it.
- It relaxes no signature, entitlement, sandbox or quarantine check.
