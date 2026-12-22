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

**Status: one native boot to the desktop on a GTX 1650 at 1920x1080, 144 Hz (18 December 2026).** On
Blackwell only an RTX 5060 Ti in a VM has run it (19 December 2026): GSP starts, the GPU user client's smoke test passes, and in one
start the display was lit at 2560x1440, 60 Hz over DisplayPort with the driver's own test pattern, seen on the monitor. That is a
test pattern, not yet a desktop (docs/VFIO-TESTPLAN.md). See [HANDOFF.md](HANDOFF.md) for what is tested, what is not, and how to
continue.

**Provenance:** destinal's branches (this one, PR #334, and later) used facts-only notes from a separate team that had
read another driver. Each fact used now names its public source ([docs/SOURCES.md](docs/SOURCES.md)), and the design
choices the notes influenced are listed in [docs/NOTES-INFLUENCE.md](docs/NOTES-INFLUENCE.md). Details in HANDOFF.md.

| Family | Cards | Firmware | Status |
|---|---|---|---|
| Turing TU10x/TU11x | GTX 16, RTX 20 (device 10de:1e00-21ff) | `gsp_tu10x`, `ucodes_tu10x`, in the kext | one boot on a GTX 1650 |
| Blackwell GB20x | RTX 50, RTX PRO Blackwell (GB202-GB207, told by `PMC_BOOT_42`) | `gsp_ga10x`, `ucodes_ga10x`, from the Data volume | in a VM on an RTX 5060 Ti (GB206): GSP and the GPU user client work; the display showed the test pattern in one start, no desktop yet |
| Ampere GA10x, Ada | RTX 30, RTX 40 | as Blackwell | refused unless `nvc_untested=1`; never run |

## Before anyone else runs it

**No build with a GPU user client (`AnathemaGPU`, used by `tools/agpu-smoke.c`) older than interface 1.2 may reach another user: no
release, no build handed out.** The condition for 1.2, that `agpu-smoke` passes on a card, has been met once: build 326bdddb99c2, nine
starts on one RTX 5060 Ti in a VM. Turing's user client has never run on a Turing card: everything said about it here comes from the model.
That includes the mapping of memory in 4 KiB steps, which also changes the page size flags RM gets for Turing. Build 326bdddb99c2 does not
have it. The first try (8741e32a) failed on the RTX 5060 Ti on 2026-12-19: RM refused 4 KiB at 0x70001000. The second one (03d938fc, RM's
alignment forced) has run only on the model. Any pull request that contains the user client must quote
this section. Programs that can open it: root's and WindowServer's, unless a boot argument lets more in.

**Who can open it, and what they can do** (since 21 December 2026; builds up to f139e9364ada are open to every program of every user who is logged in, have no
limits, and have the faults listed below: **none of them may be handed out**). The interface is there once the display is up.

- **Root, WindowServer (user 88) and the console user's programs**, as AnathemaVirtGPU: every program of every user who is logged in at the machine
  (`kIOClientPrivilegeLocalUser`), with no question to the user. AnathemaMetal opens it inside each app, so Metal in apps needs it. `nvc_gpuclient=0`
  narrows it to root and WindowServer.
- **Limits**, for one program (all its connections together) and for all programs in total. Over one of them a call returns `kIOReturnNoResources` before RM or the card is asked:

  | | One program | All together |
  |---|---|---|
  | System memory: buffers' pages, and 4 KiB for each object | a quarter of the RAM | half of the RAM |
  | Video memory as RM hands it out: buffers and page tables | 3/4 of the card's | 7/8 of the card's |
  | Channels | 16 | 256 |
  | Connections | 32 | 256 |

  Boot arguments change them (0 = the default): `nvc_lim_sys`, `nvc_lim_vram` (MiB), `nvc_lim_chan`, `nvc_lim_conn` for one program, the same with `_all` for all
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
- Data another program left in video memory: RM clears it when it is freed. Seen on a GB206; on Turing `nvc_gputest=3` looks.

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

