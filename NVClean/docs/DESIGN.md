# Design

## Two halves that meet in one header

NVIDIA's code is built against NVIDIA's headers, the IOKit side against MacKernelSDK. The two header sets do not
mix, so they meet only in [`src/mk.h`](../src/mk.h): plain C, fixed-width integers, opaque handles.

- `src/nvos/`: the OS layer under NVIDIA's code, with NVIDIA's headers.
  - `os.c` has the `os_*` functions of `os-interface.h`.
  - `nv.c` has the `nv_*` functions of `nv.h`.
  - `registry.c` holds the `NVreg_*` options.
  - `firmware.c` unpacks and checks the GSP images.
  - `gpu.c` starts and stops the GPU.
  - `kms.c` has the `nvkms_*` functions under the modesetting core, plus the display bring-up through its kernel API
    (as NVIDIA's DRM driver does it).
  - `stubs.c` covers what a display-only driver never reaches.
- `src/kext/`: the IOKit side, with MacKernelSDK.
  - `mk.cpp` implements `mk.h` on IOKit and Mach.
  - `persist.cpp` keeps the record that survives a reset.
  - `gpu.cpp` is `NVCleanGPU`.
  - `fb.cpp` is `NVCleanFB`.
- `build/*.mk` build NVIDIA's resource manager and modesetting core as LLVM bitcode for an x86_64 Mach-O target. Each
  is internalized to the symbols the OS layer calls and lowered to one Mach-O object, so none of NVIDIA's internal
  symbols reach the kernel's namespace.

## Threads and locks

No NVIDIA code runs in a primary interrupt.

- **Interrupts:** the interrupt (MSI where the device has it) is an `IOInterruptEventSource` on its own work loop.
  The resource manager's top and bottom halves run on that thread.
- **Spinlocks:** the resource manager's "spinlocks" are sleeping mutexes and never turn preemption off. Its long
  polls of the GSP firmware can therefore be preempted, which matters with one CPU.
- **Delays:** they sleep when the caller can block (`IOSleep` from 2 ms, `IODelay` below that, which also blocks
  when preemptible).
- **Work queues and timers:** each is a kernel thread or a thread call.
- **Modesetting core:** it is single-threaded, as on Linux. One lock guards every entry into it: ioctls, timers and
  event delivery.

## Start-up and hand-over

1. **Probe** (`NVCleanFB::probe`). The card is left to Apple's boot framebuffer driver unless all of these hold:
   - `nvc` is not 0;
   - the kernel is Darwin 27.3;
   - the running kernel's IOService, IOFramebuffer and IOPCIDevice have the sizes the driver was built with;
   - the card is a Turing NVIDIA card;
   - its three BARs are assigned and lie inside the host bridge's `_CRS` memory windows (a line on the console says
     which one does not);
   - the boot screen is in its BAR1.
