# AnathemaMetalNub

An accelerator without a display that names the Metal layer (`AnathemaMetal.bundle`, `tools/m27/metal`), so that single
programs can use Metal on a GPU whose display path does not offer it yet. First use: NVK on NVClean.

- Off unless the boot-arg `anametal=1` is set. The layer's own gate then still gives a device only to programs that opt in
  (`ANATHEMA_METAL=1`). The desktop goes on being drawn as without it.
- It leaves when an `AnathemaGA` names the Metal layer.
- `build.sh OUT` builds the kext on Linux. Put it into a kernel collection next to the GPU's driver.
- `tools/mtlbench.m` measures the Metal device (round trip, shader clock, multiply-adds, copies, filling) and checks every result.

Seen so far: macOS 27.3 (26C62) in a headless 4 GB VM, Metal on the processor (lavapipe): mtltest 39 of 39, rttest 45 of 45,
r2test 50 of 50. Not yet run on a graphics card.