### A disk for the desktop on the card (experimental, `nvc_pipe=1`)

What the system drive needs besides macOS 27.3, for WindowServer to draw through Metal, Vulkan and this driver:

| What | Where, owner and mode |
|---|---|
| both firmware files of the card's generation (above) | `/private/var/db/nvclean/`, root:wheel, 644; the kernel reads them, and without them the card is not started |
| the Vulkan loader and NVK with its ICD file | `/Library/Anathema/Vulkan/`, root:wheel, readable by `_windowserver` |
| the Metal layer, `AnathemaMetal.bundle` | `/System/Library/Extensions/` |
| the CoreDisplay vendor patch | in the shared cache, which is signed again ad hoc and **no longer carries Apple's signature**: a relaxed check, only for test disks |

Boot arguments: `nvc_pipe=1 anametal=1 anaiop=1 kernel_stack_pages=8`; AnathemaAccel has to be in the kext collection.
The mock card needs no firmware files, so a run on the mock does not notice when they are missing.

## Boot arguments

| | |
|---|---|
| `nvc=0` | driver off: Apple's boot framebuffer driver keeps the card |
| `nvc_force=1` | start the card although the last boots did not finish starting it |
| `nvc_untested=1` | also take Ampere (RTX 30) and Ada (RTX 40) cards. They would run with Blackwell's firmware and Turing's registers, and have never been tried |
| `nvc_mock=1` | test hook for a mock NVIDIA PCI device (QEMU): none of NVIDIA's code runs; NVClean's own BAR1 test (`nvc_mock_bar1_at=OFFSET` adds an offset) and a display start at the boot mode on a surface at `nvc_mock_surface=OFFSET` (default: after the boot screen), with the real hand-over. `nvc_mock_fail=STAGE` / `nvc_mock_hang=STAGE` (start, bar1test, surface, pattern, modeset) inject a failure or a hang, `nvc_mock_lines=N` writes N trace lines during the display start. Off by default |
| `nvc_bar1mb=N` | with a BAR1 larger than 256 MB (resizable BAR), or one the CPU cannot reach whole: how much of BAR1 RM may use (default 256; `RMBar1ApertureSizeMB`, with static BAR1 off). 0: RM's own defaults, all of BAR1 and static BAR1 when it fits |
| `nvc_anykernel=1` | skip the kernel version check (built for Darwin 27.3) |
| `nvc_dbg=N` | NVIDIA resource manager log level (0 everything, 4 errors only; default 3, warnings) |
| `nvc_kmsdbg=1` | NVIDIA modesetting core info messages |
| `nvc_gsplog=1` | GSP firmware logs |
| `nvc_reg="Key=Value;..."` | NVIDIA registry options, as the Linux module's `NVreg_RegistryDwords` (e.g. `RmRcWatchdog=1` turns RM's watchdog on; it is off by default) |
| `nvc_gsponly=1` | start the GPU (GSP up, checked) but not the display; BAR1 goes back to physical mode after the checks, so the boot screen keeps working. GPU clients are refused in this state: RM needs BAR1 |
| `nvc_gsponly=2` | the same, but BAR1 stays with RM, so GPU clients (`tools/agpu-smoke.c`) can run without the display. Only where RM's mapping still reaches the boot screen (checked page by page; seen so on Blackwell, never on Turing); otherwise as `nvc_gsponly=1` |
| `nvc_gpuclient=0` | the GPU interface opens only for root and WindowServer, not for the console user's programs (the default lets them in: Metal in apps) |
| `nvc_clientlog=1` | logs the GPU user client's calls as they start and end (the first 8 of each kind on a connection, later ones only if they fail), with the kernel stack each left unused |
| `nvc_worklog=S` | logs every S seconds, for each channel with news, its process and how many of its submissions the card has finished (the number the card writes itself): the sign that the card draws, and not the processor |
| `nvc_settle=MS` | a pause (at most 10 s) after the display is lit and before WindowServer's first open, to look for what else the accelerated path needs |
| `nvc_early=0` | with `nvc_pipe=1`: offer the card to the accelerator only once the display is lit, not at the framebuffer's start (for comparison: WindowServer then draws on the processor) |
| `nvc_pipecopy=1` | with `nvc_pipe=1`: the card's copy engine brings the frames to the screen instead of the processor; after one failure the processor does it again. With a Metal layer that knows surface twins the frames never leave video memory: on a GB206 at 2560x1440, 59.95 Hz, scrolling went from 28 to 59 frames a second |
| `nvc_pipecopy_fail=N` | a test: the N-th copy by the card fails. Pictures the display shows from video memory are then older in their pages: the last one stays on the screen until the Metal layer has written the pages again |
| `nvc_pipeflip=1` | with `nvc_pipecopy=1`: the card makes each picture in a second surface and the display switches to it at the vertical blank, so no half-drawn picture is shown. Takes the video memory of one more picture |
| `nvc_bar1check=0` | start the display even when the BAR1 test after start fails |
| `nvc_sync=N` | what waits for the record: 0 nothing, 1 each stage and each error line (default; the other lines follow within 250 ms), 2 every line of the whole start. During the display start each write also has the drive flush its cache. With 2 a display start takes about 15 s longer. `nvc_pause`, and a start after a boot that died in one, go line by line by themselves |
| `nvc_timeout=S` | time limit for the whole start (default 100 s): then BAR1 goes back to physical mode and the boot screen works again |
| `nvc_pause=MS` | wait before each numbered step of the display start (default 0, no wait; at most 5000). Steps count from the modesetting core's first VT-switch control, RM control `0x801e01`. A call seen twice before is not waited for again, and the waits end 35 s before the time limit could |
| `nvc_60hz=1` | light 1920x1080 at 60 Hz instead of the monitor's preferred mode: 148.5 MHz, which needs no HDMI 2.0 scrambling. If the monitor does not list it, the standard timing is used if the modesetting core accepts it, else the preferred mode (with an error line in the record) |
| `nvc_stop=N` | end the display start after step N. A value of 0x1000 or more is a class or control number instead: stop after the first RM call with it (`nvc_stop=0x801e01`). The modesetting core undoes what it did and the boot screen comes back |
| `nvc_pattern=S` | after the display is lit, a test picture for S seconds: colour bars, a grey ramp, a white edge and a moving square. Off by default |
| `nvc_panicwait=S` | after a panic during the start, hold the restart for S seconds so that its text can be photographed (default 60) |
| `nvc_linger=S` | keep writing the record for S seconds after the start (default 120) |

