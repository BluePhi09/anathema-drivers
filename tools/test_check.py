import json
import tempfile
import unittest
from pathlib import Path

from check import LICENCES, check, check_all

GOOD = {"id": "org.example.wifi", "name": "Example Wi-Fi", "version": "0.4", "maker": "somebody", "about": "Connects to WPA2 networks.",
        "licence": "ISC", "macos": "26C62", "hardware": ["pci:14e4:4359", "usb:0bda:8153", "acpi:PNP0C50"]}


class Check(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.one = self.make("example-wifi")

    def make(self, folder_name, **changes):
        folder = self.root / folder_name
        (folder / "src").mkdir(parents=True)
        (folder / "src" / "main.c").write_text("int x;\n")
        (folder / "LICENSE").write_text("ISC\n")
        (folder / "TESTED.md").write_text("Not tried on a real PC.\n")
        (folder / "driver.json").write_text(json.dumps(GOOD | changes))
        return folder

    def fails(self, part, folder=None):
        faults = check(folder or self.one)
        self.assertTrue(any(part in f for f in faults), f"{part!r} not in {faults}")

    def test_a_good_one_passes(self):
        self.assertEqual(check(self.one), [])

    def test_missing_files(self):
        for name in ("driver.json", "LICENSE", "TESTED.md"):
            folder = self.make("without-" + name.split(".")[0].lower())
            (folder / name).unlink()
            self.fails(f"{name} is missing", folder)
        (self.one / "src" / "main.c").unlink()
        self.fails("src has no source")

    def test_nothing_built(self):
        for start in (b"\xcf\xfa\xed\xfe", b"\xca\xfe\xba\xbe", b"\x7fELF", b"MZ", b"PK\x03\x04", b"\x1f\x8b", b"!<arch>\n"):
            (self.one / "src" / "x.c").write_bytes(start + b"rest")
            self.fails("only source is taken")
        (self.one / "src" / "x.c").write_bytes(b"text\0firmware")
        self.fails("isn't text")
        (self.one / "src" / "x.c").unlink()
        (self.one / "Example.kext").mkdir()
        self.fails("looks like something built")

    def test_links_and_size(self):
        (self.one / "src" / "link.c").symlink_to("/etc/hosts")
        self.fails("is a link")
        (self.one / "src" / "big.c").write_text("x" * 2_000_001)
        self.fails("larger than 2 MB")

    def test_every_field(self):
        for name in GOOD:
            folder = self.make(f"no-{name}")
            (folder / "driver.json").write_text(json.dumps({k: v for k, v in GOOD.items() if k != name}))
            self.fails(f"{name} is missing", folder)
        for i, (name, bad) in enumerate([("id", "wifi"), ("version", "new"), ("about", "short"), ("macos", "27.3"), ("name", 5), ("maker", "a\nb"),
                                         ("licence", "GPL-2.0"), ("licence", ["ISC"]), ("extra", 1)]):
            self.fails(name, self.make(f"bad-{i}", **{name: bad}))

    def test_hardware_is_exact(self):
        for i, bad in enumerate([[], "pci:14e4:4359", ["pci:14e4:*"], ["pci:14E4:4359"], ["pci:14e4"], [5], ["pci:14e4:4359"] * 2]):
            self.assertTrue(check(self.make(f"hardware-{i}", hardware=bad)), bad)

    def test_broken_json(self):
        for text in ("{", "[]", '{"id": "a.b.c", "id": "d.e.f"}', "[" * 100_000):
            (self.one / "driver.json").write_text(text)
            self.fails("driver.json")

    def test_two_with_one_id(self):
        self.make("another")
        self.assertTrue(any("same id" in f for faults in check_all(self.root).values() for f in faults))

    def test_a_file_beside_the_folders(self):
        (self.root / "driver.zip").write_bytes(b"x")
        self.assertTrue(check_all(self.root)["driver.zip"])

    def test_folder_names(self):
        self.fails("folder's name", self.make("My Driver"))

    def test_no_gpl(self):
        self.assertFalse([one for one in LICENCES if "GPL" in one])


if __name__ == "__main__":
    unittest.main()
