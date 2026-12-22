# Vulkan on TU116 (GTX 1650): what there is, what is missing, the first program

Written 22 December 2026. The driver is NVK, Mesa's Vulkan driver, on NVClean's user client. The port is destinal's, branch `agent/nvk-darwin` (`17e725d`), folder
`tools/m27/nvk`. That folder isn't on this branch: use it from there.

## What exists

| Part | State |
|---|---|
| NVK port: a patch for Mesa `41b693e` with a backend for `AnathemaGPU` | builds for x86_64 macOS from Linux |
| The same port on a card | RTX 5060 Ti (GB206) in a VM, 19 December, NVClean `326bdddb99c2`: copies, semaphores, fills, sparse, images, a compute shader and a draw passed. **Never on Turing** |
| `probe/nvkprobe` | loads the driver without a loader, makes an instance, lists the GPUs, makes a device |
| `work/nvkwork` | the parts copy, sync, fill, sparse, image, compute, draw and more, each result read back and checked |
| `test/nvktest` | NVK on Linux over the user client's real code and the model of RM. Copies and semaphores, no shaders |
| Turing in NVK | supported by Mesa on Linux, with the same classes RM gives us: 3D C597, compute C5C0, copy C5B5 |
| NVClean below it, on the GTX 1650 | the driver's own tests passed: channel, semaphores, copies, compute, 3D clear, copies in blocks, two channels, a fault. The user client too, 22 December, one boot: `agpu-smoke` basics, limits and speed; race and fault not run |

## What is missing

1. ~~The user client on the card.~~ Done on 22 December: basics, limits and speed passed on the GTX 1650. Its `race` and `fault` parts have not run there.
2. **NVK's shaders on a Turing card.** On the model, NVK runs as a Turing card since 22 December (below), but the model runs no shaders. NVK takes other paths on Turing for them:
   a different launch descriptor for compute, other tiling layouts.
3. **A macOS build of NVK that others can repeat.** The scripts expect a work folder with Apple's SDK and a Rust standard library for macOS. Neither can be in the
   repository. Until that is solved, the library has to come from destinal's build.
4. **A place on the user's disk.** `nvkprobe` and `nvkwork` need the driver library next to them. A FAT32 stick is enough, if they are copied to the disk first, as `run-smoke.sh` does.
5. **Who may use it.** The interface opens for root and WindowServer only. The first programs run with `sudo`. For ordinary programs, `nvc_gpuclient=1` lets the user at the machine in; it is
   meant for tests.
6. **Showing a picture.** There is no window support: `VK_EXT_headless_surface` presents into memory. For Metal and WindowServer more is needed (IOSurface import exists in the interface).
   That comes after the parts below.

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
| 1 | GTX 1650, `run-smoke.sh` | all parts say PASS. **basics, limits, speed done, 22 December; race and fault not run** |
| 2 | Linux, no card: `nvktest` with the model as a Turing card | copies and semaphores right, nothing left over. **Done, 22 December** |
| 3 | GTX 1650, one boot: `nvkprobe`, `nvkwork copy`, `sync`, `fill` | as step 1, results on the stick |
| 4 | GTX 1650: `sparse`, `image`, `compute`, `draw` | the picture is the same as lavapipe's |
| 5 | GTX 1650: `fault` last | the program loses its device, the desktop does not notice |
| 6 | 164 cases of Khronos' conformance tests (`cts/`) | the results the list expects |

Things to watch on Turing: RM refuses some addresses for small pages (the reason NVK binds in 64 KiB steps); buffers of 2 MiB and more need the piece mapping of `af85736cb815` and later,
which `0115a4f4c01d` has, by its history; the limits (16 channels a program, 2794 MiB of video memory on this card).
