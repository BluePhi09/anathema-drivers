# The Wi-Fi backend interface (`wifi_backend.h`)

A *front end* is the macOS-facing driver (the IOService that matched the PCI device and talks to the network
stack). A *backend* drives one chip family. The Intel backend (`src/iwl/`) implements this interface for the
AX200, AX201, AX210 and AX211 families (the list is in `../../AnxWiFi80211/README.md`).
The Qualcomm backend (`src/qwx/`) implements it for the WCN6855 and QCA6390.
Two front ends use them:

* `AnathemaWiFi` (this directory): an IOEthernetController, the bring-up and fallback front end. The network to
  join comes from `net.anxwifi.*` sysctls at run time, or from boot-args (`anxwifi_ssid=...`, `anxwifi_psk=...`;
  boot-args are plain text readable by every local user, so the password one is opt-in at your own risk). It shows up as a plain
  Ethernet interface (`en1`, or `en0` when it is the only NIC). With `anxwifi_extsup=1` it runs the WPA2
  handshake itself through the external-supplicant calls below. That is a working example of the
  `kJoinExternalSupplicant` flow, verified in a boot (QEMU, emulated AX200); see `eapolTick()` in
  `AnathemaWiFi.cpp`.
* `../AnxWiFi80211` (the clean-room IO80211 front end), which plugs the same backend in so the menu bar and
  System Settings can drive scans and joins.

The header has nothing derived from Apple material. It is BSD-3-Clause.

## Model

The backend looks like a FullMAC chip: Ethernet II frames in and out, the backend does the 802.11 framing,
authentication, association and (by default) the WPA2-PSK 4-way handshake; the device does CCMP.

```
front end                                  backend
---------                                  -------
anxwifi_backend_create(owner, pci, client) -> WiFiBackend *
powerOn()                    (blocks)      firmware boot, NVM, MAC address
getCapabilities(&caps)                     MAC, bands, chip/firmware names
startScan(req)               (returns)  -> client.wifiScanResult(r) ... client.wifiScanDone(0)
join(params)                 (returns)  -> client.wifiLinkChanged(kLinkAssociating, 0)
                                        -> client.wifiLinkChanged(kLinkKeying, 0)      (WPA2)
                                        -> client.wifiLinkChanged(kLinkUp, 0)
tx(eth frame)                (never blocks)
                                        -> client.wifiRxPacket(eth frame)
disconnect(reason)                      -> client.wifiLinkChanged(kLinkDown, reason)
getLinkInfo / getStats                     BSSID, channel, RSSI, counters
powerOff()
delete backend
```

* **Threads.** Calls come from thread context. `powerOn`, `powerOff` and `setKey` may block; `startScan`, `join`,
  `disconnect` queue work for the backend's control thread and return at once; `tx` never blocks. Callbacks come
  from the backend's threads and must not call blocking backend functions.
* **External supplicant.** With `kJoinExternalSupplicant` the backend stops after association (`kLinkKeying`).
  * Pass your own RSN element in `extraIEs`; `join()` copies it.
  * The backend passes EAPOL frames (ethertype 0x888e) up through `wifiRxPacket`.
  * It sends what the front end passes to `tx`. EAPOL is allowed before the port opens, and it always goes out
    unprotected.
  * The front end installs keys with `setKey`: pairwise key index 0, group key with its key id and RSC.
  * The port opens (`kLinkUp`) once a pairwise key is set.
  * `setKey` blocks, so do not call it from inside `wifiRxPacket`. Queue the frame and run the supplicant on your
    own thread or work loop, as `AnathemaWiFi::eapolTick` does.
  * If no pairwise key arrives within 10 s of association, the backend leaves the network: it reports
    `kLinkDown` with reason 15, then `kWiFiErrTimeout`.
* **Link loss.** `wifiLinkChanged(kLinkDown, reason)` carries one of these:
  * the 802.11 reason code (> 0): deauthentication or disassociation from the AP, 3 for `disconnect` or a new
    `join`, 4 for beacon loss (8 s without a beacon, or 20 missed beacons reported by the firmware), 15 for a
    4-way handshake timeout;
  * a `kWiFiErr*` code (< 0) when a `join` failed: -2 not found, -60 timed out, -13 refused.

  The front end decides whether to rejoin. Scan results older than 6 s are not used by `join` without a fresh
  scan.
