# Metal for single programs on TU116 (GTX 1650)

Written 22 and 23 December 2026. **It runs on the GTX 1650: one boot, 23 December, 150 of 150 checks.** Before that it ran in QEMU: the whole layer on 26C5056a with a Vulkan driver that computes on the
processor, and NVK's side up to compiled shaders with a faked GTX 1650. Below: how it is put together, how to build, install and test it, and what was found on the way.

    a program with ANATHEMA_METAL=1  ->  Metal.framework  ->  AnathemaMetal.bundle (gate)  ->  libanametal  ->  Vulkan loader  ->  NVK  ->  AnathemaGPU (NVClean)  ->  card
    everything else, the desktop too ->  no Metal device, drawn by the processor as before

## Which service publishes Metal on a card with a display

**`AnathemaMetalNub`, with `anametal=1`.** Metal finds a layer through a kernel service that carries its name (`MetalPluginName`). There are three candidates:

| Service | On this card |
|---|---|
| `AnathemaAccel` (in AnathemaGA) | no. It takes a card that AnathemaNouveau drives, and it is meant for a WindowServer that draws through Metal |
| `AnathemaRender` from `NVCleanRender`, with the matching AnathemaAccel personality (destinal, `agent/nvclean-ampere`) | no. That is for a card without outputs, which has no framebuffer to hang anything on. This card has one |
| **`AnathemaMetalNub`** | **yes.** It hangs on `IOResources`, not on the card or its framebuffer, so no display is paired with it. It has no display functions, and starts only with exactly `anametal=1` |

**Two things keep the desktop on the processor:** no display belongs to the service, and the gate in the bundle (`tools/m27/metal/runtime/gate.m`) never gives a device to WindowServer or the other desktop
processes without AnathemaGA's display pipes. Any other program gets one only with `ANATHEMA_METAL=1` in its environment, or when its name is in the array `Processes` of
`/Library/Preferences/net.summyt.anathema.metal.plist`.

The service checks at its start that the kernel's `IOService` and `IOAccelerator` have the sizes it was compiled with, and refuses to start otherwise.

## Building it

    SDK=… SDK_HEADERS=… ANATHEMA_KEXTLD=… tools/metal/build.sh DIR NVK

On Linux. `NVK` is the folder `tools/nvk/build.sh` made. The result is `DIR/stick/metal` (the folder for the stick) and `DIR/AnathemaMetalNub.kext`. The first run builds LLVM for macOS and takes long, later ones
under a minute. `SDK` is Apple's macOS SDK: whoever builds needs their own, with its licence accepted. Nothing of it is in the result or in this repository.

The kernel collection is the one that already runs, plus this one kext (`NVC_EXTRA_KEXTS=NVClean.kext=…,AnathemaMetalNub.kext=net.summyt.anathema.metalnub`). NVClean itself is the tested build `e8c5e9b21160`, unchanged.

## Installing it, and taking it back

    sudo sh /Volumes/SMOKE/metal/i            install
    sudo sh /Volumes/SMOKE/metal/i undo       take it back (also: sudo sh /private/var/db/anathema-metal/i undo)
    sudo sh /Volumes/SMOKE/metal/i check      are all files there, and the right ones?

It refuses another macOS than 26C5056a and any file with a wrong SHA-256, keeps what was there in `/private/var/db/anathema-metal/old`, and undoes everything if one step fails. Ten files:

MARK is the mark of the build (`tools/m27/metal/mark.sh`): the layer and the kext find only the folders of their own build.

- `/Library/Anathema/Vulkan-MARK/`: the Vulkan loader, NVK, licences
- `/usr/local/share/vulkan/icd.d/anathema_nvk_icd.x86_64.json`
- `/System/Library/Extensions/AnathemaMetal-MARK.bundle`: the gate, `libanametal.dylib`, licences

**What this does to the system's protection.** It turns nothing off: no boot argument, no SIP setting, no signature check. But it writes into `/System/Library/Extensions`, which works only because an Anathema
installation has its system volume writable and unsealed already (the installer runs `mount -uw /`, in case it is mounted read-only). The libraries have ad hoc signatures, so nobody vouches for them but their
checksums. The gate is loaded into every program that asks for a Metal device, `libanametal` and NVK only into those that opted in.

## Testing it

    sudo sh /Volumes/SMOKE/metal/m            everything, about four minutes
    sudo sh /Volumes/SMOKE/metal/m PART…      only these: state gate compute runtime render picture window speed ending desktop

| Part | What it asks |
|---|---|
| state | boot line, the service, NVClean, the installed files |
| gate | a program that doesn't ask gets no device; one that asks gets the card |
| compute | 39 compute programs, results compared |
| runtime | 43 checks of the Metal interface: buffers, events, heaps, errors |
| render | 54 checks of drawing and textures |
| picture | a picture drawn, read back and saved on the stick |
| window | a window for 10 s; **look at it**, the script only counts frames |
| speed | latency, copies, fill |
| ending | the other two runtime checks, late on purpose: a shader too long for the watchdog, and a program that exits with work on the card |
| desktop | WindowServer never restarted and has no Metal layer in it |

