# A macOS 27 display driver for NVIDIA GPUs: what it has to do

This is the only input for writing a new driver. It says **what** the driver must achieve on this
hardware and this macOS, not how an existing driver does it. Someone who has read another
macOS NVIDIA driver (NullMoth's, PolyForm Noncommercial) wrote it and has left out its code, its names
and its structure on purpose. Do not look at that driver, its repository or its releases, and do not
ask for details of it. Design the driver yourself from this description and from public sources.

## 1. Goal

A display-only kernel driver for macOS 27.3 on an x86_64 PC with an NVIDIA GPU, published under the
MIT license, that:

1. takes the NVIDIA card,
2. starts it with NVIDIA's own GPU firmware,
3. lights the monitor at its native mode (1920x1080 here),
4. gives macOS a framebuffer, so WindowServer draws the login window and desktop into it, in software,
5. leaves the machine usable: USB input, disks and the network keep working while the card starts.

Out of scope for the first version: 3D acceleration (Metal), video decoding, sleep and wake, several
monitors, hot-plug, laptops with two GPUs, and anything newer than Turing. Do not prevent them, but
don't build them yet.

## 2. Licences and what may be used

- **NVIDIA open GPU kernel modules** (github.com/NVIDIA/open-gpu-kernel-modules, tag `620.70.06`):
  MIT, with GPL alternatives only where its files say so. Use it directly. It holds the resource manager
  (`src/nvidia`), the modesetting core (`src/nvidia-modeset`) and the OS interface each operating
  system must provide. `kernel-open/` is NVIDIA's own Linux glue, readable as a public example of
  what that OS layer has to do.
- **Apple's open source**, for example github.com/apple-oss-distributions/IOGraphics (the IOFramebuffer
  interface) and xnu. Apple's binaries and the macOS SDK are not ours to ship.
- **acidanthera MacKernelSDK** (kernel headers), the commit the Anathema repo already pins.
- **The Linux nouveau driver and freedesktop documentation** may be read for hardware behaviour.
- **NVIDIA's GPU firmware** comes from NVIDIA's Linux driver package, under NVIDIA's own licence. The
  driver loads it; it is never committed to a repository.
- **Not allowed:** NullMoth's code, binaries, issue tracker, commit messages and documentation.

## 3. The machine and the system

- **PC:** AMD Ryzen 5 5500 (6 cores, 12 threads), BIOSTAR A520MHP, 32 GB RAM. "Above 4G Decoding"
  is on in the BIOS. Windows 11 is on another disk.
- **GPU:** GeForce GTX 1650, PCI id `10de:2188` (TU116, Turing), on the first x16 slot. The firmware
  places its memory window BAR1 at physical `0x7fe0000000`, above 4 GB. One monitor is connected,
  with a native mode of 1920x1080 at 60 Hz.
- **Boot screen:** the UEFI firmware (GOP) offers 1920x1080 and smaller modes. Anathema's loader uses
  1024x768. That boot framebuffer lies at the start of BAR1 (`0x7fe0000000`).
- **macOS:** 27.3 build 26C5056a, Darwin kernel 27.3.0 (`xnu-13432.61.2`), x86_64. It runs under
  Anathema (github.com/summythq/anathema, MIT): its own UEFI loader (`crates/anathema-xboot`), Apple's
  real 27.3 kernel and kexts, and its own ACPI platform driver instead of Apple's. Normal boots use all
  12 threads.
- **Without a driver**, macOS draws into the boot framebuffer through Apple's boot framebuffer driver.
  That works, but it is stuck at 1024x768 and is not sharp on this monitor.

## 4. How a kext gets into this system

macOS here does not load kexts from disk at run time. Every kext is linked ahead of time into one
kext collection (`xkc.bin`), which the loader puts in memory.

- The collection is built by `anathema-core` (`crates/anathema-core/src/kc.rs`, the kernel step) with
  the linker in `crates/anathema-kc`. A prebuilt kext in the assets folder is linked in with its bundle id
  as a root (see `OPTIONAL_KEXTS` there).
- The loader puts the collection at physical `0x2000000`. It must end below its log area at
  `0x6000000`, so the collection may be at most about 64 MB. With 29 MB of firmware inside, a test
  collection was 56 MB.
