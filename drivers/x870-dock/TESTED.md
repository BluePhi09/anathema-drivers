<!-- SPDX-License-Identifier: MIT -->
# Verification

| Environment | Observed | Outstanding |
|---|---|---|
| ASUS TUF GAMING X870-PLUS WIFI on Fedora | Read-only 0bda:8153 revision 3100 at 480 Mb/s behind two 2109:2822 hubs. Device, vendor and ECM descriptor lengths 18, 39 and 80 bytes. | No physical Anathema boot with this driver yet. |
| Host tests | Clang ASan/UBSan and GCC checks passed. All 1,096 single-bit mutations exercised. Only the string indices and the remote wake cache difference are accepted. Tests cover an unavailable, changed, configured or removed device, configuration failure, and releasing ownership once. | In-memory transport tests omit hardware timing. |
| 0.1.4 offline collection | Built the standalone extension. Also linked the same service implementation with the MIT USB map probe for a local install test. Stock and modified collections both have 109 entries with the same three existing unresolved symbols. | The downloadable operating system is an external dependency. |
| Darwin 27.3, synthetic high-speed device replay | Stock AppleUSBCDCCompositeDevice selected configuration 2. With the fallback loaded, X870EthernetMode selected configuration 2, status 0x00000000. Both runs opened the control interrupt endpoint 0x83. | No physical ASMedia controller, real VIA hubs, traffic, DHCP, hotplug or sleep/resume tested in this replay. |
| Offline protocol and input | Socket-pair tests check the 0x73 capability set, 288-byte endpoint metadata, 64-bit request IDs, alternate settings, reset and rejection of invalid input. A direct USB keyboard and ECM endpoint 0x83 opened together. | A keyboard behind one or two simulated hubs worked in the local Anthem emulator. Fedora's emulator reported that parent slot 1 was not a hub. Neither models the actual VIA chain. |