2. **Start.** The framebuffer starts at once on the boot screen (one mode: the firmware's), and `NVCleanGPU` begins
   its thread. IOKit's start path never waits.
3. **The thread** waits (up to 30 s) for the Data volume to take writes, for the record that survives a reset. It
   then starts the resource manager and the GSP firmware. From just before `rm_init_adapter` until the new surface is
   lit and the console points at it (step 6), or BAR1 is back in physical mode, nothing draws through BAR1: RM and GSP switch BAR1 to virtual mode there, and NVIDIA's code warns that
   requests during a bind can deadlock or translate wrongly (`kbusBar1InstBlkBind_TU102`). `mk_screen_hold` stops the
   kernel's console (`kPEDisableScreen`), and an `IOFramebuffer::open` (WindowServer) waits in `enableController`. RM's own `os_disable_console_access`/`os_enable_console_access` pair nests inside it.
4. **Check.** Read-only: the card's config registers, the BAR1/BAR2 binding registers and RM's mappings into
   BAR1/BAR3 go to the record. Then a test through the same path every RM client uses: allocate video memory with the
   RM API, map it for the kernel (through BAR1), write four words, read them back. If they do not read back, the
   display is not started. (On the test PC the RM watchdog's own write to its channel's USERD through BAR1 read back
   wrong, `kernel_watchdog.c:1716`, and the PC was reset while the modesetting core started.) The BAR1 and BAR2
   instance blocks and the page-table walk for each BAR1 mapping are read through BAR0's PRAMIN window, independent
   of BAR1 and BAR2. With GSP, GSP-RM owns BAR1's instance block and root directory (`bar1PdeBase`); kernel RM
   builds the lower levels and copies its root entries into GSP's root (`kbusPatchBar1Pdb_GSPCLIENT`). All of
   them are in video memory. `nvc_gsponly=1` stops here and puts BAR1 back in physical mode, so the boot screen
   shows again (RM's own BAR1 mappings stop translating; its watchdog is off by default for that reason). If the test failed in
   this mode, BAR1's instance block is bound again, as NVIDIA's BAR1 fault handler does, and the test repeated once.
   RM maps the console (BAR1 offset 0) to video memory 0x10000, not 0: on Turing it reserves the first 64K
   (`bReserveZeroFbAddressAsRegion`) and the console region comes after it.
5. **Display.** The modesetting core reads the EDID, picks the monitor's preferred mode and allocates a surface in
   video memory.
   - A test pattern must read back through the CPU mapping before the surface is used.
   - The request to the modesetting core's kernel API is filled in as nvidia-drm fills it in. Zeroed is not always the
     default: `compressible` must point somewhere (it is written without a check: the panic of build 1e9300e79a5d),
     `olutFpNormScale` 0 is a scale of zero for the output LUT, and `colorFormat` 0 insists on RGB.
   - The surface starts black. (BAR1 offset 0 no longer reads what the boot screen shows, so it is not copied.)
   - Every step, every modesetting ioctl and every RM call is written to the record before it is made, and its status
     when it returns. From RM control 0x801e01 on they are numbered, with a wait (`nvc_pause`, off by default) before each.
     `nvc_stop` ends the start after one of them: the next RM call that would go forward is refused, and from the
     modesetting core's first free on everything is allowed again, so it undoes its work by its own error path.
6. **Switch.** The framebuffer moves to the native mode and its surface. Then the kernel console moves as IOFramebuffer
   moves it (a `kPEReleaseScreen` without geometry first, which frees the old text buffers: with a wider screen xnu
   would otherwise write past the old tab-stop buffer; then `kPEReleaseScreen` and `kPEEnableScreen` with the surface's kernel address and geometry, then
   `kPEAcquireScreen` if nobody is opening the framebuffer), and only then does a waiting open go on. This takes no
   work-loop gate: the waiting open holds it. If the framebuffer was open already, IOFramebuffer's connection-change
   handler is called instead and moves the console.

Every way out releases drawing: the switch, each failure (BAR1 physical first, then the release), and a time limit
(`nvc_timeout`, 100 s) on a timer that needs neither the start's thread nor any NVIDIA lock. A start that comes back
after the limit undoes itself. After a failed display start the GPU and GSP stay up, as with `nvc_gsponly=1`. The
modesetting core may then have restored the console at video memory 0x10000: the text is shown 16 lines higher.

If anything fails, the framebuffer stays on the boot screen. The boot screen is drawn through BAR1, which the GOP
leaves in physical mode. The resource manager switches BAR1 to virtual mode early in `rm_init_adapter`, and a start
that fails after that can leave macOS writing into a window that no longer reaches the scanout: the screen freezes
although the machine runs on. So after a failed `rm_init_adapter` the driver reads both BAR1 binding registers
(`0xB80F40`, `0x1704`) and puts them back to physical mode, VRAM target, as the resource manager's own teardown does. After a failure the visible screen is cleared to black, since the failed start
leaves its own data in that VRAM.

BAR addresses come from the card's config registers, upper halves included. Each BAR must lie inside a host bridge
`_CRS` window and clear of every ACPI MCFG range (memory-mapped PCI configuration space). On the test PC MCFG is
0xf0000000-0xf7ffffff, inside the 32-bit `_CRS` window. The firmware places BAR1/BAR3 at 0x7fe0000000/0x7ff0000000,
but macOS's PCI layer, with this boot line, reassigns them to 0xe0000000/0xf0000000: BAR3 inside MCFG, where every
access goes to other devices' configuration registers. The BARs are moved there by IOPCIFamily during
`[ PCI configuration begin ]`, before the driver loads, when the platform kext hands it PCI windows that still contain
the board's own ranges (Anathema #165 removes them). The driver never moves a BAR: two attempts on the test PC
(both BARs above 4 GB with decoding off; BAR3 alone with the console live on BAR1) hung the machine or reset it. If a
BAR sits outside every window or on MCFG, the GPU is not started; the framebuffer on the boot screen still is, and the
record says why. The record lists every BAR (config registers and IOKit side by side), every `_CRS` window and the MCFG
ranges.

Physical page 0: the resource manager's x86 emulator maps 0x0-0x5ff (real-mode vectors) because the card is the
primary VGA device. This UEFI machine has no legacy BIOS behind those vectors and macOS cannot map page 0, so the
emulator gets a private zero-filled page, and a VBIOS call fails cleanly instead of running garbage.

## Card families

NVIDIA's resource manager drives Turing to Blackwell with one code base and picks the chip's code at run time, so the
OS layer has almost nothing per family. What it has (`src/nvos/family.c`, `regs.h`):

- **Which card.** Turing by device ID (0x1E00-0x21FF), exactly as before. Any other card in 0x2200-0x2FFF by
  `NV_PMC_BOOT_42` (BAR0 0xA00), read in `nvc_check_device` once BAR0 passed the window checks: architecture 0x1B with
  implementation 2-7 is Blackwell GB20x; Ampere GA107 (0x177) has run; other Ampere (0x17, not GA100) and Ada (0x19) only with `nvc_untested=1`.
- **Which firmware.** RM derives its chip family from the same register (`nv_firmware_get_chip_family`) and asks
  `nv_get_firmware` for it: TU10X/TU11X get `gsp_tu10x` + `ucodes_tu10x`; GB20X (and GA10X, AD10X) get `gsp_ga10x` +
  `ucodes_ga10x`. The family must match the one the card was taken as. Blackwell's images do not fit in the kext
  collection and are read from `/private/var/db/nvclean/` before `rm_init_adapter` (on the start-up thread, never
  inside RM's call, which holds RM's locks deep in a 16 KiB stack).
- **How GSP boots** is RM's business, but differs: Turing, Ampere and Ada go through booter and FWSEC
  (`kgspBootstrap_TU102`); Ada has booter programs of its own and first runs a memory scrubber on SEC2 if the VBIOS
  has not done it (`kgspExecuteScrubberIfNeeded_AD102`). They are arrays in RM's source, so in the kext, not files; Blackwell through the FSP chain of trust (`kgspBootstrap_GH100`: RM waits for FSP's own
  secure boot, sends it the boot commands, FSP starts GSP-FMC, which is compiled into RM, and that starts GSP-RM).
- **Display.** nvkms takes NVCA7D (display 5.x, `nvEvoCA`) on GB20x and C57D (`nvEvoC5`) on Turing. The build embeds
  every shader set, `gb20x` included.
- **The registers the driver touches itself**, to put BAR1 back in physical mode (failure, time limit, panic) and to
  read video memory through PRAMIN for the record:

| | Turing (and Ampere, Ada) | Blackwell GB20x |
|---|---|---|
| BAR1 bind | VF 0xB80F40 (mode 31, target 29:28) and PBUS 0x1704 | VF 0xB80F60 LOW (mode 9, target 11:10, status 1:0) + 0xB80F64 HIGH; a write to HIGH starts the bind |
| physical mode | write 0 to both | LOW with mode and target cleared, then HIGH rewritten (`kbusTeardownMailbox_GH100`, `kbusBar1InstBlkBind_GH100`) |
| BAR2 bind | 0xB80F48, 0x1714 | 0xB80F70 / 0xB80F74 |
| bind status | 0xB80F50 | bits 1:0 of LOW |
| PRAMIN window | 0x1700 (base 23:0, target 25:24) | 0x10FD40, XAL (base 22:0, video memory only) |
| page tables | format 2 | format 3 (six levels, addresses 51:12) |

  PRAMIN at 0x700000, the MMU fault registers at 0xB83080-0xB83094 and the instance block's page directory word are
  the same on both.

## Large BAR1

Cards with 16-24 GB and resizable BAR come with a BAR1 of 16 GB or more. RM then spreads its BAR1 mappings over the
whole window, and when BAR1 can hold all of video memory once plus its own needs it maps all of it statically, from a
512 MB aligned offset with 2 MB pages (`kbusIsStaticBar1Supported_TU102`, `RMForceStaticBar1` auto). On a B550 board
with an RTX 30 card, CPU writes far into a large BAR1 were lost; where exactly was never found. A write far into BAR1
can be lost at the host bridge (outside `_CRS`, or above the CPU's address width), at the root port (its prefetchable
window ends before BAR1 does), in the GPU's BAR1 page tables (nothing mapped there) or look lost because the static
mapping moved it.

What the driver does, without moving or resizing a BAR (resizing means decode off, a new base and a wider bridge
window, and moving BARs hung or reset the test PC twice):

1. `gpu.cpp` works out how much of BAR1 the CPU can reach: the part inside the root port's window (memory window
   0x20, prefetchable 0x24/0x28/0x2C), below the CPU's physical address width (CPUID 0x80000008) and below 2^44, which
   XNU's 32-bit page numbers can describe. The `_CRS` and MCFG checks stay as they were.
