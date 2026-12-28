#!/usr/bin/env python3
"""Writes gpu_names_table.h: graphics cards' names by PCI ids.

  gen_gpu_names.py MESA/include/pci_ids amdgpu.ids pci.ids > gpu_names_table.h

Intel from Mesa (MIT), AMD from libdrm's amdgpu.ids (MIT) by device and revision,
everything else in AMD and NVIDIA from the PCI ID Project's pci.ids (used under its
3-clause BSD choice): the marketing name it has in [brackets].
"""
import re
import sys

ANY = 0x100          # rev: whichever
table = {}           # (vendor << 16 | device, rev) -> name


def clean(s):
    s = re.sub(r"\((R|TM|tm)\)", "", s.replace("\u2122", "").replace("\u00ae", ""))
    s = re.sub(r"\s+", " ", s).strip()
    return s.encode("ascii").decode()


def branded(vendor, name):
    return name if name.split()[0] == vendor else vendor + " " + name


mesa, amdgpu, pciids = sys.argv[1:]
for f in ("iris", "crocus", "i915", "i830"):
    for dev, name in re.findall(r'CHIPSET\(0x(\w{4}),\s*\w+,\s*"[^"]*",\s*"([^"]*)"\)',
                                open(f"{mesa}/{f}_pci_ids.h").read()):
        table.setdefault((0x80860000 | int(dev, 16), ANY), branded("Intel", clean(name)))

vendor = None
for line in open(pciids, encoding="utf-8"):
    if line.startswith("C "):
        break
    if not line.startswith(("\t", "#")) and line.strip():
        vendor = int(line[:4], 16)
    elif line.startswith("\t") and not line.startswith("\t\t") and vendor in (0x10de, 0x1002):
        m = re.search(r"\[([^\]]*)\]\s*$", line)
        if not m or re.search(r"Audio|USB|UCSI|Bridge|SMBus|Ethernet|SATA|IDE\b|Modem|PCI|Switch|NVLink|NVSwitch", line):
            continue
        brand = "NVIDIA" if vendor == 0x10de else "AMD"
        table[(vendor << 16 | int(line[1:5], 16), ANY)] = branded(brand, clean(m.group(1)))

revs = {}
for line in open(amdgpu, encoding="utf-8"):
    m = re.match(r"([0-9A-F]{4}),\s*([0-9A-F]{2}),\s*(.+)", line.strip(), re.I)
    if m:
        revs.setdefault(int(m.group(1), 16), {})[int(m.group(2), 16)] = branded("AMD", clean(m.group(3)))
for dev, by in revs.items():
    key = 0x10020000 | dev
    if len(set(by.values())) == 1:
        table.setdefault((key, ANY), next(iter(by.values())))   # an unlisted revision too
    for rev, name in by.items():
        table[(key, rev)] = name

# cards of virtual machines
table.update({(0x1af41050, ANY): "Virtio GPU", (0x15ad0405, ANY): "VMware SVGA II",
              (0x12341111, ANY): "QEMU Standard VGA", (0x1b360100, ANY): "QXL paravirtual graphics"})

names = sorted(set(table.values()))
offset, at = {}, 0
for n in names:
    offset[n], at = at, at + len(n) + 1

print("""// Made by gen_gpu_names.py, do not edit.
//
// NVIDIA and part of AMD: the PCI ID Project's pci.ids, https://pci-ids.ucw.cz/, used under the
// 3-clause BSD license. Copyright Martin Mares and Albert Pool.
// AMD by revision: libdrm's data/amdgpu.ids (MIT). Intel: Mesa's include/pci_ids (MIT).
// The license texts are in THIRD_PARTY.md of the Anathema repository.
#ifndef ANATHEMA_GPU_NAMES_TABLE_H
#define ANATHEMA_GPU_NAMES_TABLE_H
#include <stdint.h>
struct AnGPUName { uint32_t id; uint16_t rev; uint32_t name; };     // sorted by id, then rev""")
print("static const char anGPUNameText[] =")
for n in names:
    print('    "%s\\0"' % n.replace("\\", "\\\\").replace('"', '\\"'))
print("    ;\nstatic const AnGPUName anGPUNames[] = {")
for (i, rev), n in sorted(table.items()):
    print("    {0x%08x, 0x%x, %d}," % (i, rev, offset[n]))
print("};\n#endif")
