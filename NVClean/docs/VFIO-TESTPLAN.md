# NVClean on a Blackwell card passed through to a macOS 27.3 guest

The first real run of NVClean's Blackwell path and of the GPU user client (docs/GPU-INTERFACE.md). The card is the
test PC's RTX 5060 Ti (GB206, 10de:2d04, 16 GB), reserved for VMs with vfio-pci while the host's desktop runs on its
Intel GPU. The RTX PRO 4000 (GB203, 24 GB) this plan was first written for follows when it can be powered; section 1
covers fitting it as a second card. Same shape as AnathemaNouveau's plan
(`tools/m27/kext/AnathemaNouveau/docs/TESTPLAN.md` on `agent/nouveau`, section 1), so results compare.

## 0. Results on the RTX 5060 Ti (2026-12-19)

| run | result |
|---|---|
| R0 | passed: own IOMMU group (with its root port), vfio-pci on both functions, BAR1 already 256 MiB, resets `flr bus` complete. `PMC_BOOT_42` 0x1b6a1000 (architecture 0x1b, implementation 6 = GB206) |
| R1 | passed: Debian 13, kernel 6.12, NVIDIA's open modules 620.70.06: 16311 MiB, 12 GiB of VRAM written and computed on without a wrong sampled block, 53.7 C at most. Again after a reset: the driver loads and `nvidia-smi` reads the card |
| R2 | passed (26C62, nothing observed on the monitor). `nvc=0`: NVClean stays off and IONDRVFramebuffer has the card's boot screen. Without the firmware files: both named as not found, card not started, `result failed`, no panic |
| R3 | passed on the first attempt (build e28ae2bfe038): both files read and their SHA-256 right (0.5 s), `rm_init_adapter` 2.5 s, BAR1 bound through 0xb80f60/64, format-3 walk right, `BAR1 test: PASSED`, BAR1 put back in physical mode, `result gsp-only`, clean shutdown and reset. Nobody watched the monitor, so whether the boot screen came back is not known |
| R5a | first start (build 8f286a85b2bc): GSP up in 2.5 s, BAR1 left to RM, boot console checked page by page, no panic, clean reset. Smoke test 15 passed, 1 failed: the CPU mapping of a video memory buffer, where that version of the test stopped. Cause and fix in 4.2 |
| R5a, again | build 15087acf8b90: GSP up in 2.5 s; smoke test 17 steps passed, the CPU mapping of video memory among them, then a guest panic at the first `VM_BIND`: kernel stack overflow (4.2). The host and the card were not affected, clean reset. Bindings, channels and EXEC have not run on a card |
| R5a, third | build 629d3d950d4d: smoke test 27 passed, 1 failed, 8 skipped. First time on a card: `VM_BIND` (system and video memory, sparse, overlap refused) and `CHANNEL_ALLOC`. The first `EXEC` never ran: nothing written after 2 s, no error from RM. No panic, clean shutdown and reset. Cause in 4.2; the fix has not run on a card |
| R5a, fourth | build 757ea90143bd: **smoke test 37 passed, 0 failed, 0 skipped**. The first work on a card: a value written by `EXEC`, copies to and from video memory, CPU reads and writes of it, sparse reads, an `EXEC` after a wait, and 200 submissions with a median of 57 us from submit to wake (worst 2.6 ms). Our doorbell matches RM's. A buffer closed while mapped was held, then freed. No panic, clean shutdown and reset, no new link errors. One run, one channel, copy engine only |
| R4 | **passed, seen on the monitor** (2026-12-19, 18:35 to 18:39, one start, 26C5056a, build 757ea90143bd): 2560x1440 at 59.951 Hz, 241.5 MHz pixel clock, DisplayPort. The owner watched: eight colour bars, the grey ramp, the white edge on all four sides, and the square kept moving. `result ok`, no panic, clean shutdown and reset, no link error. A test pattern: the guest ran no WindowServer, so this is not yet a desktop. The display start took 15.9 s, 15.0 s of it the record's own drive flushes, so the bars came at about 30 s |
| R5-R8 | not run |

- **ROM**: when the firmware made the card the primary display, Linux's sysfs `rom` file is the shadow at 0xc0000 and
  reads nothing. The VBIOS is readable from a Linux guest through BAR0 at 0x300000 (`NV_PROM_DATA`, 1 MiB, read only);
  the option ROM inside it is the image chain that starts with code type 0 and ends with the EFI image (code type 3,
  last-image bit). Given to QEMU with `romfile=`, OVMF loads the card's display driver from it.