2. With a BAR1 larger than 256 MB, or one not reachable whole, RM is told to use only its first 256 MB
   (`RMBar1ApertureSizeMB`, which `kbusDetermineBar1ApertureLength` honours to shrink BAR1) and no static mapping
   (`RMForceStaticBar1=0`). These are per-GPU registry keys, which `RmPackageRegistry` also sends to GSP-RM. That is
   the BAR1 every card without resizable BAR runs with, the GTX 1650 included, so all mappings, the console and the
   surface sit where the working boot had them. `nvc_bar1mb` picks another size, 0 RM's defaults.
3. The BAR1 test after the start and the surface's test writes stay, and with them the page-table walk through PRAMIN
   (format 3 on Blackwell), which tells "nothing mapped" from "the write never reached the card".

The cost is speed for a later accelerator: static BAR1 makes mapping video memory much cheaper. Once a card with a
large BAR1 has booted with the window, `nvc_bar1mb=0` is the test for whether static BAR1 works on that PC.

## Dynamic power

`rm_init_dynamic_power_management` must run after `rm_init_private_state`, as in NVIDIA's Linux probe, although this
driver never powers the card down. It creates the dynamic-power mutex. With `console_device` set, the modesetting
core's first VT-switch control (0x801e01) takes that mutex (`RmUpdateGc6ConsoleRefCount`) with no check that it
exists; without the call that is a page fault at address 0. That is what restarted the test PC with build
153da21ac163, and QEMU shows the same fault with the same compiled NVIDIA code.

