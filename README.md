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
