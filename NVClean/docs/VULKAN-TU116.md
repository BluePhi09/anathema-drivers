# Vulkan on TU116 (GTX 1650): what there is, what is missing, the first program

Written 22 December 2026. The driver is NVK, Mesa's Vulkan driver, on NVClean's user client. The port is destinal's, branch `agent/nvk-darwin`, folder
`tools/m27/nvk`; what the driver is built from is here, in `tools/nvk/patches`.

## What exists

| Part | State |
|---|---|
| NVK port: a patch for Mesa `41b693e` with a backend for `AnathemaGPU` | builds for x86_64 macOS from Linux, since 22 December repeatably with `tools/nvk/build.sh` |
| The same port on a card | RTX 5060 Ti (GB206) in a VM, 19 December, NVClean `326bdddb99c2`: copies, semaphores, fills, sparse, images, a compute shader and a draw passed |
| **The same port on the GTX 1650 (TU116)** | 22 December, one boot each with NVClean `0115a4f4c01d` and `e8c5e9b21160`: **all of these passed** (below) |
| `probe/nvkprobe` | loads the driver without a loader, makes an instance, lists the GPUs, makes a device |
| `work/nvkwork` | the parts copy, sync, fill, sparse, image, compute, draw and more, each result read back and checked |
| `test/nvktest` | NVK on Linux over the user client's real code and the model of RM. Copies and semaphores, no shaders |
| Turing in NVK | supported by Mesa on Linux, with the same classes RM gives us: 3D C597, compute C5C0, copy C5B5 |
| NVClean below it, on the GTX 1650 | the driver's own tests passed: channel, semaphores, copies, compute, 3D clear, copies in blocks, two channels, a fault. The user client too, 22 December, one boot: `agpu-smoke` basics, limits and speed, and in a second boot also race; fault not run |

## What is missing

1. ~~The user client on the card.~~ Done on 22 December: basics, limits and speed passed on the GTX 1650. `race` passed in the next boot, 40 of 40. `fault` has not run there.
2. ~~NVK's shaders on a Turing card.~~ Done on 22 December. On the model, NVK runs as a Turing card since 22 December (below), but the model runs no shaders. NVK takes other paths on Turing for them:
   a different launch descriptor for compute, other tiling layouts.
3. ~~A macOS build of NVK that others can repeat.~~ Done on 22 December: `tools/nvk/build.sh` (below).
4. **A place on the user's disk.** `nvkprobe` and `nvkwork` need the driver library next to them. A FAT32 stick is enough: `tools/nvk/run.sh` copies them to the disk first.
5. ~~Who may use it.~~ Since the merge of `main` the interface opens for root, WindowServer and the user who is logged in, so a program needs no `sudo`. Up to build `0115a4f4c01d` it was root and WindowServer only.
6. **Showing a picture.** There is no window support: `VK_EXT_headless_surface` presents into memory. For Metal and WindowServer more is needed (IOSurface import exists in the interface).
   That comes after the parts below.

## The macOS build

    tools/nvk/build.sh DIR

makes, in `DIR/out`, `anathema-nvk-macos-x86_64.tar.gz` for an installer, and `libvulkan_nouveau.dylib`, `nvkprobe` and `nvkwork` alone, for x86_64 macOS 13 and later, on any Linux with `bubblewrap`,
without Apple's SDK. Everything it fetches is pinned by commit or checksum and stays in DIR (about 5 GB). The compilers are Debian 13's, unpacked into DIR from the list `tools/nvk/debian.lock` (195 packages, SHA-256
of each, from snapshot.debian.org), and run in a sandbox without network and without the environment, always under the same path. So the result doesn't depend on the machine.

| Needed for macOS | Where it comes from |
|---|---|
| Mesa | commit `41b693e0d018`, plus the four patches in `tools/nvk/patches` |
| `nvkprobe`, `nvkwork` | `tools/nvk/probe`, `tools/nvk/work` |
| C headers of macOS, the names in libSystem | Zig 0.17.1, which collects them from Apple's open source releases (macOS 27.0's) |
| C++ headers | LLVM's, from the same archive, with a configuration of our own |
| IOKit and CoreFoundation | `tools/nvk/sdk`: own headers with the 19 names the port uses, written from the public documentation |
| Rust and its library for macOS | Rust 1.99.1, the version this repository uses, from static.rust-lang.org |

The patches, all ours, MIT like the files they change:

| Patch | Why |
|---|---|
| 0001 run on macOS over the AnathemaGPU user client | macOS has no DRM: a backend for NVClean's interface, a build without libdrm and libelf, a pipeline cache id from the library's UUID |
| 0002 headless surfaces present through host memory | no dma-bufs there; `nvkwork swap` and conformance tests use such surfaces |
| 0003 bind the stencil copy plane with the memory's alignment | on Turing and Ampere the first depth and stencil texture ended the program (Maps) |
| 0004 say NULL for entry points nothing implements | loading the driver took half a second of processor time in every program that uses Metal, also on PCs without the card |