## Panics

With this boot line a panic restarts the machine after a few seconds, and during the start nothing is drawn, so it
looks like a hardware reset. `panic.cpp` is called by the kernel during a panic (`IOPlatformPanicAction`): it puts BAR1
back in physical mode through registers mapped beforehand, draws the kernel's panic log itself, and holds the restart.

Switching the kernel's console back on (`kPEEnableScreen`) is not enough. IOFramebuffer gives the console up
(`kPEReleaseScreen`) before it calls our `enableController`, where WindowServer's open waits for the start; after that
`kPEEnableScreen` does nothing. Acquiring the console again allocates memory and takes locks that a stopped CPU may hold.
So the text is drawn with the kernel's font into a mapping of the boot screen made before the start, and also into the new
surface while that is mapped, because from the mode set on the monitor shows that one. The second line on the screen has
BAR1's mode registers before and after, and whether a write to the boot screen's first pixel was found in video memory
through PRAMIN.

The kernel calls panic actions in order of priority, and Apple's AHCI driver has one that can hang (seen in QEMU), so ours
is first. A second one, last in the order, restarts the machine with CF9=E after the disk drivers are done. The chipset's reset status keeps that kind apart from the CF9=6 of every
other software restart, so the next boot's record tells that the panic handler ran to its end. It is one bit: no place was
found that would safely keep an address as well.

