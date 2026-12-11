# AnathemaAccel: a software GPU for QEMU's VGA framebuffer

27's WindowServer presents only through IOPresentment, which needs an accelerator and an AGDC service for the
GPU. This kext gives QEMU's `-vga std` device both, so 27 can drive an unaccelerated framebuffer.

- `AnathemaAGDC` (`AGDC.h`): AppleGraphicsDeviceControl subclass. Its vendor hook answers IOPresentment's AGDC
  attributes (0x1 vendor info, 0x980 GPU capability, 0x921 logical device capabilities, 0x2001).
- `AnathemaGA` (`AnathemaGA.cpp`, `RuntimeVT.h`): IOGraphicsAccelerator2 subclass and its helpers (event
  machine, display machine, surface, resource, memory map, system memory). Built with runtime vtables: each
  constructor installs a copy of the family class's exported vtable with only our vendor slots patched, so the
  inherited slots run Apple's code without 300-slot class declarations. Slot numbers and hook names come from
  the family vtables and Tahoe's Intel ICL driver.
- The personality carries `IOAccelDisplayPipeCapabilities`, and `populateAccelConfig` sets config byte 0x47,
  the two switches that let IOPresentment open a display pipe.
- IOAcceleratorFamily2 needs the entitlement shim the other graphics kexts have (its `copyClientEntitlement`
  import renamed to `OSBoolean::withBoolean` in an `ext_ovr` copy), or each display pipe allows one client.

Build: `build.sh`, then `../mkkc_ana.sh TAG` (rebuilds the collection with this kext appended, refuses if any
existing kext moved, deploys debian's stick). The kext folder must be the first `--ext`.

State: IOPresentment creates its presentment object and WindowServer takes the display (black screen), then
aborts: CoreDisplay finds "capabilities with no devices". Next: AGDC attribute 0x711 (display pipeline
capabilities, 6508 bytes in/out), then scanout (copy each transaction's surface into VGA memory).

# AnathemaUSBMap: the loader's USB port map for Apple's xHCI driver

AppleUSBXHCI creates at most 15 root ports per controller, in supported-protocol order, and drops the rest
(`createPorts: ports limit reached`). A Lynx Point xHCI (8086:8c31) has 21 (15 USB2 + 6 USB3), so 5 USB3 ports and one
USB2 port never exist. Apple's driver ignores USBMap-style `ports` dictionaries (27.3 has no reader for them), but
`AppleUSBXHCIPCI::createPort` has a device-tree path. When the IOPCIDevice carries an IORegistryEntry in
`IOPCIDeviceDeviceTreeEntry`, a port is created only if a child of that entry has the port's number in
`usb-port-number`, and the child's `UsbConnector` sets the port type. Skipped ports do not count toward the 15.

- The loader (`crates/anathema-xboot/src/usbmap.rs`) picks the ports per xHCI at boot:
  - it reads the protocol caps and the ACPI `_UPC`/`_PLD` of the controller's port devices in the DSDT and SSDTs
  - it drops non-connectable ports, and over 15 it drops in this order: ports with no ACPI node, hidden ports, USB3, then USB2
  - it writes `IODeviceTree:/anathema-usb/xhci@B,D,F` with one `port@N` child per kept port
- This probe-only kext matches every xHCI (score 100000, before Apple's drivers start), sets the property when a
  node with the same `pci-location` exists, and never attaches.
- Overrides on the stick's EFI partition:
  - `\anathema\usbmap.txt` with lines like `00:14.0 1-6,9,16-21` (hex bus:dev.fn, 1-based xHCI port numbers)
  - `\anathema\no-usb-map` turns the map off
- The loader logs its decisions (`usb map 00:14.0: ...`) to the screen, COM1 and `\anathema\boot.log`. On real
  hardware it also saves the firmware's DSDT/SSDTs once to `\anathema\acpi\`.

Build: `build.sh`. The 27.3 stick build (`r273/pipeline/70-stick.sh`) builds it into the collection.