Left out of the port's branch: windows through IOSurface (not compiled here: this build has no window system) and `NVK_COPY=ce` (only to compare two ways of copying).

It is a release build, without Mesa's assertions (`TYPE=debugoptimized` keeps them), and without Mesa's shader cache on disk: AnathemaMetal keeps a pipeline cache of its own.

The driver is linked twice. Mesa leaves the 1930 entry points that nothing implements undefined, and macOS looked for each of them in every library of the process: `dlopen` took 0.49 to 0.80 s in a small macOS VM
without a card, 0.02 to 0.04 s since the second link gets their list (four runs each, by turns, 23 December).

The script stops if the library imports a name that no library of macOS is known to have, needs another library than libSystem,
libc++, IOKit and CoreFoundation, exports more than the Vulkan loader's three functions, or has a path or a home folder in it; and if a file that went into the driver has no licence we know, or only the GPL
(`package.py licences`, from the compilers' own record of what they read).

**For a release:** put the tarball into the assets folder beside `anathema-vulkan-macos-x86_64.tar.gz`. `anathema-core assets` refuses a bundle whose collection gets NVClean without it; the installation unpacks it only
if the collection has NVClean. `nvk-files.json` lists the installed files with hash, mode and cdhash for an updater. **Whoever replaces NVK or the Metal layer in an installed system deletes
`/private/var/db/nvclean.accel` in the same step**, or a card that was switched off after two failures stays off. The trust list doesn't need it: it holds Apple's programs only, and this library is signed ad hoc by
the linker, as Venus and lavapipe are.

The library's place and name are fixed: the Metal layer will open its drivers as `/Library/Anathema/Vulkan-MARK/lib/libvulkan_NAME.dylib` (MARK: `tools/m27/metal/mark.sh`; in the package the folder has no mark, the installer adds it), a real file, root:wheel, 755, in folders only root can write to. The manifest in
`/usr/local/share/vulkan/icd.d` is for programs that use Vulkan themselves.

**The same for hasvk (Haswell), later:** another Mesa commit (`6ba18dfd`) and series; `-Dvulkan-drivers=intel_hasvk`; no Rust, no bindgen or cbindgen, the same `mesa_clc` and `vtn_bindgen2`, built from the same tree;
the names `libvulkan_intel_hasvk.dylib`, `anathema_hasvk_icd.x86_64.json`; its own by-hand list in `package.py` (`include/drm-uapi/dma-buf.h` is GPL-2.0 WITH Linux-syscall-note, which is allowed).

**Repeatable:** on 23 December two builds from nothing, on two PCs (CachyOS and Arch, neither of them Debian) in folders of different names, gave the same bytes:

    1c9f4b620a48fffb6fe6af4a25228c0f4e3a659f799217b6de28d9ab54ed0891  anathema-nvk-macos-x86_64.tar.gz
    1b08781fc5208abd7e3f70c43976c38fc22055d77bb5e154bce01fe15c2853dd  libvulkan_nouveau.dylib
    a1a04847dad8cfaf8924ffb63ed22a290ef63bf223bf14aea2b4fe2ece9435b7  nvkprobe
    9e2e064e246a4d69a5ef58d24f35fcf6127feafa3f056ade9048a41eb1b31438  nvkwork

**On a card, 23 December:** this library on an RTX 3050 Ti Mobile passed through to a 26C62 VM (the smallest macOS that has Metal, nothing on a screen), against the hand-made build before it, one start each: the same results
in every suite: `nvkwork` 58 of 58 in eleven parts, `r2test` 56, `rttest` 45, `mtltest` 39, and all 1,755 values of `mtlref`.

**The whole desktop drawn by that card**, the same day, 26C62 in a VM, picture through QEMU's screen, two starts: login, Finder, Safari with a long page and System Settings drawn right, no panic and no Xid. Maps, the
program that patch 0003 is for: four starts with this library and two with the build before it, by turns in one macOS, all with a complete map. (In the first of the two starts Maps ended with an error; that kext
collection's trust list didn't have the disk's Maps, the second one's did. The same error came with the build before.) Not run: a card with its own monitor, a real PC.

**Running it**, from a FAT32 stick with the four files in its top folder (`run.sh` under the name `v`):

    sudo sh /Volumes/NAME/v          nvkprobe, then nvkwork copy
    sudo sh /Volumes/NAME/v next     then sync, fill, sparse, image, compute, draw

It writes every step to a file on the stick before the step runs, gives each part 60 s, and stops at the first that fails. `fault` runs only when asked for by name.

**Tested in QEMU, 22 December:** macOS 27.3 (26C5056a), these files, from a FAT32 stick, over the real user client in the real kernel, with a private variant of NVClean whose card is faked as a
TU116: it takes work and finishes it, but computes nothing.

- `nvkprobe` passes: the library loads, finds the GPU as `NVIDIA GeForce GTX 1650`, Vulkan 1.4.370, and makes a device.
- `nvkwork` copy, sync, fill, sparse, image, compute, draw: every submission is accepted and finishes with result 0. Their data checks fail, as they must with this card.
- The script saved its file, stopped after the first failure and left the desktop alone.

**On the GTX 1650, 22 December, one boot**, build `0115a4f4c01d`, 1920x1080 at 144 Hz, these files (`v`, then `v next`), as root:

| Part | Result |
|---|---|
| `nvkprobe` | pass: `NVIDIA GeForce GTX 1650 (NVK TU116)`, 10de:2188, Vulkan 1.4.370, a device |
| copy | 4 of 4: to video memory and back, 0 wrong words |
| sync | 5 of 5: 100 rounds with a binary semaphore in 60 ms, a timeline semaphore |
| fill | 4 of 4 |
| sparse | 5 of 5: a buffer bound again and again, unbound parts read 0 |
| image | 5 of 5: into a tiled image and back, a clear, 0 wrong pixels |
| compute | 5 of 5: 16384 invocations, the pipeline made in 2.2 ms |
| draw | 5 of 5: two triangles of 128x96, 0 wrong pixels, the pipeline made in 1.8 ms |

Making a device takes 32 to 34 ms. No Xid and no error in the driver's messages. **Not tested there:** `fault`, `big`, `burn`, `pair`, `swap`, a program without root.

## The smallest first program

**`nvkprobe`, then `nvkwork copy`.** Both exist.

- `nvkprobe` submits next to nothing. It shows that NVK accepts the card: chip number, classes, memory sizes, a device with its channel. A wrong value in `DEVICE_INFO` shows up here,
  before anything runs on the GPU.
- `nvkwork copy` is the first real work, **and already the first shader**: on the graphics queue NVK copies with small compute shaders of its own. Only a transfer queue uses the copy engine
  directly, and NVClean doesn't offer one yet. A transfer queue would make a smaller first step possible (`AGPU_FEATURE_COPY_QUEUE`, a channel on a copy runlist); it is not needed for the rest.

Then one part at a time, each with its result checked: `sync`, `fill`, `sparse`, `image`, `compute` (the first shader of our own), `draw`.

## Done on 22 December 2026 (host test, no card)

Mesa `41b693e` with destinal's patch, built on Debian 13 for Linux as `setup-hosttest.sh` does, over **this branch's** user client (`f417cb2`, the sources of `0115a4f4c01d`) and the model of RM as a TU116:

- NVK takes it for what it is: `NVIDIA GeForce GTX 1650 (NVK TU116), Vulkan 1.4.370`.
- `nvktest`: all 35 steps pass as Turing and as Blackwell. Copies through both kinds of memory, 100 rounds with a binary semaphore and a fence, a wait before its signal, a sparse
  buffer bound to one memory, another and back, nothing left in the user client or RM. The test offers itself a transfer queue, which the driver doesn't have.
- `nvkwork` copy, sync, fill, sparse, image, compute, draw: every submission is accepted and finishes, no channel dies. **Their data checks fail there, as on Blackwell, because the model runs no
  shaders.** They say nothing about results.

To repeat it: `nvktest` needs two changes. `model_turing` must be set before `start()` (it reads no `FAMILY`), and `gpulimit.cpp`, new on this branch, must be linked in. Debian's `cbindgen` is too old (0.28 or
newer is needed), and `mesa_clc` and `vtn_bindgen2` have to be built first from the same source with LLVM 19.

## Order

| Step | Where | Passes when |
|---|---|---|
| 1 | GTX 1650, `run-smoke.sh` | all parts say PASS. **basics, limits, speed, race done, 22 December; fault not run** |
| 2 | Linux, no card: `nvktest` with the model as a Turing card | copies and semaphores right, nothing left over. **Done, 22 December** |
| 3 | GTX 1650, one boot: `run.sh` (`nvkprobe`, `nvkwork copy`) | both PASS, results on the stick. **Done, 22 December** |
| 4 | GTX 1650: `run.sh next` (`sync`, `fill`, `sparse`, `image`, `compute`, `draw`) | the picture is the same as lavapipe's. **Passed, 22 December; the picture was checked by the test itself, not against lavapipe** |
| 5 | GTX 1650: `fault` last | the program loses its device, the desktop does not notice |
| 6 | 164 cases of Khronos' conformance tests (`cts/`) | the results the list expects |

Things to watch on Turing: RM refuses some addresses for small pages (the reason NVK binds in 64 KiB steps); buffers of 2 MiB and more need the piece mapping of `af85736cb815` and later,
which `0115a4f4c01d` has, by its history; the limits (16 channels a program, 2794 MiB of video memory on this card).
