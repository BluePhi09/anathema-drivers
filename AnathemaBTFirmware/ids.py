#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The USB ids in Info.plist. ids.py makes Info.plist anew; ids.py list prints them (for crates/anathema-core/data/firmware.json).
Intel's, Realtek's and Qualcomm's from the tables in FreeBSD's usr.sbin/bluetooth: iwmbtfw/main.c, rtlbtfw/main.c and ath3kfw/main.c."""
import os, plistlib, sys

INTEL = {'7260': [0x07dc, 0x0a2a, 0x0aa7], '8260': [0x0a2b, 0x0aaa, 0x0025, 0x0026, 0x0029], '9260': [0x0032, 0x0033, 0x0035, 0x0036]}
REALTEK = {
    0x0489: [0xe085, 0xe08b, 0xe122, 0xe123, 0xe125, 0xe130], 0x04c5: [0x161f, 0x165c, 0x1675], 0x04ca: [0x4005, 0x4006, 0x4007],
    0x04f2: [0xb49f], 0x0930: [0x021d], 0x0b05: [0x17dc, 0x185c, 0x18ef, 0x190e], 0x0cb5: [0xc547], 0x0cb8: [0xc549, 0xc558, 0xc559],
    0x1358: [0xc123], 0x13d3: [0x3394, 0x3410, 0x3414, 0x3416, 0x3458, 0x3459, 0x3461, 0x3462, 0x3494, 0x3526, 0x3529, 0x3548, 0x3549, 0x3553,
    0x3555, 0x3570, 0x3571, 0x3572, 0x3586, 0x3587, 0x3591, 0x3592, 0x3600, 0x3612, 0x3616, 0x3617], 0x2357: [0x0604], 0x2550: [0x8761],
    0x2b89: [0x8761], 0x2c4e: [0x0115], 0x2ff8: [0x3051, 0xb011], 0x6655: [0x8771], 0x7392: [0xa611, 0xc611]}
ID = 'net.summyt.anathema.btfirmware'

# usb.ids 2026.12.25 (GPL-2+ or BSD-3-Clause) and FreeBSD's ng_ubt.c (BSD-2-Clause); MediaTek's own vendor number goes by the Bluetooth class
MEDIATEK = {'0489:e0c8': 'MT7921', '0489:e0cd': 'MT7921 or MT7922', '0489:e0d8': 'MT7922', '0489:e0f1': 'MT7921 or MT7922', '0489:e111': 'MT7925', '04ca:3802': 'MT7921',
            '13d3:3602': 'MT7925', '13d3:3604': 'MT7925', '13d3:3622': 'MT7921 or MT7922'}


# FreeBSD, usr.sbin/bluetooth/ath3kfw/main.c, ath3k_list, in its order; all of them marked as AR3012 there. 0489:e036 and e03c are its
# "AR5BBU22 with sflash". One each, never by the class: other Qualcomm chips take their firmware in another way
QUALCOMM = {0x0489: [0xe04e, 0xe04d, 0xe056, 0xe057, 0xe05f, 0xe036, 0xe03c], 0x04c5: [0x1330], 0x04ca: [0x3004, 0x3005, 0x3006, 0x3008, 0x300b],
    0x0930: [0x0219, 0x0220], 0x0b05: [0x17d0], 0x0cf3: [0x0036, 0x3004, 0x3005, 0x3008, 0x311d, 0x311e, 0x311f, 0x3121, 0x817a, 0xe004, 0xe005,
    0xe006, 0xe003], 0x13d3: [0x3362, 0x3375, 0x3393, 0x3402]}


def plist():
    def row(**k):
        return {'CFBundleIdentifier': ID, 'IOClass': 'AnathemaBTFirmware', 'IOProviderClass': 'IOUSBHostDevice', 'IOProbeScore': 200000, **k}
    p = {}

    # One row for all ids of a vendor: a row costs 450 bytes of the collection's description of its kexts, and that has fixed room (512 KB in older linkers;
    # full = no collection at all). One row an id were 88 rows
    def rows(maker, table, **k):
        for v, ids in sorted(table.items()):
            assert len(ids) == len(set(ids))
            p[f'{maker} {v:04x}'] = row(idVendor=v, idProductArray=ids, **k)
    mtk = {}
    for i in MEDIATEK:
        mtk.setdefault(int(i[:4], 16), []).append(int(i[5:], 16))
    rows('Intel', {0x8087: sorted(sum(INTEL.values(), []))})
    rows('Realtek', REALTEK)
    rows('MediaTek', mtk, AnathemaMediaTek=True)
    rows('Qualcomm', QUALCOMM, AnathemaQualcomm=True)
    p['Realtek and MediaTek Bluetooth class'] = row(bDeviceClass=0xe0, bDeviceSubClass=1, bDeviceProtocol=1, AnathemaOwnIdsOnly=True)
    # a row with idVendor and a class is never matched (26C62), so probe() looks at the vendor
    p['MediaTek, class told by the interfaces'] = row(bDeviceClass=0xef, bDeviceSubClass=2, bDeviceProtocol=1, AnathemaLookInside=True)
    lib = {'com.apple.iokit.IOUSBHostFamily': '1.0.1'}
    lib.update({'com.apple.kpi.' + k: '9.0' for k in ('bsd', 'iokit', 'libkern', 'mach', 'unsupported')})
    return {'CFBundleDevelopmentRegion': 'en', 'CFBundleExecutable': 'AnathemaBTFirmware', 'CFBundleIdentifier': ID, 'CFBundleInfoDictionaryVersion': '6.0',
            'CFBundleName': 'AnathemaBTFirmware', 'CFBundlePackageType': 'KEXT', 'CFBundleShortVersionString': '1.5.3', 'CFBundleVersion': '1.5.3',
            'IOKitPersonalities': p, 'OSBundleLibraries': lib, 'OSBundleRequired': 'Root'}


if __name__ == '__main__':
    if sys.argv[1:] == ['list']:
        for k, v in INTEL.items():
            print(k, *(f'8087:{i:04x}' for i in v))
        print('mediatek 0e8d:0000-ffff', *MEDIATEK)
        print('qualcomm', *(f'{v:04x}:{i:04x}' for v, l in QUALCOMM.items() for i in l))
        print('realtek 0bda:0000-ffff', *(f'{v:04x}:{i:04x}' for v, l in sorted(REALTEK.items()) for i in l))
    else:
        with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'Info.plist'), 'wb') as f:
            plistlib.dump(plist(), f)
