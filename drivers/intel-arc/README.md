# Intel Arc console probe

This diagnostic IOKit extension compares the current 32-bit console surface with PCI BAR2. It logs one line per probe attempt, then returns null so normal matching can continue. It never enables PCI decoding, maps registers, writes to the framebuffer, loads firmware or submits GPU commands.

The two targets are [Intel device IDs](https://dgpu-docs.intel.com/overview/supported-hardware/i915-driver-gpus.html) 8086:56a5 (discrete A380, DG2 Xe-HPG) and 8086:7d55 (integrated Meteor Lake Xe-LPG). A Core Ultra 7 155H system reported 7d55 rev 08 under Linux with 16 MiB BAR0 and 256 MiB BAR2. These sizes are test inputs, never requirements. A BAR size is not a VRAM measurement. No other device is matched.

The probe is off. It looks at a card only with the boot argument `anarcprobe=1`; without it, it reads nothing and logs nothing.

## Identify without loading a driver

On Linux run `python3 -I -B identify.py` as a normal user. It prints Intel display PCI IDs, revisions, boot VGA flags, driver names and resource sizes. An empty list means no Intel display function was visible. A different ID requires review.

## Build

Run `bash test.sh` for host tests with Clang or set `CXX=g++`. Run `bash build.sh /path/to/new-output` from a machine with the build prerequisites. The output directory must be new and outside this folder. Nothing is installed.

- macOS needs Xcode with the macOS SDK Kernel.framework headers. Apple Silicon hosts also target x86_64.
- Linux needs Clang, SDK_HEADERS pointing to MacKernelSDK/Headers and KEXTLD pointing to anathema-kextld. See TESTED.md for the tested header revision. SDK files are external build dependencies and retain their own licenses.

Use an isolated test collection for the installed release. This folder does not change the default driver set. Search the kernel log for AnathemaArcProbe and record the family, revision, BAR sizes, console dimensions, pitch, depth and result. No physical addresses are logged. A missing line is inconclusive.

## Interpreting the result

- fits-bar2 means the entire pitched surface falls within the reported window. This cannot establish pixel format, tiling, active connector, display ownership or acceleration.
- outside-bar2 can occur when another GPU owns the boot display. On integrated graphics the console may also use a different address space.
- no-console, unsupported-depth, invalid-layout and no-usable-bar2 mean the probe lacks a usable comparison.

Before any display takeover, validate scanout independently for each platform. Keep discrete local memory and integrated shared memory handling separate. This version provides no modesetting, power transitions, rendering or Metal support.

The MIT module entry files in src are adapted from AnathemaUSBMap at anathema-drivers revision a49b73c. See LICENSE.