The kernel names backtrace entries from each kext's symbol table, which is not where the kext's
header says in an Anathema collection: the lookup faults and the backtrace ends there. `tools/kc_nosyms.py`, run on the
finished collection, sets this kext's symbol count to 0, and the kernel prints offsets instead.

## Later: a second client

`NVCleanGPU` is published (`registerService`) once the GPU is up, apart from the display. The display goes through
the modesetting core, which is one client of the resource manager. A user-space interface for a Vulkan driver (Mesa's
NVK) would be another: an `IOUserClient` on `NVCleanGPU`, giving memory allocation and mapping, channels, submission
and waits on top of the resource manager's objects (`nvc_rmapi_op`).

## Logging and what survives a reset

- Each stage is logged with how long it took, and the timestamps count from when the driver loaded.
- NVRAM has no storage behind it under Anathema, and the board keeps nothing in RAM across a reset. The driver
  therefore keeps `/private/var/db/nvclean.state` (see the README), rewritten with a synchronous write at each stage.
  `NVCleanStage` on the `NVCleanFB` registry entry shows the same thing live.
- The record also carries a trace of the OS-layer calls (`mk_trace`): a ring of 320 lines under a spin lock that
  only copies text, where a line with the same format as the previous one replaces it and counts a repeat, and a line
  identical to one of the last four only counts there, so a polling loop of a few calls stays a few lines. (RM's PBI
  mailbox poll after start, config 0xb8 with a 1 ms delay up to 100 times and then the mutex at 0xc4, filled the
  ring on the test PC.) Error lines are also kept apart (the first 12 and the last 12), so the polling cannot push the
  first error out, and the BARs, windows and MCFG are pinned in a section of their own. A flusher thread writes the
  record every 250 ms while the card starts and puts a progress line on the console every 2 s.
- A writer thread does all the writing the start waits for: the file system needs 4 KiB of stack, and NVIDIA's calls nest
  deeply on a 16 KiB one. `IO_SYNC` writes go to the drive but do not empty its cache, so the ones that matter end with
  `F_FULLFSYNC`.
- The start waits for each new stage and each error line to be on the drive, and for nothing else. From the end of `rm_init_adapter` to the end of
  the display start the writer also follows the trace: whenever there is a new line it writes the record and has the drive empty
  its cache, rests 2 ms, and looks again. The thread that traces does not wait, take the writer's lock or wake it.
- With `nvc_sync=1` every new trace line in that window is on the drive before the thread that made it goes on. This was the
  default up to `adcb408f3ee3`, when the driver kept dying in places nobody knew. It cost 9 of 15.7 s on the test PC, and on
  an RTX 5060 Ti 15.0 of the 15.9 s of the display start (964 flushes). `nvc_pause`, and a start after a boot that died in one,
  still go line by line.
