# Two Metal tests

Cases our own Metal harness (tools/m27/metal/harness in the main repository) doesn't have. They use the Metal device
macOS gives every program, so they run on any card and on the processor's Vulkan driver.

- `memory`: 16 MiB from shared to private memory and back, three times, every word checked.
- `reader`, `writer`: the GPU draws into an IOSurface, a second process gets it over XPC and must read the same bytes. The
  reader's service name has to be known to launchd, therefore the plist.

`SDK=... ./build.sh OUT`, copy OUT to `/tmp/metaltests` on a TEST machine, `sh run.sh` there as root. With `NEED_DEVICE=RADV`
set, `memory` fails when another driver draws; for the other test put it into the plist.

From the authors' SSD trials of 2026-12-20. Their copies of our r2test, mtlwin and queue.mm are gone: the harness has the
newer ones.
