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
| NVClean below it, on the GTX 1650 | the driver's own tests passed: channel, semaphores, copies, compute, 3D clear, copies in blocks, two channels, a fault. **The user client has not run on that card** |

## What is missing

1. **The user client on the card.** Everything NVK does goes through it. `sudo sh /Volumes/NAME/t` (`tools/run-smoke.sh`) tests it; it needs no new driver.
2. **A Turing run of NVK on the model.** `nvktest` was written with Blackwell in mind. NVK takes other paths on Turing: a different launch descriptor for compute, no
   signalling through the same methods, other tiling layouts.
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
- `nvkwork copy` is the first real work: buffers in both kinds of memory, a command buffer with copies, a fence, every word compared. It needs no shader compiler, no image and no window.

Then one part at a time, each with its result checked: `sync`, `fill`, `sparse`, `image`, `compute` (the first shader by NAK, Mesa's compiler, for Turing), `draw`.

## Order

| Step | Where | Passes when |
|---|---|---|
| 1 | GTX 1650, `run-smoke.sh` | all parts say PASS |
| 2 | Linux, no card: `nvktest` with the model as a Turing card | copies and semaphores right, nothing left over |
| 3 | GTX 1650, one boot: `nvkprobe`, `nvkwork copy`, `sync`, `fill` | as step 1, results on the stick |
| 4 | GTX 1650: `sparse`, `image`, `compute`, `draw` | the picture is the same as lavapipe's |
| 5 | GTX 1650: `fault` last | the program loses its device, the desktop does not notice |
| 6 | 164 cases of Khronos' conformance tests (`cts/`) | the results the list expects |

Things to watch on Turing: RM refuses some addresses for small pages (the reason NVK binds in 64 KiB steps); buffers of 2 MiB and more need the piece mapping of `af85736cb815` and later,
which `0115a4f4c01d` has, by its history, but which has not run on a card since; the limits (16 channels a program, 3/4 of video memory).