- **No monitor, no boot screen**: with nothing plugged in that driver binds to the card but makes no display, so there
  is no framebuffer in BAR1, and NVClean leaves the card alone (`nvc_gsponly=1` too).
- **QEMU's PCIe slot**: QEMU 11.1.4 as distributed reports a card present at start as "slot empty, link down" (emulated
  cards too). macOS then skips the card (`pcie-root-port`: it claims link-active reporting) or writes slot control 0x7c0,
  which switches the card off while drivers probe (`ioh3420`: NVClean read device ID 0xffff and refused it). Linux and OVMF
  do not mind. `ioh3420,power_controller_present=off` works.
- **The macOS stick as a USB disk**: OVMF missed it in 2 of 5 starts with the card; as a virtio disk it has always booted.
- **Link**: the root port counts correctable errors (RxErr, some BadTLP), most of them under load; none uncorrectable.
  Every run records the port's counters before and after. Stop on an uncorrectable error, a link speed or width that
  stays lower, or a clear jump in the rate.

## 1. Host set-up (once; items 2-4 are for a second card next to the host's own)

1. **Firmware**: IOMMU on, Above 4G Decoding on, CSM off. Kernel command line `amd_iommu=on`/`intel_iommu=on`,
   `iommu=pt`.
2. **Resizable BAR**: macOS 27.3's PCI configurator gives a BAR1 of 2 GiB or more an unusable address, and NVClean
   then leaves the card alone (BLACKWELL-TESTS.md). QEMU shows the guest the BAR sizes the card has on the host. So
   BAR1 must be 256 MiB on the host side before the VM starts. Do it per device, not with the firmware's global switch,
   which the host's 5060 Ti also uses:
   - with the card bound to vfio-pci but no VM running, unbind it
     (`echo 0000:BB:00.0 > /sys/bus/pci/drivers/vfio-pci/unbind`);
   - check what it offers with `cat /sys/bus/pci/devices/0000:BB:00.0/resource1_resize`;
   - write the 256 MiB size, `echo 8 > .../resource1_resize` (bit n = 2^n MiB);
   - bind it again and check `lspci -vvv -s BB:00.0` shows `Region 1: ... [size=256M]`.
   If the kernel refuses (another function still bound, or no room in the window), stop and report.
3. **IOMMU group**: the card's functions (00.0 VGA and 00.1 HDMI audio, and any other function `lspci -s BB:00`
   lists) alone in their group, at most with their PCIe root port. The 5060 Ti must be in another group. If the slot
   shares a group with chipset devices, use another x16 slot. Do not use the ACS override patch on the daily PC.
