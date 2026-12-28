# Validation

Neither GPU has booted this probe yet. A Linux PCI report confirmed the Meteor Lake ID and BAR sizes. Test addresses and console placement are synthetic.

- Fedora x86_64, GCC and Clang, AddressSanitizer and UndefinedBehaviorSanitizer. The host tests cover every 16-bit device ID, wrong vendors, audio functions, padded frames, bounds and integer overflow.
- Cross-compiled on Fedora with Clang, MacKernelSDK 3f750085caa17ec3a7880f11c11bf4f48cd6a164 and anathema-kextld.
- Offline link on an installer-v0.1.2 baseline using KDK 26C60. The original 91 identifier/version pairs remained, the probe appeared once and the three pre-existing unresolved symbols were unchanged. The kernel matched byte for byte. This was a local build with the probe added as an optional collection root.
- Still needed on each target are a native boot, a probe log, continued display output and a check that the normal framebuffer driver attached. No macOS-hosted build yet.