- Every RM call of the modesetting core is traced before it is made. Waiting has limits (5 s for one write, a third of the
  start's time limit for all, 15 s for the flushes of the trace): past them the flusher writes alone, so a slow disk cannot use
  up the time limit. A write is skipped where the thread could not block (interrupts off, interrupt context).
- The panic screen shows the stage and the last lines straight from memory, so what a panic can lose in the file can still be
  photographed.
- The record and the history are held with a use count and checked (`vnode_getwithvid`) at each access, so they do not stand in
  the way of unmounting the volume.
- Interrupts are delivered on a work-loop thread. Past 2000 unclaimed interrupts in a second (a level-triggered line
  the resource manager cannot clear yet), the source is switched off and the resource manager goes on by polling.
- No wait in the OS layer spins with interrupts off. The resource manager's spinlocks are sleeping mutexes, and
  delays of 2 ms or more sleep. Shorter ones use `IODelay`, which blocks rather than spins past about 10 µs when the
  thread may be preempted.

## Who may draw, and when

One lock (`screenLock` in mk.cpp) orders the three parties: the text console, the GPU start, and whoever opens the
framebuffer (the window server).

| The card finishes | What happens |
|---|---|
| before the open | The console gets the new screen; the open takes it away as usual |
| between IOFramebuffer's console release and our `enableController` | The console took the new screen again. The open sees that and releases it once more, or text would be written over the desktop |
| while the open waits | The console is not given the new screen; the open goes on with the new mode |
| never (a hang) | The time limit puts BAR1 back and ends the wait; the open goes on with the boot screen |

The start is announced before `IOFramebuffer::start` publishes the framebuffer, so no open can come too early to wait. If an
open gives up waiting before the start has stopped drawing, the start finds the framebuffer open and leaves the card alone.

## Ending a failed start

The order is Linux's: stop RM's one-second timer, `rm_disable_adapter`, then no more interrupts (one being handled is waited
for) and no more work items, then `rm_shutdown_adapter`, then free the device. Without it a late interrupt or timer could use
the device after it was freed.

## Stack

Kernel threads have 16 KiB. The record says how much was never used on each kind of thread: GPU init, the display start, its
undoing, interrupts, work items, timers. Interrupt handlers of the kernel itself run on a stack of their own.

- The display start is the deepest: 5944 bytes were left on the test PC.
- One path could need more than that: NVIDIA's code finding the card gone from the bus in the middle of a deep display call,
  and then telling every channel. Added up from the compiled frames it takes about 7.3 KB. It has never been seen. The sum is a
  worst case that goes through freeing video memory and vGPU bookkeeping, which this call probably cannot reach (not proven).
  There is no option to leave the step out, and patching NVIDIA's error handling for it would be the greater risk.
- Below 4 KB nothing is sent to the kernel's log, which alone needs about 3 KB. The record still gets the line.
- xnu has a boot argument for larger stacks, `kernel_stack_pages=8` (32 KiB for every kernel thread). In QEMU it booted to the
  login screen and left 27088 bytes of the display start's stack unused instead of about 10800. Not tried on the PC.

## A panic that does not restart

After a panic macOS writes a stackshot to the disk by polling, before it lets our handler draw the whole text and restart. In
QEMU that write often never comes back: only our own lines show, and the machine stays there. `debug=0x20014e` instead of
`debug=0x14e` (xnu's `DB_DISABLE_STACKSHOT_TO_DISK`) leaves the write out. The price is that no panic report is saved to disk.

Where it hangs (four stuck machines, stopped and looked at): the panicking CPU is in Apple's SATA driver (`AppleAHCIPort`, called
by `IOAHCIBlockStorage`), under xnu's `IOPolledFilePollersClose`, after a seek past the end of the 1 MB dump file has failed.
The driver cannot get it out of there:

- xnu tells nobody between our first call (the panic begins) and the end of the write.
- Interrupts are off and the other CPUs are stopped, so nothing of ours can run and watch the time.
- Waiting 1.5 s at the first call, so that disk commands in flight can finish, did not help: 4 of 8 runs got stuck with it and
  6 of 8 without it, which can be chance.
- Restarting at the first call, or switching the write off, would lose macOS's report.
- A hardware watchdog could do it, but the chipset's is not described in the sources this driver may use, and QEMU cannot test it.

So it is left alone, and everything we know is on the screen before the write begins. Whether a real PC gets stuck too is open:
the test PC has macOS on a SATA disk, so the same Apple driver runs there, but the panics seen on it so far restarted by themselves.
