# nvclean

A display driver for NVIDIA Turing GPUs (built and meant for the GTX 1650, TU116), and
Blackwell GB20x (RTX 50, RTX PRO Blackwell), on macOS 27.3 x86_64 under Anathema. It takes the card, starts the GSP firmware with NVIDIA's open resource manager, lights the monitor's native
mode with NVIDIA's modesetting core, and publishes an `IOFramebuffer`. WindowServer composites in software: there is
no accelerator yet.

## Authors

- **[m1guelkx](https://github.com/miguelo96)**: original author. Started NVClean and wrote the first version, for Turing cards, which
  reached the macOS desktop at native resolution on a GTX 1650 on 18 December 2026. Turing support, reliability and hardware tests.
- **[destinal](https://github.com/destinal)**: Blackwell support, the mock device, the GPU interface, and the display and Metal work on Blackwell.

## Status

**Status: several native boots to the desktop on one GTX 1650 at 1920x1080, 144 Hz (December 2026). Both of the driver's own
GPU tests have passed on it, one boot each: channels, copies, a compute program, a 3D clear, a full ring and recovery from a fault.
A normal program has used it too: `agpu-smoke` passed `basics`, `limits` and `speed` through the user client (22 December, two boots) and `race` (one boot; `fault` not run), and NVK, Mesa's Vulkan driver, passed its small tests
down to a draw. The last of these boots was of the code with `main` merged in, build `e8c5e9b21160`.** See
[HANDOFF.md](HANDOFF.md) for what is tested, what is not, and how to continue.
On Blackwell only an RTX 5060 Ti in a VM has run it: GSP starts, the GPU user client's smoke test passes, and the display was lit at 2560x1440, 60 Hz over
DisplayPort ([docs/VFIO-TESTPLAN.md](docs/VFIO-TESTPLAN.md); 19 December, and later rounds there).

**Provenance:** destinal's branches (this one, PR #334, and later) used facts-only notes from a separate team that had
read another driver. Each fact used now names its public source ([docs/SOURCES.md](docs/SOURCES.md)), and the design
choices the notes influenced are listed in [docs/NOTES-INFLUENCE.md](docs/NOTES-INFLUENCE.md). Details in HANDOFF.md.

| Family | Cards | Firmware | Status |
|---|---|---|---|
| Turing TU10x/TU11x | GTX 16, RTX 20 (device 10de:1e00-21ff) | `gsp_tu10x`, `ucodes_tu10x`, in the kext | display: several boots on one GTX 1650; channels, copies, compute, 3D clear, fault: by the driver's own tests, one boot each; GPU user client: `agpu-smoke` basics 46/46, limits 44/44, speed 38/38 and Vulkan through NVK, two boots; race 40/40, one boot; fault not run |
| Blackwell GB20x | RTX 50, RTX PRO Blackwell (GB202-GB207, told by `PMC_BOOT_42`) | `gsp_ga10x`, `ucodes_ga10x`, from the Data volume | in a VM on an RTX 5060 Ti (GB206): GSP and the GPU user client work; the display showed the test pattern in one start, no desktop yet |
| Ampere GA107 | RTX 3050 Ti Laptop (`10de:25a0`) | as Blackwell | in a VM (22 December 2026), a card without outputs: GPU work, Vulkan and Metal run (below); no native boot |
| Ampere GA104 | RTX 3070 (`10de:2484`) | as Blackwell | in a VM (23 December 2026), with its own display over DisplayPort at 1440x900: GPU work, Metal suites, and a desktop drawn by the card with the arguments under "A disk for the desktop on the card"; no native boot |
| other Ampere GA10x | other RTX 30 | as Blackwell | refused unless `nvc_untested=1`; never run |
| Ada AD10x | RTX 40 (AD102, 103, 104, 106, 107) | as Blackwell | refused unless `nvc_untested=1`; **never run on a card**: host tests on a model of one only (`FAMILY=ada`, `tools/adacheck`) |

### Cards without outputs (`NVCleanRender`)

The second GPU of most laptops (PCI class 3D controller) shows no picture: every connector hangs on the processor's graphics. The boot
screen is not on such a card, so there is no framebuffer and the console is left alone. NVClean starts GSP and offers the GPU user client,
and AnathemaAccel gives the card an accelerator of its own for Metal, without display pipes (`anametal=0`: none). Taken by default on the Ampere chips that have run, seen on GA107 only;
`nvc_render=1` tries it on a Turing or Blackwell card, which has never been done.

Run on an RTX 3050 Ti Laptop (ROG Flow X13) in a VM with macOS 27.3: `agpu-smoke` 37 of 37, `--race` and `--fault` 40 of 40; NVK's 163 conformance
cases: 151 passed, 12 not supported; the Metal layer's tests 39, 45 and 51, none failed. Copies through Metal: 1.7 GB/s to the card, 82 inside, 6.7 back, as in
Linux on the same card. Not tried: a native boot, sleep, turning the card off when idle, a desktop session with apps on it.

A laptop's card is told whether it runs on mains power, at start and when that changes. In the VM (always mains) the speeds were the same as before.

## Before anyone else runs it

**No build with a GPU user client (`AnathemaGPU`, used by `tools/agpu-smoke.c`) older than interface 1.2 may reach another user: no
release, no build handed out.** The condition for 1.2, that `agpu-smoke` passes on a card, has been met once: build 326bdddb99c2, nine
starts on one RTX 5060 Ti in a VM. On Turing, build 0115a4f4c01d (GTX 1650, 22 December 2026, one boot) passed
`basics`, `limits` and `speed`, and build e8c5e9b21160 (the same day, one boot) those and `race`; **`fault` has not run there.**
That includes the mapping of memory in 4 KiB steps, which also changes the page size flags RM gets for Turing. Build 326bdddb99c2 does not
have it. The first try (8741e32a) failed on the RTX 5060 Ti on 2026-12-19: RM refused 4 KiB at 0x70001000. The second one (03d938fc, RM's
alignment forced) has run only on the model. Any pull request that contains the user client must quote
this section. Programs that can open it: root's, WindowServer's and those of the user who is logged in, unless a boot argument narrows it.

**Who can open it, and what they can do** (since 21 December 2026; builds up to f139e9364ada are open to every program of every user who is logged in, have no
limits, and have the faults listed below: **none of them may be handed out**). The interface is there once the display is up.

- **Root, WindowServer (user 88) and the console user's programs**, as AnathemaVirtGPU: every program of every user who is logged in at the machine
  (`kIOClientPrivilegeLocalUser`), with no question to the user. AnathemaMetal opens it inside each app, so Metal in apps needs it. `nvc_gpuclient=0`
  narrows it to root and WindowServer. So does `nvc_accel=0`, and so does the driver itself in a start in which it took the desktop back from the card.
- **A process whose work the driver had to end three times**, because it kept the card from everybody else, gets no new connection and no more work onto the card. A new process of the
  same program gets the card again, so a browser goes on once it has started its graphics process anew. After nine such jobs of one program within 30 minutes, in however many
  processes, the program is out until the next start. A program is its code, whoever runs it; other programs go on (`src/kext/strikes.h`). WindowServer is never refused.
- **Limits**, for one program (all its connections together) and for all programs in total. Over one of them a call returns `kIOReturnNoResources` before RM or the card is asked:

  | | One program | All together |
  |---|---|---|
  | System memory: buffers' pages, and 4 KiB for each object | a quarter of the RAM | half of the RAM |
  | Video memory as RM hands it out: buffers and page tables | 3/4 of the card's | 7/8 of the card's |
  | Channels | 16 | 256 |
  | Connections | 32 | 256 |

  Boot arguments change them (0 = the default): `nvc_lim_sys`, `nvc_lim_vram` (MiB), `nvc_lim_chan`, `nvc_lim_conn`, `nvc_lim_hook` (points that threads wait for) for one program, the same with `_all` for all
  programs. A refusal is in the kernel log ("client: ... refused ..."), with the limit and its boot argument, the first 16 times a boot.
  A buffer that was closed while the program still has it mapped stays counted. Not counted: what RM keeps for itself for a channel or a connection (their number bounds it),
  and pages kept alive only by a copy of a mapping (`mach_vm_remap`) after the mapping itself is gone. Nothing is set aside for WindowServer, so programs of root's can still
  leave it without.
- **Fixed, found by reading and by tests on the build machine; none was ever seen on a card:**
  - `CHANNEL_FREE` in one thread freed a channel that another thread's `EXEC` still used, and a new channel had its handle a moment too early.
  - A mapping made (`IOConnectMapMemory64`) while the connection closes could use a freed buffer.
  - `VM_BIND` that takes a hole out of a binding could leave a piece mapped without a record of it, so the GPU still reached the buffer after it was freed.
  - Long chains of `SYNC_TRANSFER` overflowed the kernel's stack, and rings of them were never freed.
  - A buffer's map handle was its handle, so an unmap that came after the close took the mapping of the next buffer under that
    handle (IOKit unmaps any mapping of the memory it is given, at any address): a fault in the program, not freed memory. Found on
    the 5060 Ti by agpu-smoke --race (land5-race); map handles are now never reused.
- A program can keep the GPU busy or hang its own channel. The picture is drawn by the CPU, so it should stay; not tried.
- It cannot, by the design: name physical addresses (its channels have user privilege, so the copy engine refuses them), reach another connection's memory (each has an
  address space of its own), map video memory into the CPU, or ring the doorbell itself. Its own channel's ring and completion value are in its address space, so it can
  break its own channel and its own fences, and the fences it shared with others.
- Data another program left in video memory: RM clears it when it is freed. Seen on a GB206, and on a GTX 1650 (0 of 16777216 words left, `nvc_gputest=3`).

It used to map video memory into programs, as a range of BAR1. Such a mapping outlives its buffer, and the range then shows the
next buffer, maybe another program's:
1. **A mapping left over after its buffer was closed.** Fixed first by holding the buffer (seen to work on a card, GB206).
2. **A copy of a mapping made with `mach_vm_remap`.** IOKit has no object for it, so a driver cannot see it and could not hold the buffer.

**Both are closed by the design now: no program gets a CPU mapping of video memory** (interface 1.2, the feature bit VRAM_MAP is
clear, docs/GPU-INTERFACE.md section 3). What the CPU touches is system memory, whose pages stay a program's own for as long as any
mapping or copy of it exists. Tested on the build machine (`tools/clientcheck`); the steps "direct map refused", "closed while
mapped" and "copied mapping" of `agpu-smoke` test it on a card and passed in all nine starts.

MIT licence. NVIDIA's open kernel modules (620.70.06) and the GSP firmware are fetched and checked at build time,
never committed.

## Build (Debian or another Linux)

```
cargo build --release -p anathema-kextld      # in the Anathema repository
ANATHEMA_KEXTLD=/path/to/anathema-kextld ./build.sh
```

`build.sh` fetches NVIDIA's sources at tag 620.70.06 and MacKernelSDK at a pinned commit, downloads NVIDIA's driver
package and takes the four firmware images from it (checked by SHA-256), runs the host checks (`tools/hostcheck.c`),
builds everything, and writes `$NVC_WORK/NVClean.kext` (`NVC_WORK` defaults to `~/nvw`). Needs clang/LLVM (17 or
later), make, xz, zstd, git, curl.

### Builds to be distributed: no NVIDIA firmware inside

NVIDIA's GSP firmware is under NVIDIA's own licence (THIRD_PARTY.md). **Any build that is given to someone else is made
with `NVC_NO_FIRMWARE=1`**: it embeds no firmware at all (the build checks it) and needs no NVIDIA package to build.
The driver then reads every image it needs from `/private/var/db/nvclean/` (Turing: `gsp_tu10x.bin`,
`ucodes_tu10x.bin`; Blackwell: `gsp_ga10x.bin`, `ucodes_ga10x.bin`), checked against the same SHA-256 values, and if one
is missing or wrong it says so and keeps the boot screen. The files are put there on the user's own machine at
install time (Anathema's installer, as for Apple's files: fetched from NVIDIA, hash-pinned, NVIDIA's licence shown;
`tools/fetch_firmware.sh` does the same by hand and keeps the licence next to them). The default, a local build for
one's own machines, embeds Turing's images as before.

### Firmware for Blackwell (and Ampere, Ada)

Only Turing's two images go into the kext. Blackwell uses NVIDIA's `gsp_ga10x.bin` and `ucodes_ga10x.bin` (the same
images as Ampere and Ada: `nv-firmware.h`), 74 MB, 50 MB even with xz: the kext collection must end below
`0x6000000` and has no room for them. The driver reads them from the Data volume when it starts the card (its start-up
thread waits for that volume anyway) and checks size and SHA-256 exactly like the embedded ones:

```
sudo mkdir -p /private/var/db/nvclean
sudo cp gsp_ga10x.bin ucodes_ga10x.bin /private/var/db/nvclean/      # from $NVC_WORK/fw after build.sh
```

Copy them once, after a normal boot (Apple's boot framebuffer works without the driver), from a USB stick. Without
them the driver logs which file is missing and keeps the boot screen. `NVC_EMBED="gsp_ga10x.bin ucodes_ga10x.bin"
./build.sh` would embed them instead, for a collection that has the room.

### The desktop on the card

On the chips in `nvc_desktop_by_default` (`src/nvos/family.c`: GA104, GA107, GB20x) WindowServer draws the desktop on the card by itself, without a boot argument.
On Turing only with `nvc_accel=1`. When it does not work out, the driver goes back to a desktop drawn by the processor **in the same start**:

- the card or its display did not start, or the firmware files or the Metal layer are missing;
- the card did not do a small job (a 64 KB fill, 3 s) that WindowServer gives it before its first picture;
- no picture came within 45 s after WindowServer opened the display pipe, a job of its is out, and the card has finished nobody's job for longer than one may take: the card is stuck
  (WindowServer is then ended, and macOS starts another);
- no picture came although no job is stuck: the PC is slow. It gets twice the time that macOS took to WindowServer's first open, 45 s at least and 300 s at most.
  Then the desktop comes without the card in this start, but **nothing is counted**, however often it happens. A card that shows nothing and has no job out is not told
  from a slow PC, so it costs that wait at every start. The log says which it was, with WindowServer's jobs (submitted, finished, how long the card has stood still with one) and the system's load;
- WindowServer ended twice, each time within 90 s.
- NVIDIA's RM ended WindowServer's work on the card: WindowServer is started again, the second time in one start without the card.

**A register read without an answer** (a PCIe completion time-out, about once in 6 to 7 hours of work on an RTX 3070, cause unknown) reads as all ones. NVIDIA's code gives the card up when the card's ID, asked
twice at that same moment, reads so as well. NVClean takes the card for *in doubt* first (`src/nvos/doubt.h`, `card.c`): it asks for the ID for up to a second, every other access to the card's registers waits
meanwhile, job submissions too, and the lost read is repeated, so its all ones never become data. Not repeated are registers that a read changes (`tools/doubtports.sh` finds them in NVIDIA's headers). Afterwards
RM looks for interrupts, and the card's own processor has to answer a call. Given up, for the rest of the start: no answer for a second, 30 lost reads or 3 s without an answer within a minute, or no answer from that processor.
The log has a line for each lost read (`card: ...`) and the figures after 2 and 10 minutes and every hour.
Not covered: the processor's reads of video memory through BAR1 and BAR2, except the "done" number of RM's own copy channel and copies of page table entries. Programs have no such reads (video memory is never mapped for them; fences, channel state and GSP's queues lie in
system memory); macOS' own look at the screen's surface can get a white spot.

**A card that stops answering** under the desktop ("fallen off the bus", Xid 79, or three looks at it a second apart without an answer) can't be brought back in the same start, nor can another picture be
shown on it. The driver restarts the PC: in order through launchd, and with a reset after 45 s if that hangs. The next start draws without the card, the one after tries it again. Lost before the login
screen, or twice within a day: off until the user presses "Try again" in the companion app, over updates of the driver, too.

**A monitor that is off or unplugged when the PC starts** (no boot screen on the card): the driver takes the card all the same if it is the only graphics device. macOS gets a
1920x1080 screen that nobody sees, and the login and the desktop are drawn into it by the card. The driver looks at the sockets when the card reports a change and every 2 s besides; a
monitor that comes is lit with that picture. It keeps 1920x1080 until the next start, even if it could do more. A PC whose other graphics chip shows a picture, or that has one
at all, keeps using that one: `no usable boot screen` in the log, and the card is left alone for that start.

**A monitor that is pulled, plugged in again or swapped**: the driver asks NVIDIA's modesetting core for its reports about the sockets. Half a second after the last one it looks, and lights the monitor again
with the picture macOS has kept drawing. A pull so short that the monitor was never seen missing counts too. One without a mode of the running size gets the picture scaled into its best mode, in
proportion, until the next start. A loose cable gets one mode set a second at first, then every 2, 4 and 8 s, never more. One monitor at a time: a second one stays dark. `tools/plugsim.c` runs
`src/nvos/kms.c` on the build machine against sockets that misbehave; it proves nothing about a card.

`NVC_TEST_MONITOR=1 bash build.sh` builds a driver for test machines without a monitor (`src/nvos/testmon.h`): `nvc_testmon=S` hands NVIDIA's display core a made-up EDID
S seconds after the display starts (0: it is there from the start), `nvc_testmon_off=S` pulls that monitor S seconds later for 20 s, `nvc_testmon_1440=1` lets it prefer 2560x1440. `nvc_testmon_again`, `_swap` and `_storm`: see that file. Every start of such a build says `TEST BUILD`. Never ship it.

On a system whose shared cache or `com.apple.CoreDisplay.plist` keeps WindowServer on the processor, it opens the pipe all the same and draws without it. The driver sees
that in the lit surface, leaves it alone, and nothing counts against the card.

What happened is kept in `/private/var/db/nvclean.accel` (`src/kext/accelstate.h`), and the companion app says it once:

- one start that failed: the next one tries again; the second in a row: off until another build of the driver;
- a start that stopped without WindowServer ending in order (a hang, a panic, a power cut) before the desktop had been there for half an hour: the next start is plain,
  the one after tries once more, and a second such end means off, as above. So a machine that hangs some minutes after each login does it twice and no more. One that hangs only after more than half an hour is
  not noticed: a hang looks the same as a power cut;
- no record can be written: plain;
- **the card itself does not finish starting** (nothing answers, or the machine stops during it): after 100 s the start is given up and the desktop comes without the card. The next start gives it 40 s.
  When that fails too, the card is left alone at every start and the firmware's picture stays, so that nobody waits again. The slowest of 64 logged starts on real cards took 13 s. Waiting for the disk is not part of the limit.

"Off" ends with another build of the driver, another card, `nvc_accel=1`, or "Try again" in the companion app, which removes the file.

What the system drive needs besides macOS 27.3, for WindowServer to draw through Metal, Vulkan and this driver:

| What | Where, owner and mode |
|---|---|
| both firmware files of the card's generation (above) | `/private/var/db/nvclean/`, root:wheel, 644; the kernel reads them, and without them the card is not started |
| the Vulkan loader and NVK with its ICD file | `/Library/Anathema/Vulkan-MARK/` (`tools/m27/metal/mark.sh`), root:wheel, readable by `_windowserver` |
| the Metal layer, `AnathemaMetal-MARK.bundle` | `/System/Library/Extensions/` |
| the CoreDisplay vendor patch | in the shared cache, which is signed again ad hoc and **no longer carries Apple's signature**: a relaxed check, only for test disks |

AnathemaAccel has to be in the kext collection. No boot arguments: the loader adds `kernel_stack_pages=8` where there is an NVIDIA display card.
The mock card needs no firmware files, so a run on the mock does not notice when they are missing.

## Boot arguments

| | |
|---|---|
| `nvc=0` | driver off: Apple's boot framebuffer driver keeps the card |
| `nvc_accel=0` | the processor draws the desktop, the card shows it. `1`: the card draws it, also on chips where that is not the default, and whatever the record says |
| `anxcardrestart=0` | the PC is not restarted when the card stops answering under the desktop: the picture stands still. 2: only the reset after 45 s, not the orderly way (tests) |
| `nvc_accel_fault=1` | a test: no picture of the desktop ever reaches the screen. `anametalfault=1`: the card's small job counts as not done |
| `nvc_force=1` | start the card although the last boots did not finish starting it |
| `nvc_untested=1` | also take Ampere (RTX 30) chips other than GA104 and GA107, and Ada (RTX 40). They run with Blackwell's firmware and Turing's registers, and have never been tried. On Ada a long job is not interrupted in the middle (`nvc_interrupt=1` would) |
| `nvc_perflog=S` | card without outputs: performance level, power source and temperature to the log every S seconds, when they changed |
| `nvc_mock=1` | test hook for a mock NVIDIA PCI device (QEMU): none of NVIDIA's code runs; NVClean's own BAR1 test (`nvc_mock_bar1_at=OFFSET` adds an offset) and a display start at the boot mode on a surface at `nvc_mock_surface=OFFSET` (default: after the boot screen), with the real hand-over. `nvc_mock_fail=STAGE` / `nvc_mock_hang=STAGE` (start, bar1test, surface, pattern, modeset) inject a failure or a hang, `nvc_mock_lines=N` writes N trace lines during the display start, `nvc_mock_modes=1` offers 59.94, 120 and 144 Hz beside 60, `nvc_mock_nomode=HZ` refuses that one, `nvc_mock_hangmode=HZ` answers for that one only after `nvc_mock_hangs=S` (20), `nvc_mock_edid=MM` gives the monitor data of its own, MM millimetres wide. Off by default |
| `nvc_bar1mb=N` | with a BAR1 larger than 256 MB (resizable BAR), or one the CPU cannot reach whole: how much of BAR1 RM may use (default 256; `RMBar1ApertureSizeMB`, with static BAR1 off). 0: RM's own defaults, all of BAR1 and static BAR1 when it fits |
| `nvc_anykernel=1` | skip the kernel version check (built for Darwin 27.3) |
| `nvc_dbg=N` | NVIDIA resource manager log level (0 everything, 4 errors only; default 3, warnings) |
| `nvc_kmsdbg=1` | NVIDIA modesetting core info messages |
| `nvc_gsplog=1` | GSP firmware logs |
| `nvc_reg="Key=Value;..."` | NVIDIA registry options, as the Linux module's `NVreg_RegistryDwords` (e.g. `RmRcWatchdog=1` turns RM's watchdog on; it is off by default) |
| `nvc_gsponly=1` | start the GPU (GSP up, checked) but not the display; BAR1 goes back to physical mode after the checks, so the boot screen keeps working. GPU clients are refused in this state: RM needs BAR1 |
| `nvc_gsponly=2` | the same, but BAR1 stays with RM, so GPU clients (`tools/agpu-smoke.c`) can run without the display. Only where RM's mapping still reaches the boot screen (checked page by page; seen so on Blackwell, never on Turing); otherwise as `nvc_gsponly=1` |
| `nvc_gpuclient=0` | the GPU interface opens only for root and WindowServer, not for the console user's programs: `1`, the default: also for the console user's (Metal in apps) |
| `nvc_clientlog=1` | logs the GPU user client's calls as they start and end (the first 8 of each kind on a connection, later ones only if they fail), with the kernel stack each left unused |
| `nvc_worklog=S` | logs every S seconds, for each channel with news, its process and how many of its submissions the card has finished (the number the card writes itself): the sign that the card draws, and not the processor |
| `nvc_settle=MS` | a pause (at most 10 s) after the display is lit and before WindowServer's first open, to look for what else the accelerated path needs |
| `nvc_early=0` | one screen only (several are always offered at the start): offer the card to the accelerator only once the display is lit, not at the framebuffer's start (for comparison: WindowServer then draws on the processor) |
| `nvc_pipecopy=0` | the processor copies the frames to the screen. By default the card's copy engine brings the frames to the screen instead of the processor; after one failure the processor does it again. With a Metal layer that knows surface twins the frames never leave video memory: on a GB206 at 2560x1440, 59.95 Hz, scrolling went from 28 to 59 frames a second |
| `nvc_pipelog=1` | every 10 s while frames are shown: how many, how long the copy, the waits and the flips took. Off by default: on a PC with a serial log each line holds the display up |
| `nvc_crc=1` | for tests: the head's own checksums (compositor, raster generator, output) go to the log whenever they change, while macOS draws without Metal; the output's dithering is off, or every frame would have another one |
| `nvc_pipecopy_fail=N` | a test: the N-th copy by the card fails. Pictures the display shows from video memory are then older in their pages: the last one stays on the screen until the Metal layer has written the pages again |
| `nvc_pipeflip=0` | frames are copied into the picture that is shown. By default, with the card's copies, the card makes each picture in a second surface and the display switches to it at the vertical blank, so no half-drawn picture is shown. Takes the video memory of one more picture. A switch that is more than 100 ms late (a very busy PC), or refused, ends that for a quarter of a second, longer while it keeps happening (30 s at most); until the switch is reported, both surfaces get each picture, so the screen never stands still |
| `nvc_flip_late=N`, `nvc_flip_lost=N` | tests: every Nth switch is reported 300 ms late, or never |
| `nvc_bar1check=0` | start the display even when the BAR1 test after start fails |
| `nvc_sync=N` | how much the start waits for the record. Not given: for each stage and each error line (see below). 1: full logging, every new line from the end of `rm_init_adapter` to the end of the display start is on the drive before the code goes on. 2: the same for the whole start. 0: never for the drive's own cache. `nvc_pause`, and a start after a boot that died in one, go line by line by themselves. A disk that takes 5 s for one write, or a third of the time limit for all of them, is not waited for any longer |
| `nvc_timeout=S` | time limit for the whole start (default 100 s, 40 s after a start that ran into it): then BAR1 goes back to physical mode and the boot screen works again |
| `nvc_pause=MS` | wait before each numbered step of the display start (default 0, no wait; at most 5000). Steps count from the modesetting core's first VT-switch control, RM control `0x801e01`. A call seen twice before is not waited for again, and the waits end 35 s before the time limit could |
| `nvc_60hz=1` | light 1920x1080 at 60 Hz instead of the monitor's preferred mode: 148.5 MHz, which needs no HDMI 2.0 scrambling. If the monitor does not list it, the standard timing is used if the modesetting core accepts it, else the preferred mode (with an error line in the record) |
| `nvc_stop=N` | end the display start after step N. A value of 0x1000 or more is a class or control number instead: stop after the first RM call with it (`nvc_stop=0x801e01`). The modesetting core undoes what it did and the boot screen comes back |
| `nvc_pattern=S` | after the display is lit, a test picture for S seconds: colour bars, a grey ramp, a white edge and a moving square. Off by default |
| `nvc_gputest=1` | after the display is up: test a channel, a semaphore, copies and a compute program, each checked, with the result in `/private/var/db/nvclean.gpu` (see "The GPU test"). `2`: also when the last test's boot died in it. Off by default |
| `nvc_gputest=3` | the second test, for a card that passed the first: 3D clear, copies in blocks, a full ring, two channels, large copies with their speed, 100 repeats of the first test. `4`: also when the last test's boot died in it |
| `nvc_gputest_fault=1` | only with `nvc_gputest=3` or `4`: a last step in which the GPU reads where nothing is mapped. RM has to kill that channel, and a new one has to work |
| `nvc_gputest_delay=S` | how long after the display came up the test starts (default 40 s, at most 600) |
| `nvc_panicwait=S` | after a panic during the start, hold the restart for S seconds so that its text can be photographed (default 60) |
| `nvc_sleep=1` | host tests only, never tried on a card: lets the machine sleep when the processor draws the desktop (`nvc_accel=0`); the card is stopped before and started as at boot afterwards. Without it the card keeps the machine awake |
| `nvc_sleep=2` | simulated card only, never tried on a real one: lets the machine sleep with the card drawing the desktop, NVIDIA's own way; programs and their video memory stay (docs/DISPLAY-CHANGES.md, Sleep and wake) |
| `nvc_linger=S` | keep writing the record for S seconds after the start (default 120) |

## What it logs

Every line in the kernel log starts with `nvclean` and the seconds since the driver loaded. Each stage of the start
logs how long it took. Short progress lines go to the screen console too (seen with `-v`). From the GPU
start until the new mode is lit, or the boot screen is back, nothing is drawn: the screen stands still (at most
`nvc_timeout` seconds), and the record has the progress.

The kernel's log is one ring for the whole system, and other parts of it can push these lines out within minutes. So the driver keeps them
itself, for as long as the system runs, in the property `NVClean log` of the card's PCI device: the first 10 KB of the start for good, then
the newest 14 KB, and how many lines in between are gone. It is there when the driver refused the card or its start failed, and needs no root:

    ioreg -rw0 -d1 -k "NVClean log" | grep '"NVClean log"' | tr '|' '\n'

A reset loses it, and the files below are what is left then. The UUID of the card and the serial number of a monitor are written as `x` in all of them.

What survives a reset: `/private/var/db/nvclean.state`, 32 KiB of text. It holds:

- `build` (a hash of the sources), `result` (`running`, `ok`, `failed`, `skipped` or `gsp-only`), `attempts`, and the
  last `stage` reached;
- `boot_ms` (time since boot of the last write), `load_ms` (time since the driver loaded), `sync_writes` (count, ms);
- `pinned:` lines the trace cannot push out: every BAR (config registers and IOKit side by side), the host bridge
  windows, MCFG, the root port's windows, the boot screen, and after the start the card's registers, the MMU fault
  registers, the BAR1/BAR2 instance blocks and page-table walks read through BAR0's PRAMIN window, RM's mappings into
  BAR1/BAR3 read back, and the BAR1 test;
- `errors:` the first and last error lines from NVIDIA's resource manager and the OS layer;
- `trace:` the last OS-layer calls with their times, oldest first: PCI config accesses with values, delays, mappings,
  DMA allocations, firmware, work items, waits, interrupts, and every RM call of the modesetting core. A repeated
  call, or a loop of a few calls, is one line per call with `(xN, last at T)`. A numbered step of the display start has
  three lines: `#N ...` before the wait, `#N now` right before the call, and `#N ... -> status` when it came back.
- `last restart (0x...)` among the pinned lines: why the machine last restarted, from the AMD chipset's reset status
  register. A watchdog, a CPU shutdown or a hardware error shows here; a panic during the start that
  our handler saw to its end shows as `CF9=E, as our panic handler does`, any other panic or restart as another kind of software reset.

A second file, `/private/var/db/nvclean.history`, has one line for each boot with the driver, oldest first, the last
100 boots, at most 20 KB. It has the build, the date (UTC), the result, the time until the picture was lit, the mode, the
time spent waiting for the log, the last stage, and why the PC restarted before this boot. A line from a QEMU test:

```
0e0c324b516e 2026-12-20 17:49:17 ok       lit 15.748 s  1920x1080@60.000       log   120 ms | display up | before: no reason given
```

The line is written as `running` before the card is touched and rewritten at every stage. The next boot turns a `running`
it finds into `DIED`: that boot never finished, and its last stage is in the line.

While the card starts the record is rewritten every 250 ms, and the console shows a progress line every 2 s. How much more
is kept when the PC stops dead depends on `nvc_sync`:

| What happened | Default | `nvc_sync=1` |
|---|---|---|
| Hard reset or power loss | The stage is always right: it is on the drive before the stage begins, and so is each error line. From the end of `rm_init_adapter` on, a separate thread writes new lines as fast as the drive takes them, and nobody waits for it, so the lines of the last write or two can be missing | the last line is the last step |
| Hang with the rest of macOS alive | nothing is missing | nothing is missing |
| Panic | the last write or two can be missing from the file, but the panic screen shows the stage and the last twelve lines from memory | nothing is missing |

The start after a boot that died in one writes line by line by itself, so its last line is the last step; `nvc_sync=1` asks for that
from the first boot on.

The previous boot's record is copied to `/private/var/db/nvclean.prev.state` before the next start overwrites it. When
`result` still says `running` at the next boot, that boot stopped during the start. After two such boots in a row with the
same build the driver leaves the card alone for one boot (the boot screen stays, and the history says `skipped`). The boot
after that tries once more; if it stops too, the next one leaves the card alone again. `nvc_force=1` always starts the card. A
boot that stopped with another build counts once.

A full disk, or a record or history that is missing or damaged, never stops the start. Without space the files keep what they
had: that boot has no line, and an unfinished one is not counted. A damaged line is left out; a file that is too long is cut to
the last 100 boots.

A panic during the start draws its text on the boot screen (and on the new surface once there is one) and waits
`nvc_panicwait` seconds. So does a panic in the two minutes after the start, while the record is still open. Two yellow lines are on
top: the first says whether the card was still starting or for how long it had been done, the second what state its BAR1 was in.
Below them are the stage and the last lines of the trace. Its backtrace names this
driver's functions by offset (`net.summyt.anathema.nvclean + N`); `tools/whereis.py <NVClean binary> N` names them.

## The GPU test

`nvc_gputest=1` makes the driver do the first work on the GPU by itself (`src/nvos/gputest.c`), over the same code as the GPU user
client. No program, login or USB volume is needed. The result is 24 lines of text:

```
cat /private/var/db/nvclean.gpu
```

```
nvclean GPU test  build 0123456789ab  2026-12-21 18:00:00 UTC
RESULT PASS  9 of 9 steps
NVIDIA TU116 (10de:2188), 16384 MiB, compute 0xc5c0, copy 0xc5b5

 1 open the GPU       PASS      0 ms
 2 memory             PASS      0 ms
 3 channel            PASS      0 ms  token 0x10001, doorbell 0xbb0090
 4 semaphore          PASS      0 ms  value right, 10 us
 5 copy RAM-RAM       PASS      0 ms  16384 words right, 10 us
 6 copy RAM-VRAM-RAM  PASS      0 ms  16384 words right, 20 us
 7 compute inline     PASS      0 ms  32 words right, 10 us
 8 compute program    PASS      0 ms  1024 words right, 10 us
 9 clean up           PASS      0 ms  all given back
```

(This one is from the host model, `tools/gputestcheck.c`, not from a card.) Each step is on the drive as `RUNNING` before it starts.
The first step that fails ends the test; the display stays up, and the error notifier, Xid, GP_PUT, GP_GET, semaphore and first wrong
word are written below the steps. The GPU gets 5 s for each piece of work. A step that does not come back is given up after 15-45 s. What a failed test used
stays allocated until the restart. If the PC went down in the test, the next boot with `nvc_gputest=1` says `SKIPPED`, marks the step as `DIED`
and does not run it; `nvc_gputest=2` does.

**The second test** (`nvc_gputest=3`) writes the same file, by the same rules. This one is from the host model too, so its times and speeds mean nothing. On the GTX 1650
(build `0115a4f4c01d`, with the fault step) it passed 11 of 11: clear 889 us, ring full at 512, two channels 87 us, copies 2571/2570/2573 MB/s, 100 rounds +0 KiB, Xid 31 in 2146 us:

```
nvclean GPU test (nvc_gputest=3)  build 0123456789ab  2026-12-21 18:00:00 UTC
RESULT PASS  11 of 11 steps
NVIDIA TU116 (10de:2188), 16384 MiB, compute 0xc5c0, copy 0xc5b5, 3D 0xc597

 1 open the GPU       PASS      0 ms
 2 memory             PASS      0 ms
 3 channel            PASS      0 ms  token 0x10001, doorbell 0xbb0090
 4 3D clear           PASS      0 ms  32768 pixels right, 20 us
 5 copy in blocks     PASS      0 ms  8192 words right, in blocks, 10 us
 6 full ring          PASS      0 ms  3000 done, full at 511, 60 us
 7 two channels       PASS      0 ms  4 times back and forth, 50 us
 8 large copies       PASS      0 ms  MB/s: in 419430, VRAM 419430, out 419430
 9 clean up           PASS      0 ms  all given back
10 first test again   PASS      0 ms  100 times, 0 ms each, VRAM +0 KiB
11 fault              PASS      0 ms  Xid 31 in 1000 us, new channel works




not empty: new video memory 0, freed and taken again 0 of 4194304 words
```

- **Full ring:** the first submission waits for a word that only the CPU writes, so the ring really fills (1024 entries, two a submission) before the card may go on.
- **Two channels:** neither push can end unless the other channel runs too.
- **Large copies:** 64 MiB from system to video memory, 64 MiB inside video memory, 64 MiB back, every word compared. Speeds in 10^6 bytes a second, as the CPU
  sees them.
- **First test again:** all nine steps of the first test, from open to clean up. The file says every tenth round. `VRAM`: how much more video memory is in use
  in the last round than in the first; RM may keep some for itself.
- **Fault:** only with `nvc_gputest_fault=1`. Xid 31 in the record is what this step asks for.
- **The last line** is no step and cannot fail the test. It counts the words that are not zero in video memory never used by this test, and in memory it filled, gave back
  and took again. RM clears freed video memory by default on Turing. A second number that is not 0 means that it did not, and that one program could read what another
  one left.

## agpu-smoke on a card

`tools/nvk/build.sh` builds NVK, Mesa's Vulkan driver, for macOS on Linux, and `tools/nvk/run.sh` runs its first tests from a FAT32 stick
([docs/VULKAN-TU116.md](docs/VULKAN-TU116.md)). On the GTX 1650 all of them pass (22 December, build `0115a4f4c01d`): copies, semaphores, fills, sparse, images, a compute shader and a draw.
Metal for single programs on top of it: `tools/metal`, [docs/METAL-TU116.md](docs/METAL-TU116.md); on the GTX 1650 150 of 150 checks pass (23 December, one boot).

`tools/agpu-smoke.c` uses the GPU as a program does, through the user client. `tools/build_smoke.sh` builds it for macOS; `tools/run-smoke.sh` runs it from a FAT32 stick and
keeps the results there. Put both into the stick's top folder, the script with the name `t`. On the desktop, once the display is up:

    sudo sh /Volumes/NAME/t

| Part | Time | What it does |
|---|---|---|
| `basics` | up to 90 s | memory, copies, compute, 3D clear, tiled copies, full ring, two channels, a second program |
| `limits` | up to 60 s | shows the limits the driver worked out and compares them with the card's memory; then takes video memory, channels and connections up to their limits: one more must be refused, and work again once something is given back. System memory: 512 MiB are really taken, and a request above the limit must be refused |
| `speed` | 20 s | copies and clears for 1.5 s each, with the speed as it goes ([docs/COPY-SPEED.md](docs/COPY-SPEED.md)) |
| `race` | up to 60 s | frees things in one thread while others use them |
| `fault` | up to 60 s | only when asked for (`t fault`): a bad address, which must end the channel (Xid 31) and nothing else |

`t limits` runs one part alone. The output ends with `RESULT PASS` or `RESULT FAIL` and a line for each part, short enough for a photo. Everything is in `nvclean-MMDD-HHMMSS.txt` on the stick, each line
written out before the next step starts. A part that fails or takes too long stops the parts after it, and the driver's last messages are added to the file.
If the stick cannot be written, the results go to `/private/var/root`.

**On the GTX 1650** (build `0115a4f4c01d`, 22 December 2026, one boot): basics 46 of 46 steps, limits 44 of 44, speed 38 of 38. With `main` merged in (build `e8c5e9b21160`, the same day, one boot) the same, and `race` 40 of 40. `fault` was not run.

| Limit, 4096 MiB card and 32 GiB of RAM | A program | In total |
|---|---|---|
| System memory | 8167 MiB | 16335 MiB |
| Video memory | 2794 MiB | 3260 MiB; 836 MiB of the card are always left over |
| Channels | 16 | 64; 256 since `e8c5e9b21160` |
| Connections | 32 | 256 |

| Speed, MB/s | |
|---|---|
| RAM to video memory, from idle | 11316 on average; as it went 3055, 11858, 13380, 13380, 13380 |
| RAM to video memory, again at the end | 13374 |
| Video memory to RAM | 13171 |
| Inside video memory | 49368 |
| 3D clear | 71375 |

See [docs/DESIGN.md](docs/DESIGN.md) for how it is put together.
