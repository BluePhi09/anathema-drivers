<!-- SPDX-License-Identifier: MIT -->
# Checking ASMedia USB4 and xHCI power

Run `perl AnathemaUSBMap/usb4_power.pl` from the driver checkout on macOS.
Optionally pass an existing Anathema boot.log from the same boot. It reports
only the ASMedia controller pairs and selected loader fields. No driver
installation, device matching, ACPI method calls or power requests are made.
Run `perl AnathemaUSBMap/tests/usb4_power_test.pl` for the simulated cases.

The 1b21:2425 USB4 host interface and 1b21:2426 xHCI controller are separate
PCI functions. The script verifies their class codes, compares registry IDs
across IOService and IOPower and follows IOPowerConnection edges. It counts
only the xHCI driver's direct root ports. Compare samples before and after
attaching a known data device. A hotplug between the two reads may produce
a transient mismatch.

- pci-power and driver-power are current/max IOKit states, not connector voltage.
  The proxy state is separate. Unknown properties print a question mark.
- A missing loader map can be normal for controllers with few ports.
  A nonzero loader MaxPorts followed by zero live root ports narrows the
  investigation to the interval between firmware handoff and port creation.
- A missing USB4 child alone cannot explain why a USB 3 device failed.
  Use the BDF to look up the matching controller in the same boot log.
  Repeat with a direct device before attributing a failure to an MST dock.
- The optional log shows the loader's xHCI ownership result. A forced clear
  can also occur on functioning controllers. Compare the final BIOS and OS
  ownership bits and look for loader-ports-only before investigating why
  the driver has no port children. The log predates the final reset.
- Compare two samples of the controller's cumulative on, off and suspended
  times. A rising off counter with a flat on counter distinguishes time
  spent off from time spent suspended. Missing counters appear as `?`.
  These values do not measure USB-C voltage or identify a connected device.