The programs run as the logged-in user. Every case has a time limit and is written to the stick before it starts. A case that doesn't end, a lost device or an Xid stops everything. A part ends after five
wrong results, and the parts after a failed one are left out (`METAL_GO_ON=1` lifts both). A part in which the machine died is left out the next time, unless it is named.

## Tested so far

**Host.** NVK on Linux over the user client's real code and the model of RM, as a GTX 1650: the old port (`17e725d6`) aborts at an assertion in `nvkmd_va_bind_mem`, the new one passes.

**QEMU, macOS 27.3 (26C5056a), logged in, the collection for the card:**

- `anametal=1`, files installed, before and after a restart: desktop as before; WindowServer, Dock and Finder have neither the gate nor the layer open.
- The normal collection and boot line with the files installed: desktop as before, no Metal device for anybody.
- **The whole test command with lavapipe** (Mesa's Vulkan on the processor, only in the VM), after installing and restarting: compute 39 of 39, runtime 45 of 45 (two of them in `ending`), render 54 of 54, picture, window, speed, desktop.
- The installer: install, install twice, check, undo, undo with older files there before (they come back), undo from the disk, another macOS build refused, a damaged file refused, a failure in the middle, the installer killed in the middle (`undo` cleans up).

- **Crash reports in the VM:** NotificationCenter, AXVisualSupportAgent and a few small services (`IOMFB_bics_daemon`, `mobilerepaird`, smart card extensions) crash there, with and without Metal. Eight idle boots of about three
  minutes compared: the number follows the VM's disk (NotificationCenter 3 or 4 times on two of them, 16 on a third), not the service or the files; on the third it is 16 after `undo` too. Never WindowServer, Dock or Finder.
- One screenshot of the test window had a cut across the triangle, as if it showed two frames. Not looked into; the test plan asks to watch for it on the card.

**QEMU, a private variant with a faked GTX 1650.** It takes work and finishes it but computes nothing. Metal names the card, NVK compiles all 39 compute programs for TU116, and no program crashes or
hangs in compute, runtime, render, picture and window. The data checks fail, as they must.

**On the GTX 1650, one boot, 23 December 2026 (03:01 UTC)**, installed and tested in the same boot, 26C5056a, 1920x1080 at 144 Hz, the driver lit after 7.440 s: every part passed, 150 of 150.

| Part | Result |
|---|---|
| state, gate | 4, 2. The gate names `NVIDIA GeForce GTX 1650 (NVK TU116)` |
| compute, runtime, render | 39, 43, 54 |
| picture | 1: every shape, gradient and letter as in QEMU |
| window | 1: 157 frames in 10.05 s, **15.6 a second, 63.7 ms per frame in `nextDrawable`**. m1guelkx saw the triangle turn and noticed nothing wrong with it |
| speed | 2, below |
| ending | 2: the watchdog ends a 2 s shader with an error after 500 ms and the next program works; a program that exits with 2 s of work on the card leaves no crash |
| desktop | 2: WindowServer never restarted and stayed on the processor |

| Speed on the card | |
|---|---|
| an empty compute job, there and back | 119.7 us median, 965.7 us worst of 300; with drawing 62.6 and 219.1 |
| multiply-add | 3403 billion operations a second |
| copies by shader / by copy engine | RAM to video 7.1 / 12.0 GB/s, video to video 85.3 / 38.6, video to RAM 13.2 / 12.3 |
| blended fill | 32.96 billion pixels a second |
| a 1280x800 IOSurface frame, offscreen | 0.73 ms |

No Xid and no new error of the driver. Allocating until it fails stopped at the program's limit (2794 MiB of video memory), as it should.

**Not tested:** normal apps, several Metal programs at once for long, sleep, a restart with the files installed on this card (in QEMU it passed).

destinal ran the same suites on an RTX 3050 Ti in a VM with 26C62: 39, 45 and 51 passed.

## Found on the way

- **A library without a code signature is killed on 26C5056a**, and one whose string table is not at a multiple of 8 is refused by dyld ("mis-aligned LINKEDIT string pool"). `llvm-install-name-tool`, which CMake runs
  on install, causes the second. `build.sh` takes the loader from the build folder and checks every file for both.
- **Replace a library by copying the new one next to it and moving it over** (destinal). Written in place, it keeps a stale signature, which shows up as "no Metal device" too.
- **`rttest` could loop forever** on a card that computes nothing: a 32-bit counter that is multiplied by 4 went to 0. Fixed.
- **`mtlbench` could loop forever** in its copy part; destinal's fix `0bd9ceac` is in.
- **lavapipe on this macOS:** Mesa asks for `MAP_JIT` memory to see whether it may compile, and gets "invalid argument". Writing first and making the memory executable afterwards works, so for a test in a VM the answer of
  `os_probe_jit_allowed` can be overridden. It must never go to a real disk.
- **A VM's screen locks and its picture freezes when the display sleeps.** The test command keeps the display awake.