* **Power.** `powerOff()` may be called with a link up. The backend sends a deauthentication, reports
  `kLinkDown` (reason 3) to the client on the calling thread, waits for a scan or join in progress to finish,
  and stops the firmware. `powerOn()` boots it again, and the scan cache survives. Off/on cycles were verified
  in a boot (QEMU, emulated AX200).
* **TX flow control (1.3).** `tx()` never blocks; when the ring (256 frames) is full it returns `kWiFiErrBusy`.
  When the firmware's TX responses have freed room, the backend calls `wifiTxSpace()`, and the front end
  restarts its queue. The Ethernet front end returns `kIOReturnOutputStall` on Busy and calls
  `service()` on `wifiTxSpace()`. Before 1.3 nothing restarted the queue except a link change.
* **Firmware errors.** On a firmware assert (SW_ERR/HW_ERR), the backend stops without talking to the device. It
  reports `kLinkDown` with `kWiFiErrIO`, then `wifiFatalError(kWiFiErrIO)`. The front end may call `powerOn()`
  again and rejoin; the Ethernet front end does this from its work loop, giving up after 5 failed restarts in a row.
* **Station address (1.2).** `setMacAddress()` works only while not associated, with no scan or join running;
  otherwise it returns `kWiFiErrBusy`. A group address returns `kWiFiErrInval`, and all zero restores the NVM
  address. It survives power cycles. The Intel backend uses it in the MAC context (added per join), in every frame
  header and in the 4-way handshake's SPA. The front end must change the interface's own address itself: the
  Ethernet front end calls `ifnet_set_lladdr()`. It is reached through the sysctl `net.anxwifi.mac`, the boot-arg
  `anxwifi_mac=random|xx:..`, and `setHardwareAddress()` (`ifconfig en0 ether ...`).
* **Group key rekey.** With the internal supplicant, an AP's group key handshake while the link is up is answered
  by the backend. Message 2 goes out under the PTK, and the new GTK goes in at its key index. With an external
  supplicant the EAPOL comes up through `wifiRxPacket` as before. The supplicant answers through `tx()`, which
  encrypts EAPOL once the pairwise key is set, and installs the GTK with `setKey()`.
* **Stability.** Fields and methods are only ever added at the end; existing ones keep their meaning.

## Versions

| version | change |
|---------|--------|
| 1 | first version (intel team, 2026-12-13) |
| 1.1 | comments only: `extraIEs` is copied by `join()`; `wifiLinkChanged` reasons < 0 are `kWiFiErr*` (no ABI change) |
| 1.3 | `WiFiBackendClient::wifiTxSpace()` added at the end, with an empty default: room in the TX ring again after `tx()` returned `kWiFiErrBusy` |
| 1.2 | `setMacAddress(mac)` added at the end of `WiFiBackend`. The default returns `kWiFiErrUnsupported`; the Intel backend implements it (clean team request R1) |
| 1.4 | `anxwifi_backend_create()` picks the backend by PCI vendor (`src/backend_select.cpp`); `anxwifi_qwx_create()` for the Qualcomm WCN6855 and QCA6390. No change to the interface itself |
| 1.5 | `setCountry(cc)` added at the end of `WiFiBackend`: "00" (nobody knows) until a front end passes the country someone gave. The default returns `kWiFiErrUnsupported`; the MediaTek and Intel backends implement it |
| 1.6 | `WiFiBackendClient::wifiRadioBlocked(why)` added at the end, with an empty default, and `kWiFiErrRadioOff`: the machine's radio switch is off, or the card is too hot; called again with `kRadioFree` when the front end may `powerOn()`. The Intel backend calls it |
| 1.7 | `kWiFiErrSlept`, for `wifiFatalError()` only: nothing failed, the machine slept and the card has to be started again (not counted as a failed start) |
