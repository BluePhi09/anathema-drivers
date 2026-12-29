<!-- SPDX-License-Identifier: MIT -->
# X870Dock 0.1.2

This experimental x86_64 driver is an optional USB Ethernet fallback and three read-only probes. The catalog offers it only for 0bda:8153. The hub and controller IDs alone do not identify an affected adapter. Test the native CDC ECM driver first. No failure of native configuration on this physical dock has been established.

| Service | Match | Behaviour |
|---|---|---|
| X870EthernetMode | 0bda:8153 rev 3100, USB 2.10 high speed | Validate the device and both configurations, request configuration 2 once and leave both interfaces to the OS CDC ECM drivers. Already configured adapters are left alone. |
| X870HubReadback | 2109:2822 rev 08d4 | Log the hub's numeric location, or zero if unavailable. |
| X870HostReadback | 0bda:8153 rev 3100 | Look for the owning host controller and repeat the PCI snapshot on an ASM4242. |
| X870PCIReadback | 1b21:2426 | Read PCI identity, status and command, power state, MSI and MSI-X enables. |

The three probes have separate matching categories and never open a device. The PCI snapshot can precede driver activation. A power state of 4 means unknown or absent. A zero valid flag means a capability read or list was invalid.

The hub and adapter probes follow up to 24 retained parents in the service plane. They stop at the first PCI function. Only an xHCI chain ending at 1b21:2426 gets a host snapshot. The driver never reads registry names, strings or network addresses. In a host line, device identifies the child (2822 or 8153). The two class flags are independent inheritance checks. AppleASMediaUSBXHCI reported both asmedia=1 and xhcipci=1. The generic controller reported asmedia=0 and xhcipci=1. A missing line cannot establish why enumeration stopped.

## When to use it

Try the stock OS first. Its CDC composite driver also selected configuration 2 in a high-speed replay. Only try the selector if both hubs enumerate and the stock path fails to select ECM. A controller startup timeout needs separate attention. The selector cannot start a USB bus, supply network firmware or implement the data path. Other USB speeds or descriptor layouts decline the match.

The descriptor comparison allows the cached remote wake bit to be clear. The replay showed wire 0xa0 and cache 0x80 in the first configuration. All other configuration bytes are checked. The device descriptor's three string indices are ignored. No serial or hardware network address is logged. No vendor requests are sent.

## Reusing the descriptor fixture

The measured numeric fields in [tests/usb_fixture.py](tests/usb_fixture.py) and [tests/fixture.h](tests/fixture.h) are available for other simulated adapters under the included MIT license. Use synthetic strings and network addresses. Expose the 18-byte device at 480 Mb/s with both the 39-byte vendor configuration and the 80-byte ECM configuration. The product revision is 0x3100. Two VIA 2109:2822 high-speed hubs precede the device on the reference machine.

## Build and test

- Run CXX=clang++ bash test.sh for the descriptor, simulated service, catalog, match category and Python 3 socket-pair tests. Set SANITIZE=0 for a compiler without ASan and UBSan. An optional absolute path to a Linux sysfs USB descriptors file checks a live capture without configuring the device.
- On a Mac with the appropriate kernel headers, run bash build.sh followed by a new absolute output directory. On Fedora, export SDK_HEADERS pointing at the kernel headers and KEXTLD pointing at anathema-kextld before running the same command. The SDK and linker are external build requirements. The output needs a collection build before it can load.
- For an offline test, give a disposable emulator a private Unix socket as a USB redirection server and attach its USB redirection device to a USB 2 port. Run python3 tests/usb_fixture.py with that socket path. The fixture implements the subset of the [USB redirection protocol](https://github.com/SPICEorg/usbredir/blob/master/usb-redirection-protocol.txt) needed to replay the 137 descriptor bytes with synthetic strings. It opens no physical USB device and has no host network. It cannot test actual packets.

## What to verify on a real boot

Keep a keyboard on another controller. Check for controller startup, two distinct VIA hub locations and the RTL8153 at 480 Mb/s. Look for the service that selected configuration 2, then AppleUSBECMControl and the data interface. A zero configuration status only establishes configuration. Verify link, DHCP, default route, DNS and reachability separately. Eject storage before testing a disconnect.

## Provenance

MIT under the included LICENSE. Original driver logic and tests use measured numeric USB descriptors and public interface definitions. The module entry glue and build conventions come from the project's MIT AnathemaUSBMap and Intel Arc driver. No SDK, vendor implementation, firmware, captured strings, packet capture or OS binaries are included.