4. **Binding**: the PRO 4000 is `10de:2c34` (subsystem `10de:2052` or a vendor's), the 5060 Ti `10de:2d04`: the GPU
   functions differ by device ID, so `vfio-pci.ids=10de:2c34` on the kernel command line, with
   `softdep nvidia pre: vfio-pci` (and `nouveau`) in modprobe.d, keeps the host's NVIDIA driver off the PRO 4000 and
   on the 5060 Ti. **The HDMI audio functions of both cards may have the same ID** (`lspci -nn -s BB:00.1` and the
   5060 Ti's): if they do, do not put that ID in `vfio-pci.ids` (it would take the 5060 Ti's audio too); bind the PRO
   4000's audio by address instead, with `driver_override`
   (`echo vfio-pci > /sys/bus/pci/devices/0000:BB:00.1/driver_override` before `snd_hda_intel` loads, e.g. from a
   udev rule on that address). After boot: `lspci -nnk -s BB:00` shows `vfio-pci` for every function of the PRO 4000,
   and `nvidia` still has the 5060 Ti (`nvidia-smi -L` lists only it).
5. **Reset**: `cat /sys/bus/pci/devices/0000:BB:00.0/reset_method` should list `flr` and `bus`. Test once with no VM:
   `echo 1 > .../reset`, then `lspci -vvv -s BB:00.0` still shows the BARs (BAR1 256 MiB) and `setpci -s BB:00.0
   COMMAND` is sane. After a reset the card's FSP boots again on its own (RM waits for it: "FSP secure boot"); the run
   record shows how long it took.
6. **VBIOS for the record** (local only, never uploaded or committed): `echo 1 > .../rom; cat .../rom > pro4000.rom;
   echo 0 > .../rom`; its size, SHA-256 and whether it has an EFI image (PCI ROM header chain, code type 3). The guest
   needs that EFI image for its boot display (2).
7. `/dev/vfio/<group>` owned by the user that runs QEMU; memlock at least the guest RAM.

## 2. Guest set-up

- macOS 27.3 (26C5056a or 26C62, recorded per run), q35, OVMF, 8 GiB, 4 vCPUs. Headless on the host: VNC on localhost
  only, nothing on the owner's desktop.
- **Boot display: the passed-through card itself.** NVClean takes a card only when the boot screen is in that card's BAR1, which
  is also the path a real PC takes. So `-vga none`, no other display device, and the card's ROM exposed
  (`romfile=` with the local dump, section 0; or `rombar=1` where the host can read it): OVMF runs the card's EFI GOP and the
  boot screen, Anathema's loader and macOS's boot framebuffer are on the card. A monitor on one of the card's outputs
  (DisplayPort first) shows them; the owner reports what it shows. With no monitor attached the GOP makes no display
  (seen, section 0): such a run is invalid, not failed.
- If OVMF does not run the card's GOP (no EFI image, or it fails), the fallback is a second display device for the
  guest. NVClean then refuses the card ("the boot screen is not in this card's BAR1") and nothing below can run until
  NVClean has a path without a boot screen (as AnathemaNouveau plans).
- Devices:
  ```
  -device ioh3420,id=rpnv,bus=pcie.0,chassis=9,slot=9,power_controller_present=off
  -device vfio-pci,host=0000:BB:00.0,bus=rpnv,addr=00.0,multifunction=on,romfile=gb206.rom
  -device vfio-pci,host=0000:BB:00.1,bus=rpnv,addr=00.1
  -fw_cfg name=opt/ovmf/X-PciMmio64Mb,string=0
  ```
  (and every other function of the card on the same port).
- **Firmware files**: NVClean reads `gsp_ga10x.bin` and `ucodes_ga10x.bin` (620.70.06, 74 MB) from
  `/private/var/db/nvclean/` and checks size and SHA-256. Put them on the guest disk once: boot the guest with
  `nvc=0`, copy them from `$NVC_WORK/fw` over the guest's network (scp) or from a disk image attached for that boot,
  check `shasum -a 256` against `tools/fetch_firmware.sh`'s values, shut down, and keep that disk as the base the runs
  start from (copy-on-write per run). Run R2 below checks the refusal path without them.
- Boot args: the usual Anathema line (`npci=0x3000`, `-v`), plus per run below. Record them per run.
- The kext collection: NVClean as built by `build.sh` at the run's commit (its build id is in the record).

## 3. Register tracing

As AnathemaNouveau's 1.3: QEMU's VFIO trace events (`vfio_region_read/write`, config accesses, interrupts, resets)
to a file, `x-no-mmap=on` only for runs that need every BAR0 access (slow). The baseline is a Debian guest with
NVIDIA's open driver 620.70.06 and the same passthrough, run once from a fresh host boot and once after a reset, so
NVClean's BAR0 sequence up to `rm_init_adapter` can be diffed against NVIDIA's own on the same card.

## 4. Runs

| run | boot args | what it shows | pass | stop if |
|---|---|---|---|---|
| R0 | (host) | 1.1-1.7 | group, binding, 256 MiB BAR1, reset, ROM as described | anything differs: report, do not start a VM |
| R1 | Debian guest, NVIDIA 620.70.06 | the card and set-up work at all | `nvidia-smi` shows it; console on its output | the card or the set-up is the problem, not NVClean |
| R2 | `nvc=0`, then no firmware files | probe; `PMC_BOOT_42 0x1b6...: Blackwell GB20x`; the refusal path | desktop on the boot framebuffer; then "firmware ... not found", `result failed`, boot screen kept | a hang or a wrong refusal |
| R3 | `nvc_gsponly=1` (files in place) | FSP and GSP boot, BAR1 bind registers at 0xB80F60/64, PRAMIN at 0x10FD40, format-3 page walk, BAR1 test | `result gsp-only`, `BAR1 test: PASSED`, boot screen back | GSP does not boot: R1's trace to compare |
| R4 | `nvc_timeout=30 nvc_pattern=100`, someone at the monitor (4.1) | the display | `result ok`, the test picture at the monitor's own mode, the square moving | see 4.1 |
| R5a | `nvc_gsponly=2 nvc_timeout=30`, then the GPU smoke test; nobody needed at the monitor (4.2) | the user client without the display code | as R5; the record says "BAR1 left to RM" | as R5 |
| R5 | none, then the GPU smoke test in the guest | the user client: ABI/FEATURES, DEVICE_INFO (GB206, 0x1b6, 16 GB; GB203: 0x1b3), CLASS_LIST (0xce97, 0xcec0, 0xcab5), BO_NEW VRAM and GART, CPU maps of GART only (of VRAM: refused), VM_BIND map/unmap and sparse, CHANNEL_ALLOC, EXEC of a push that writes a value, a timeline signal reached, SYNC_WAIT woken by the completion event (not by the 2 ms fallback: the test times it) | each step passes, values read back | a step fails: the record and the kernel log name the RM call and status |
| R6 | as R5, with a push that faults (bad VA) | channel errors | EXEC afterwards returns kIOReturnNoDevice; the record has the Xid; the guest and the desktop stay up | the guest hangs or panics |
| R6a | as R5, with `--engines` (4.3) | compute, 3D, tiled copies, a full ring, two channels, two programs, no old data in new video memory | each step passes | as R5 |
| R7 | 10 runs of R4+R5 with a reset between (FLR, then one series with a bus reset) | repeatability | 10/10 | a run that needs a host reboot |
| R8 | `nvc_stop=N` at a few display steps, `nvc_timeout` short | the undo paths on real silicon | boot screen back, guest up, record says why | a hang |

The GPU smoke test is `tools/agpu-smoke.c`, a macOS command-line program over AnathemaGPU.h, built on Linux without
Apple's SDK by `tools/build_smoke.sh` and run in the guest as root: no options for R5, `--engines` for R6a, `--fault` for R6, `--sync` for what
works under `nvc_mock=1`. It prints one line per step and exits 1 if any failed. Rehearsed on macOS 27.3 (26C62) with a
mock card and `nvc_mock=1`: `--sync` passes (10 of 10). Its GPU steps
have passed on GB206 (R5a) in the version before CPU maps of video memory were removed: seven starts, and `--fault` in one of them
(a copy from an unmapped address: Xid 31, the waiter released after 30 ms, a new channel worked). The version without those maps passed nine starts on GB206: a plain one, then each `--engine` test in a start of
its own, with "direct map refused" and "copied mapping" in every one. Not run on a card: `--fault` on that version, a fault while a
second program works, and the recovery after a refused command (nothing was refused).

### 4.1 R4: what the monitor shows

A guest whose kernel console is the serial port (`serial=3`) draws almost nothing after its first lines, and without a
desktop a working display is simply black, as is a failed one (the driver clears the boot screen). Hence `nvc_pattern`.
Times from the start of the VM; the first four from R3 and the mock card, the display start on real hardware is a guess.

| about | on the monitor |
|---|---|
| 0-3 s | the monitor wakes; firmware logo, then Anathema's loader text (1280x800, so large and possibly stretched) |
| 8-10 s | black, with a block of small white kernel text at the top; then it stands still |
| 13-20 s (about 30 s in the run of 2026-12-19) | black or "no signal" for a few seconds while the monitor changes mode |
| then, 100 s | **good**: eight colour bars (white, yellow, cyan, green, magenta, red, blue, near black), a grey ramp below, a thin white edge on all four sides, a white square walking along the bottom |
| at the end | the last picture stands still for up to 3 minutes (shutdown), then "no signal": the card was reset. Normal |

| on the monitor | means | the run |
|---|---|---|
| text stands still for more than 35 s after it stopped | the start hangs; at 30 s the time limit gives up | ends by itself |
| black, no picture, backlight on | the display was refused or undone, or it is lit but shows the wrong memory: the record tells which | ends by itself |
| "no signal" for more than 20 s | mode set without a working link | ends by itself; or stop it now |
| bars, but the square stands still | lit, the CPU's writes stop arriving | let it run: the record is wanted |
| bars sheared, torn, wrong colours, an edge missing, flicker | pitch, format or timing wrong | photograph, let it run |
| garbage, flashing, "out of range" | wrong timing | stop it now |
| white text on black with "panic" | the guest crashed | photograph; ends by itself after some seconds |

Stopping it now means ending the VM: the card is reset when QEMU closes it, and the monitor loses its signal. A wrong
mode does not harm a monitor that rejects it, but there is no reason to keep one on a flashing picture.

### 4.2 The GPU user client without the display

Not after `nvc_gsponly=1`: that puts BAR1 back in physical mode, while RM's memory scrubber keeps its channel's USERD in
video memory and drives it through BAR1 (`ceutilsConstruct`, `bUseBar1`; in R3 at BAR1+0x6c0000), and a CPU mapping of a
VRAM buffer would reach someone else's memory. Clients are refused in that state, and after a failed display start.
`nvc_gsponly=2` leaves BAR1 to RM. RM maps the boot console at BAR1 offset 0; on GB206 R3 read that page as video memory
0, the same as in physical mode, so the boot screen keeps working. The driver checks every page of it first and falls
back to `nvc_gsponly=1` otherwise (Turing's console is at 0x10000). Seen working on GB206 (R5a).

What R5a's first start found: RM decides what `NV04_MAP_MEMORY` makes by the privilege its client was made with, not the
caller's (`serverMap_Prologue`). The user client's RM client is a user's on purpose, so RM prepared a Linux mmap and
returned a bus address with status 0 for video memory; for system memory it refuses, so `CHANNEL_ALLOC` would have
failed next. The kernel now maps a duplicate of the memory on a kernel client of the connection's own, and logs RM's
status when a step of that fails. The BAR1 test never saw it: its client is the kernel's. The same start logged an
assertion at osmemdesc.c:1243 for each system memory buffer freed: our `os_unlock_user_pages` refused where there is
nothing to unlock. Neither path runs on the mock card; `tools/accelcheck.c` checks the first on the build machine
against a model of RM's rules.

What its second start found: `VM_BIND` and `EXEC` each kept 16 KiB of arrays on the stack, and a kernel stack is 16 KiB, so
the first `VM_BIND` was a double fault. Those arrays are on the heap now, and the build refuses large frames in the driver's own
code (384 bytes in the user client, 1 KiB in the rest of `src/kext`, 1.5 KiB in `src/nvos`). `tools/clientcheck/` runs the
whole user client on the build machine, over a model of RM and the GPU, with the smoke test, at the interface's limits, with a GPU
that hangs, with two threads, and with each RM call refused in turn. Each call has a stack of the kernel's size, and 12 KiB of it must be
left at every RM call (what NVIDIA's driver gives RM on Linux). The client of that start fails it in `VM_BIND`. The model cannot show how deep RM
really goes, what GSP refuses, or whether the engines accept our methods.

What its third start found, by comparing each step of a submission with NVIDIA's code afterwards. With all four fixed together
the fourth start passed, so the card confirms them as a set, not each alone:

| step | NVIDIA's open modules 620.70.06 | ours in that run |
|---|---|---|
| doorbell | BAR0 0xBB0090: `NV_VIRTUAL_FUNCTION_DOORBELL` 0x30090 counts from 0xB80000 (`GPU_GET_VREG_OFFSET`) | **wrong**: bare 0x30090, so the host was never told of the work. Enough to explain the run |
| GPU mapping of cached system memory | `CACHE_SNOOP_ENABLE` (`nv_gpu_ops.c`, nvidia-push) | **wrong**: not set, so non-coherent; the GPU could have read old memory |
| ring space | Blackwell's USERD has only `GP_PUT` | **wrong**: read `GP_GET`, so the ring would have looked full for good after 1023 entries |
| copy engine | the partner list is asked with the channel's class | **wrong**: asked with the copy class, refused, fell back to COPY0. RM finds the partner itself on this card |
| channel class, work-submit token, `GP_PUT` at 0x8c | 0xca6f; RM's token written as it is | same |
| scheduling | engine objects, then `GPFIFO_SCHEDULE`, no bind (RM's own watchdog channel) | same |
| GPFIFO entry, extended base | `SET_PB_SEGMENT_EXTENDED_BASE` carries address bits 40 and up; RM sets it to 0 | same: our addresses are below 2^40 |
| semaphore release, interrupt | `SEM_ADDR_LO`..`SEM_EXECUTE`, `NON_STALL_INTERRUPT` | same |

`tools/rmmodel.h` had our assumptions in it and could not show this. It now has NVIDIA's rules, and with the old doorbell the smoke test fails
there as it did on the card. The driver also compares its doorbell with RM's before it makes a channel. A channel that gets
stuck is reported before it is freed ("stuck:" lines: USERD, ring, error notifier, channel RAM, runlist, fault registers, saved host
context, GSP's view), with `nvc_clientlog=1` already when a wait of a second or more times out. The 5.7 s that `CHANNEL_FREE` took are mostly the
driver's own 5 s of waiting for the work.

Runs of code new to a card get `kernel_stack_pages=8` (XNU's own boot argument: 32 KiB kernel stacks) and `nvc_clientlog=1`,
which logs each client call as it starts and ends with the stack it left unused. With `agpu-smoke --console` the serial log then
names the step a panic happened in. After an unclean end the guest's disk is kept, and booted without the card for the record.

The smoke test goes on after a failed step and lists what it skips. It gives a channel that stalled no more work, frees
the channel before its memory. The CPU never maps video memory: the test sees it through copies by the GPU.

### 4.3 `agpu-smoke --engines`

Nine steps after the plain copies, on the same channel. Each needs the one before to have left it working.

| step | what it shows | how it could fail on a card though the model passes |
|---|---|---|
| inline write | the compute engine takes methods (data from the push itself) | class or subchannel not set up for compute |
| compute | a program of 1024 invocations reads and writes system memory | launch descriptor or shader encoding wrong for this chip; memory windows |
| 3D clear | the 3D engine fills a rectangle in video memory and nothing beside it | state the clear needs and we did not set |
| tiled copy | PTE kind 6 and block-linear copies agree, there and back | kind refused for the page size |
| tiled layout | the blocks lie in memory as Mesa's NIL describes them | raw reads of a tiled page are not plain |
| full ring | 3000 submissions without waiting, none lost (the ring holds 512) | ring accounting without `GP_GET` |
| two channels | two channels wait for each other by semaphore, so both must run | time slicing, or the second channel never scheduled |
| two programs | a second process with its own connection copies at the same GPU addresses at the same time | address spaces mixed up |
| new video memory | 32 MiB of new memory after two programs left a mark in 32 MiB; one of them ended without giving it back | RM's scrub on free is off or late |

`--engine NAME` runs one of them alone: `inline`, `compute`, `clear`, `tiled` (both tiled steps), `ring`, `channels`, `programs`,
`memory` (with the two programs, whose leftovers it looks for). On a card each gets a start of its own, after a plain one.

**When the card refuses a command.** For the first five steps a mistake in our methods is the likeliest failure, and RM answers it by
killing the channel. The test then opens a new channel ("channel after refusal") and goes on, so one refused command does not fail the
steps after it. Such a start has failed, but the series may go on if all of this holds: the step is one of those five, the Xid is one
of 13, 32, 39, 40, 41 or 69 (an error of the command itself), the new channel works, and the guest, the host and the shutdown are
perfect. Anything else ends the series: wrong data without an Xid, a push that never ends, an MMU fault (31), any other Xid, or
a second refusal.

With `--sync --engines` (mock card) only the start of the second program is tried.

The last step cannot prove more than it sees: RM decides which memory it hands out. RM's source says that freed video memory
is scrubbed by default on this chip (`bScrubOnFreeEnabled`, `memmgrScrubRegistryOverrides_GA100`).

The compute program and its launch descriptor are in `tools/agpu-shader.h`, made by `tools/agpu-shader-gen.c` with Mesa's compiler
for the classes 0xc5c0, 0xc7c0 and 0xcec0. Another class skips that step. `tools/gpumodel.h` is the model of the engines for the build machine: it is written
from the same headers as the test, so it finds mistakes in the test and the driver, not in our reading of the headers.

Each run keeps: build id, macOS build, boot args, host kernel, QEMU version, the reset used before it, the record
(`nvclean.state`, `nvclean.prev.state`), the guest kernel log, the trace if any, and the smoke test's output. Kept per
run in the work directory, not uploaded. One line per run series goes in PROGRESS.md and #builds.

## 5. What passthrough cannot show

A real PC's PCI windows and BAR placement (the guest's are QEMU's), large BAR1 as the firmware sets it (here forced to
256 MiB), the panic screen on a real reset, cold boots, and the Dell lab's native runs (BLACKWELL-TESTS.md). Those
follow once R4-R7 pass.
