#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"${CXX:-clang++}" -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all tests/arc.cpp -o "$work/test"
"$work/test"
python3 - <<'PY'
import json, plistlib
from pathlib import Path
meta=json.loads(Path('driver.json').read_text())
p=plistlib.loads(Path('src/Info.plist').read_bytes())
q=p['IOKitPersonalities']['AnathemaArcProbe']
assert meta['id']==p['CFBundleIdentifier']==q['CFBundleIdentifier']
assert p['CFBundleVersion']==meta['version']
assert p['CFBundleExecutable']==q['IOClass']=='AnathemaArcProbe'
assert q['IOMatchCategory']=='IOFramebuffer'
assert set(meta['hardware'])=={'pci:8086:56a5','pci:8086:7d55'}
assert q['IOPCIPrimaryMatch'].split()==['0x56a58086','0x7d558086']
src=Path('src/ArcProbe.cpp').read_text()
off=src.index('if (!arc::allowed(wanted)) return nullptr;')
assert src.index('PE_parse_boot_argn(arc::bootSwitch') < off < src.index('OSDynamicCast(IOPCIDevice'), 'the probe must be off before it touches the card'
print('Bundle and PCI metadata passed')
PY
python3 -B - <<'PY'
import json,tempfile
from pathlib import Path
from identify import inventory
with tempfile.TemporaryDirectory() as td:
    for dev in ('56a5','7d55','56a0','ffff'):
        d=Path(td)/dev
        d.mkdir()
        resources = '0x12340000 0x1234ffff 0x200'
        if dev=='7d55':
            resources='0x200000000 0x200ffffff 0x2200\n0 0 0\n0x400000000 0x40fffffff 0x2200'
        for key,value in {'vendor':'0x8086','device':'0x'+dev,'class':'0x040300' if dev=='ffff' else '0x030000',
                          'resource':resources,'revision':'0x08'}.items():
            (d/key).write_text(value)
    rows=list(inventory(Path(td)))
    assert len(rows)==3
    mtl=next(r for r in rows if r['pci']=='8086:7d55')
    assert mtl['revision']=='0x08' and mtl['bar_bytes']=={'0':16<<20,'2':256<<20}
    assert all(r['bar_bytes']=={'0':65536} for r in rows if r!=mtl)
    assert '1234' not in json.dumps(rows)
    assert {r['pci'] for r in rows if r['family']!='outside probe scope'}==set(
        s[4:] for s in json.loads(Path('driver.json').read_text())['hardware'])
print('Linux inventory fixtures passed')
PY
