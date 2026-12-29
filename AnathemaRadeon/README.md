# AnathemaRadeon (P1a, work in progress)

By BluePhi09 (the driver's beginning: amdgpu on our layer over XNU) and goldenarmyrebel (Strix Point, the stages, display, video, the panel's
brightness), pull requests 343 and 350 of [summythq/anathema](https://github.com/summythq/anathema), with Anathema's work on Vega chips on top.

amdgpu from FreeBSD's drm-kmod (master, Linux 6.14), compiled unchanged into a kext on top of our own FreeBSD/LinuxKPI
layer over XNU. Target: the Radeon 860M (Krackan, 1002:1114) and the Radeon 880M/890M (Strix Point, 1002:150E; same amdgpu
code paths and DCN 3.5 registers, other firmware names). P1a brings the GPU up stage by stage, without the
display core (DC/DCN stays off, the panel stays on the boot framebuffer). Nothing happens without the boot argument
`radeon=<mode>`, but on the chips of `shared/radeon_desk.h` (today Cezanne, 1002:1638): there `radeon=sdma radeonapps=1` is the default
together with AnathemaFB on the panel; `radeon=off` or `anfb=0` turns it off. Seen on one laptop's chip, in a virtual machine; macOS
started straight on such a laptop is not tested. `anx_off=radeon` leaves the screen to macOS' own display driver, as before.
`Info.plist` names those chips and the 860M, so macOS never offers this driver any other card. On the 860M nothing starts without
`radeon=`; with `radeon=sdma radeonapps=1` programs get Metal (AnathemaAccel) while the screen stays on the boot framebuffer without display pipes.
To try the stages below on another chip, add its id to `IOPCIMatch` in a kext of your own.

| Mode | What it does | Status |
|---|---|---|
| `selftest` | layer self-tests on any AMD display function (QEMU's `-device ati-vga` will do) | QEMU: green |
| `discovery` | IP discovery, VBIOS from ACPI VFCT, ATOM, early_init of every block up to `sdma` (all of its firmware files are looked up), then a deliberate stop (-EBUSY) | hardware: ran, 11 IP blocks as on Linux |
| `gmc` | hw_init of COMMON, GMC and IH | hardware: 860M ran through, picture unchanged; 880M: the first run reset the machine (see Steps) |
| `psp`, `smu`, `gfx`, `sdma` | each adds hw_init of more blocks (`xkpi_amdgpu.c: stages[]`) | not run on hardware |

`radeon_test_any=1 radeon_test_id=1114` lets a stage run on a device P1a does not support (QEMU's ati-vga), to test
the error paths.

## Steps and stop points

Past `discovery`, every log line is written back to RAM (a machine reset otherwise loses the last lines), each step
is logged before it runs, and so is each register access (`radeontrace=1`; without it steps only). `radeonstop=<step>` parks the GPU
thread in front of that step: amdgpu does not return, so its error path runs no hardware code either. With `radeonstop=` given, a
step that fails parks as well, after the chip's state is logged; `radeonstop=fail` asks for only that. An unknown name
starts nothing. The steps, in order, are in `lkpi/steps.c`. Useful first stops: `vram-map` (before the VRAM carve-out is
mapped), `gmc-hw` (all memory set-up done, MMHUB untouched), `ih-hw` (GART on, interrupts not).

The first `gmc` run reset the laptop; where is not known, because its log ended early. Reading the code found three faults that
kept every stage below `sdma` from finishing, whatever caused the reset: no firmware size (amdgpu_ucode_create_bo fails the init with
-ENOMEM), a NULL `buffer_funcs_ring`, and GFXHUB register writes in gmc's late_init with GC never brought up. `xkpi_trace.c`
handles all three without changing drm-kmod.

It also carries two later Linux fixes that 6.14 lacks: the HDP flush registers move from 0x7f000, an address of the video processing
engine (VPE), to 0x44000, and the GART table is cleared before it is used (in two boots of the 860M 66178 and 1354 of the 131072 old entries looked valid).

Every stage ends with an `interrupts:` line: how many XNU delivered, and how far the chip wrote its interrupt ring. In `gmc` nothing
raises one; the first come with the ring tests of `gfx`. `RAISED BUT NOT DELIVERED`, or amdgpu's own `Fence fallback timer expired`,
means they get lost.

## Combined boot options

Each stage includes the ones before it, so blocks that need each other come up in one boot. These are opt-in: nothing sets
them by default. Take them one at a time, each only after the one before has finished and its log has been read. All need a
build with the firmware embedded (`FIRMWARE=`).

| Boot arguments | Brings up | If it stops the machine |
|---|---|---|
| `radeon=smu` | GMC, then the security processor (PSP) and power management (SMU) together | `radeonstop=psp-hw` or `radeonstop=smu-hw` |
| `radeon=sdma` | the above, then graphics, MES and the copy engines together | `radeonstop=gfx-hw`, `sdma-hw` or `mes-hw` |
| `radeon=sdma radeonapps=1` | the above, then opens the GPU to programs | `radeonstop=apps` |

## Panel backlight (`radeonbl=`)

The Zenbook's OLED takes its brightness over the display's AUX channel (`docs/zenbook-edp-backlight.md`,
`../AnathemaPlatform/edp_aux.h`). It needs only IP discovery, so it works with `radeon=discovery` and every later stage,
and runs after the stage has finished. Without `radeonbl=` nothing happens.

- `radeonbl=probe`: finds the panel and logs its registers (`AnathemaRadeon: bl:` lines). Writes nothing to the panel.
- `radeonbl=<0..1024>`: the same, then sets that slider position once.
- `radeonbl=follow`: the same, then follows the platform kext's `AnathemaBrightnessSlider`.

Position 0 is the lowest lit level: the backlight is never switched off. Not booted yet.

## 120 Hz (`an120hz=drr`): known issue, off by default

`xkpi_guard.c` can halve the vertical total of the running timing generator. On the Zenbook the counters then show 120 Hz, but the
panel stays black until the next boot. It is here for further work only; without the argument no display register is written.

## Programs (`radeonapps=1`)

An IOUserClient on the `AnathemaRadeon` service carries amdgpu's own ioctls (`user/AnathemaRadeonUser.h`, `xkpi_gate.c`):
buffers, GPU addresses, command submission, fences and sync objects, plus CPU mappings of buffers. It opens only when the
stage left graphics and copy rings ready. `xkpi_gate.h` lists the allowed commands; nothing that passes file descriptors,
takes over user memory or needs a DRM master gets through. It has not run: it compiles, and only the rules have a host
test (`tests/gate_rules.c`), and programs run through it on the pretend chip. `tests/smu_rules.c` does the same for the list of messages
that may reach the power controller on the Vega APUs (`xkpi_smu_rules.h`).

**What one program may do to the others.** A program maps system memory only, each buffer through the descriptor that owns it (`xkpi_bomem.c`); what it gives
back goes to macOS when neither the program nor the GPU can reach it any more. One program gets a quarter of the memory, page tables included, all together three eighths; root and WindowServer
have no limit of their own (`xkpi_apps.c`). On Vega a job gets five seconds: then its waves are ended, and if that doesn't help its queue is reset. The connection that
sent it is out, the others go on (`xkpi_sched.c`). The whole GPU is never reset: when nothing helps, the driver says that the GPU is lost until a restart.

**Tests without the chip**: `tests/cez/README.md`, amdgpu's own code on a pretend Cezanne, as a Linux program and in macOS.

**Vega APUs** (Raven, Raven2, Picasso, Renoir, Lucienne, Cezanne, Barcelo) are in the chip table and compile; Cezanne has run on one laptop's chip in a virtual machine (desktop on the panel), the others never.
Their firmware: `fetch_firmware.py OUT green_sardine` (Cezanne and Barcelo), `renoir`, `picasso`, `raven`, `raven2`.

**Licences.** The build fails when the compiler read a file that is GPL only (`check_licences` in build.py). Four such headers of
drm-kmod are replaced by our own in `own/`, written from the code that uses them.

Who may connect with `radeonapps=1`: root, WindowServer's account (`_windowserver`, it composites on this GPU) and programs signed
with the entitlement `net.summyt.anathema.radeon`. Everyone else gets `kIOReturnNotPrivileged`. `radeonapps=2` lets every local
process in; there is no IOMMU behind these ioctls, so that is for test boots only.

The client side is `user/andrm.c`, which stands for `/dev/dri` under libdrm; `user/build-radv.sh` cross-builds libdrm and RADV
with the two patches in `user/patches/`. It needs a whole macOS SDK (built with LLVM 22 and the one of macOS 27.3). libdrm is linked into the driver, which is one signed file. `tests/andrm_test.c` runs the
shim against a fake kernel on the host.

The package also has `bin/vktest` (`user/vktest/`): a fill, a copy and a compute shader, each verified, every step printed
before it runs. It passes on this laptop's Radeon 880M under Windows with AMD's driver, so a failure under Anathema is in
our stack. Unpack `anathema-radv-test-macos-x86_64.tar.gz` at `/`, boot with `radeon=sdma radeonapps=1`, then:

    /Library/Anathema/Vulkan/bin/vktest --stop-after list     # then device, fill, copy, and without the option

### Metal

In the [0.2.0 graphics stack](https://github.com/destinal/anathema/blob/9a6a87ea8c69c104b7bc84593dc1ce4cbd04158f/docs/gpu-development.md#L7-L30),
the Metal layer uses RADV on AMD. WindowServer needs the matching AnathemaAccel and display path too.
The standalone Vulkan test above only checks the stages it runs.

The [desktop test](https://github.com/destinal/anathema/blob/9a6a87ea8c69c104b7bc84593dc1ce4cbd04158f/PROGRESS.md#L86)
used a real Cezanne GPU (`1002:1638`) passed through to a virtual machine, with the laptop's own panel.
Bare metal and other panels still need testing. [Barcelo](xkpi_amdgpu.c) (`1002:15e7`) shares the GC9, DCN 2.1
and SMU 12 entries with Cezanne. [The PCI match](Info.plist) has Cezanne and the 860M, and only Cezanne is in
[the panel and desktop defaults](../shared/radeon_desk.h). A chip table entry alone cannot enable the desktop.

## Sleep (`radeonsleep=<n>`, off by default)

Without it macOS refuses to sleep with this GPU, as before. `radeonsleep=1` lets it sleep where the platform keeps the devices' power
(`AnathemaIdleSleep`, laptops without S3); `radeonsleep=2` also in S3, for a VM that keeps the chip's power. Going down (`xkpi_sleep.c`):
programs' calls wait, the jobs on the chip end (a hung one is ended as ever), the interrupts stop, AnathemaFB darkens the panel. No SMU
message, clock or reset. On waking the page tables, the interrupts and every ring are tried before a program gets on; if the chip isn't
what it was, its programs are told, the driver ends and macOS draws without it: also a chip that lost its power.

`radeonsleep=3` is for S3 with the chip's power off: amdgpu's own suspend before it, and on waking its resume, which loads the firmware
through the PSP again and sends the SMU the same messages as a start (0x1a 0x1b 0x1c 0x0e 0x2c 0x2d). Memory set aside for the chip is
ordinary RAM and stays. A chip that doesn't come back, or whose PSP or SMU is silent, ends the driver as above. Two limits: the panel comes
back only if the firmware lights it with the same picture settings (this driver sets no mode), and an S3 that is called off after the chip
was stopped ends in software drawing. Tried on the pretend chip only, so not for anybody's PC yet.

## Layout

| Part | What | Licence |
|---|---|---|
| drm-kmod (`amd/amdgpu` without `display/`, `drm`, `ttm`, `dmabuf`) | unchanged, not in the repo, compiled against FreeBSD's `sys/` and linuxkpi headers | MIT, dual GPL-2.0/MIT, BSD (see below) |
| FreeBSD files (`build.py`: `REUSE_SYS`, `REUSE_LKPI`) | unchanged, not in the repo | BSD-2/3-Clause |
| `shims.py` | writes adapted copies of a few FreeBSD headers at build time (linker sets, `%gs` accesses) | MIT (the copies BSD-2) |
| `lkpi/` | our FreeBSD base layer: threads/curthread, locks, sleepq, callout, malloc, time, printf console, sysinits | MIT |
| `xb/` | the narrow bridge to XNU/IOKit (`xb.h` has only C types); `xb_host.c` is a pthreads mock for host tests | MIT |
| `xkpi_guard.c`, `lkpi/fbguard.c` | display guard: keeps amdgpu's VRAM reservation over the live boot framebuffer, or stops the stage | MIT |
| `tests/` | self-tests and rule tests; `tests/run.sh` runs all that run on a Linux host, and CI does when the driver or a shared file it includes changes. The self-tests also run in the kext (`radeon=selftest`) | MIT |
| `probe/` | AnathemaRadeonP0, a read-only probe (IP discovery table, VBIOS, firmware names) | MIT |

Rules `build.py` enforces:
- No object of the FreeBSD side touches `%gs` (XNU's per-CPU data), except FreeBSD's barrier `lock addl $0,%gs:0x100`.
- Open imports of the FreeBSD side may only be `KERNEL_SAME` (memcpy, strlen, ..., same meaning in XNU). Everything
  else is defined or becomes a generated stub that panics with its name (`OUT/link/stubs.txt`); data symbols and
  address-taken functions without a definition stop the build. `reach.py OUT` shows which stubs the kext can reach.
- drm-kmod files under GPL only (`GPL_ONLY`) are not compiled; what calls into them gets a panic stub. P1a does not
  reach them (writeback connectors exist only with DC, GEM mmap only through a /dev node, and none is published).

## Building

Sources (not in the repo): a drm-kmod checkout (master), freebsd-src `sys/` (sparse is enough: `sys/sys`, `amd64`,
`x86`, `compat/linuxkpi`, `kern`, `libkern`, `vm`, `dev/{pci,acpica,fb,iicbus,backlight,agp,vt}`, `contrib/{ck,dev/acpica/include}`,
`net*`, `tools`, `conf`, `bsm`, `security`, `fs/pseudofs`, `teken`), an xnu source tree and IOKit headers.

    DRMKMOD=... FBSD_SYS=.../sys python3 -I build.py --host-test OUT     # layer + self-tests on the host
    DRMKMOD=... FBSD_SYS=.../sys XNU=... IOKIT_HEADERS=... python3 -I build.py OUT   # OUT/AnathemaRadeon.kext

All host tests, as CI runs them (`.github/workflows/radeon.yml`; the first line fetches the sources at the pinned commits):

    tests/fetch_sources.sh SRC
    tests/run.sh SRC OUT

The link uses `anathema-kextld` (`cargo build --release -p anathema-kc`, or `KEXTLD=`).

## Firmware

No AMD firmware is in the repo, and the kext embeds none unless asked. Without firmware every amdgpu stage on the
hardware stops at PSP's first `request_firmware`; QEMU needs none. For the hardware:

    python3 -I fetch_firmware.py FW [krackan,strix]   # 12 files per chip from linux-firmware 20261019, SHA-256 pinned
    FIRMWARE=FW RADEON_CHIPS=krackan,strix REQUIRE_FIRMWARE=1 ... python3 -I build.py OUT

On Strix Point the `discovery` stage has not run yet; the first run should be `radeon=discovery`.

`OUT/firmware.txt` lists what was embedded (sha256, size, name). DCN's DMCUB is never embedded (no display core), and
the layer refuses every `amdgpu/dcn*` request. A kext built with firmware carries AMD's binaries: do not commit or
redistribute it without `LICENSE.amdgpu`.
