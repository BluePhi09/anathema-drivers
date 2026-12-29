# SPDX-License-Identifier: MIT
"""Read the shipped files. Passive observations must not claim the USB stack."""
import json
from pathlib import Path
import plistlib
import unittest

ROOT = Path(__file__).resolve().parents[1]


class Matching(unittest.TestCase):
    def setUp(self):
        self.index = json.loads((ROOT / 'driver.json').read_text())
        self.plist = plistlib.loads((ROOT / 'src/Info.plist').read_bytes())
        self.entries = self.plist['IOKitPersonalities']

    def test_offer_only_for_the_adapter(self):
        self.assertEqual(self.index['hardware'], ['usb:0bda:8153'])
        self.assertEqual(self.index['id'], self.plist['CFBundleIdentifier'])
        self.assertEqual(self.index['version'], self.plist['CFBundleVersion'])

    def test_passive_categories(self):
        probes = {
            'X870HubReadback': ('IOUSBHostDevice', 0x2109, 0x2822, 0x08d4),
            'X870HostReadback': ('IOUSBHostDevice', 0x0bda, 0x8153, 0x3100),
            'X870PCIReadback': ('IOPCIDevice', 0x1b21, 0x2426, None),
        }
        self.assertEqual(set(self.entries), set(probes) | {'X870EthernetMode'})
        for name, (provider, vid, pid, rev) in probes.items():
            with self.subTest(probe=name):
                p = self.entries[name]
                self.assertEqual(p.get('IOMatchCategory'), name)
                self.assertEqual(p['IOProviderClass'], provider)
                self.assertEqual(p['IOClass'], name)
                self.assertEqual(p['CFBundleIdentifier'], self.index['id'])
                if rev is None:
                    self.assertEqual(int(p['IOPCIPrimaryMatch'], 16), pid << 16 | vid)
                else:
                    self.assertEqual((p['idVendor'], p['idProduct'], p['bcdDevice']), (vid, pid, rev))

    def test_only_the_selector_matches_in_the_default_category(self):
        p = self.entries['X870EthernetMode']
        self.assertNotIn('IOMatchCategory', p)
        self.assertEqual(p['IOClass'], 'X870EthernetMode')
        self.assertEqual(p['IOProviderClass'], 'IOUSBHostDevice')
        self.assertEqual((p['idVendor'], p['idProduct'], p['bcdDevice']), (0x0bda, 0x8153, 0x3100))


if __name__ == '__main__':
    unittest.main()