- **One-boot tests:** if the stick's EFI partition has `\anathema\xkc-try.bin` (a collection) and
  `\anathema\xargs-try.txt` (boot arguments), the loader uses them for exactly one boot and renames
  them. The next boot is the working setup again. Ask the person at the PC before every real boot:
  they restart it, watch it, and photograph the screen.
- **Building kexts on Linux** (Debian here; no Mac needed): `tools/m27/kext/portable` turns Apple-style
  `clang -arch x86_64 ... -Xlinker -kext` commands into LLVM clang plus `anathema-kextld`.
  `tools/m27/kext/thirdparty-net/build.sh` is a worked example with MacKernelSDK and its own
  `kmod_glue.c` (a kext's start, stop and identity, so no Apple library is linked).
- **Checks before booting:** link the collection and check that it reports no unresolved symbols.
  Every class you subclass must have the instance size the 27.3 kexts use; check it against the
  binaries in the 27.3 Kernel Debug Kit (KDK). Measured from those binaries: `IOFramebuffer` 0x1d0 bytes,
  `IOPCIDevice` 0xb8, `IOService` 0x88, `IOUserClient` 0xd8. Then boot the collection in QEMU before
  the PC. QEMU has no NVIDIA card, so it only proves that the driver doesn't break booting.
- **Toolchain facts found while building kernel code this way:**
  - MacKernelSDK has no `i386/trap.h`, so a forced include of it must be conditional.
  - `kIORangeSupportsVRR` (0x10) is newer than MacKernelSDK's IOGraphicsTypes.h. Take that header
    from Apple's IOGraphics-600 source if you need it.
  - NVIDIA's makefiles probe the compiler and may add `-mfunction-return=thunk-extern`. macOS has
    no `__x86_return_thunk`, so leave that flag out.
  - Compile the C++ in `nvidia-modeset` (its DisplayPort library) as C++.
  - Keep build paths, user names and host names out of the binaries.

## 5. What has to happen, in order

### 5.1 Take the device

Match the NVIDIA display-class PCI device (vendor `0x10de`, class `0x03`). Before taking it, check
that the running kernel is one the driver was built and tested for. Apple's boot framebuffer driver
also attaches to this device and draws into the same memory. Two framebuffers on the same memory
were seen to overwrite each other, so decide which one owns the screen and when it changes hands.
If the new driver fails, the boot framebuffer must still give a working screen. A driver that holds the
device and then fails leaves the screen black.

### 5.2 Memory windows

BAR0 holds the registers, BAR1 a window onto video memory, and BAR3 the instance memory. The resource
manager needs all of them mapped. On this board the firmware already places BAR1 above 4 GB, and the
boot framebuffer is at its start.

Earlier finding on this PC: with "Above 4G Decoding" off, the windows were moved to addresses the
board did not route, and the PC reset itself the first time the GPU firmware touched them. Check that
the windows are in a range the host bridge really decodes (its ACPI `_CRS`) before using them, and
say clearly in the log when they are not.

### 5.3 The OS layer under NVIDIA's resource manager

NVIDIA's code calls a set of OS functions that each operating system must provide: memory
allocation, mapping physical memory and PCI windows, locks and spinlocks, delays, timers, threads and
work queues, PCI configuration access, interrupts (MSI), registry or settings values, logging, and
firmware loading. The headers in `src/nvidia/arch/nvalloc/unix/include` (`os-interface.h`, `nv.h`)
declare them, and NVIDIA's `kernel-open/nvidia` shows one implementation (Linux). Write the macOS one
from those, using IOKit and Mach/BSD kernel interfaces.

Points that matter on macOS:

- **Waiting while holding a lock:** the resource manager polls the GPU firmware for long stretches,
  sometimes with a spinlock held and interrupts off. With only one CPU, an earlier boot on this PC starved
  USB and timers and stopped responding. Make delays sleep where the caller allows it, and test
  with one CPU and with 12.
- **Which thread:** IOKit's start path must not block for many seconds. Run the long GPU start-up on its own
  thread, and let the rest of the boot carry on.
- **Firmware:** the resource manager asks for images by type and chip family (see
  `src/nvidia/arch/nvalloc/unix/include/nv-firmware.h`). For TU116 that includes the GSP image
  `gsp_tu10x.bin`. Version 620.70.06 is in `NVIDIA-Linux-x86_64-620.70.06.run` (SHA-256
  `29118e3abd08c07559bcca3d9c76238d039490af0362a2e5bcfcbe7204afd4b1`), a self-extracting archive. From
  line 1019 it is a zstd-compressed tar with `firmware/gsp_tu10x.bin` (SHA-256
  `92af243e48c22325568ce24ef2edf5fa257b9bacc10a18fd38342cddeaf83fd8`) and
  `firmware/ucodes_tu10x.bin` (SHA-256 `db482009e834e26e901bfdf1f3428d1ab54b59b645ea9b987d0f6f14f4567a4f`).
  The image must match the exact release of the open modules you build. Two macOS facts constrain
  where it can come from:
  - a kext in the boot collection starts before the Data volume is mounted, so anything under
    `/Library` (firmlinked to the Data volume) can't be read yet;
  - writing to the macOS disk from Windows is not available here.

  Building the firmware into the kext worked for a local test. For anything shared, the firmware must
  not be committed, so the build has to fetch it from NVIDIA and check it against the SHA-256 values
  above.
- **Firmware checks:** verify the image's size and hash before handing it to the GPU, and refuse a
  wrong one with a clear log line.

### 5.4 Start the GPU and the display

Initialise the resource manager, start the GSP firmware, then bring up the modesetting core and read
the monitor's EDID. Then set its native mode and point a head at a surface in video memory. Log each
stage with how long it took.

On the older system this PC ran, about half the boots froze or reset during the move from the boot
screen to the driver's display. The cause was never found. It happened both with and without
acceleration, so expect it here too, and log enough to find it: timestamps, the last stage reached,
and something that survives a reset. This board keeps nothing in RAM across a reset, and the loader's
own log stops before macOS starts.

### 5.5 Give macOS a framebuffer

Publish an `IOFramebuffer` (Apple's IOGraphics family) for the head: its modes, the current mode, pixel
format, the aperture where the pixels live, the EDID and the cursor if you support one. WindowServer then
draws into it.

What macOS 27's WindowServer does here (seen in tests):

- With **no accelerator** attached to the framebuffer, it composites in software and the login window
  and desktop appear. That is the target for this version.
- If the framebuffer **claims a GPU accelerator** and Metal can't create a device for it, WindowServer
  aborts at start and launchd stops restarting it. Don't present an accelerator until there is
  a Metal driver behind it.

The surface macOS draws into has to be memory the CPU can write to, and it must be what the head scans
out. On another PC (an AMD B550 board with an Ampere card), CPU writes far into a large BAR1 did not
land. Check by writing a pattern and reading it back through the mapping.

### 5.6 Hand-over and failure

The boot screen shows something until the driver's head is lit, so the person at the PC needs to see
progress. Print short lines such as "starting the NVIDIA card" to the console while it takes long.
If start-up fails at any stage, stop cleanly, leave the boot framebuffer working, and say why in the
log. A driver that fails on every boot must not leave the machine at a black screen. Include a boot
argument that turns the driver off, and consider stopping after repeated failed starts.

## 6. Baseline to compare against

The existing driver, built for this system, display only, one boot on 2026-12-17 with all 12 threads:

- it reached the login window and desktop;
- the person at the PC saw a clearly sharper picture than the 1024x768 boot screen;
- the card was taken and its firmware started (about 10 s settle wait), and a framebuffer was active;
- not measured: the exact resolution, the time to the desktop, repeat boots, and drawing speed.

A good first result for the new driver is the same: desktop at native resolution in one boot. Then do
better on repeat boots (10 in a row without a freeze) and measure the time from power-on to the login
window.

## 7. How to work

- Work in this folder or a new repository, not inside the Anathema repository. Don't use the Anathema
  hub and don't read old project notes; they mention the other driver.
- Tell the person at the PC exactly what each test boot will do, and wait for their go-ahead. Arm
  one-boot tests only (section 4) and keep their working setup unchanged.
- Never commit Apple binaries, NVIDIA firmware or personal paths.
- When it works, it can go into Anathema as a normal branch and pull request (MIT, credit NVIDIA's open
  modules), following the repository's AGENTS.md.