## What it logs

Every line in the kernel log starts with `nvclean` and the seconds since the driver loaded. Each stage of the start
logs how long it took. Short progress lines go to the screen console too (seen with `-v`). From the GPU
start until the new mode is lit, or the boot screen is back, nothing is drawn: the screen stands still (at most
`nvc_timeout` seconds), and the record has the progress.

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
  our handler saw to its end shows as `software, CF9=E`, any other panic or restart as another kind of software reset.

While the card starts it is rewritten every 250 ms, and the console shows a progress line every 2 s. Each stage and
each error line is also written before the code goes on (during the display start down to the drive's own media), so after
a reset the stage is right and at most the last 250 ms of lines are missing. The next start then writes every line
before going on, and its last line is the last step. The previous boot's record is copied to
`/private/var/db/nvclean.prev.state` before the next start overwrites it. When `result` still says `running` at the
next boot, that boot stopped during the start. After two such boots in a row with the same build the driver does not
start the card any more (the boot screen stays) until `nvc_force=1` or the file is deleted; a boot that stopped with
an older build counts once.

A panic during the start draws its text on the boot screen (and on the new surface once there is one) and waits
`nvc_panicwait` seconds. Two yellow lines on top say what state the card's BAR1 was in. Its backtrace names this
driver's functions by offset (`net.summyt.anathema.nvclean + N`); `tools/whereis.py <NVClean binary> N` names them.

See [docs/DESIGN.md](docs/DESIGN.md) for how it is put together.
