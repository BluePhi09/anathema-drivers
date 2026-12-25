#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Reads, and only reads, the registers AnathemaRadeon's display guard reads (xkpi_guard.c), on Linux: DCN 3.5's
# pipes (HUBP0-3, OTG0-3) and MMHUB 3.3's FB location and apertures of the Radeon 860M (1002:1114). For the Linux
# check of the P1a stages before they run under macOS: before amdgpu loads, through the PCI resource file
# (mmap read-only); with amdgpu loaded, through amdgpu's debugfs register file. Nothing is written to the GPU.
#   sudo python3 scanout.py learn          (amdgpu loaded, a normal boot) stores the register bases in bases.json
#   sudo python3 scanout.py read [TAG]     prints the registers (key=value lines); before or after amdgpu loads
#   python3 scanout.py diff A.txt B.txt    what changed between two reads
#   python3 scanout.py selftest            checks the decoding against known values
import glob, json, mmap, os, struct, sys

HERE = os.path.dirname(os.path.abspath(sys.argv[0]))
BASES = os.path.join(HERE, 'bases.json')
DMU_HWID, MMHUB_HWID = 271, 34

# DCN 3.5 (dcn_3_5_0_offset.h, all in segment 2) and MMHUB 3.3 (mmhub_3_3_0_offset.h, segment 1), dword offsets
PIPES = [
    dict(cntl=0x05f3, config=0x05e5, viewport=0x05ea, pitch=0x0607, addr=0x060a, addr_hi=0x060b, otg=0x1b43),
    dict(cntl=0x06cf, config=0x06c1, viewport=0x06c6, pitch=0x06e3, addr=0x06e6, addr_hi=0x06e7, otg=0x1bc3),
    dict(cntl=0x07ab, config=0x079d, viewport=0x07a2, pitch=0x07bf, addr=0x07c2, addr_hi=0x07c3, otg=0x1c43),
    dict(cntl=0x0887, config=0x0879, viewport=0x087e, pitch=0x089b, addr=0x089e, addr_hi=0x089f, otg=0x1cc3),
]
MMHUB = [('FB_LOCATION_BASE', 0x09ec), ('FB_LOCATION_TOP', 0x09ed), ('FB_OFFSET', 0x09d7), ('AGP_BASE', 0x09f0),
         ('AGP_BOT', 0x09ef), ('AGP_TOP', 0x09ee), ('SYSTEM_APERTURE_LOW', 0x09f1), ('SYSTEM_APERTURE_HIGH', 0x09f2)]


def device():
    for d in glob.glob('/sys/bus/pci/devices/*'):
        try:
            if open(d + '/vendor').read().strip() == '0x1002' and open(d + '/device').read().strip() in ('0x1114', '0x150e'):
                return d
        except OSError:
            pass
    sys.exit('no 1002:1114 or 1002:150e on this machine')


def bound(dev):
    return os.path.basename(os.path.realpath(dev + '/driver')) == 'amdgpu' if os.path.exists(dev + '/driver') else False


class Reader:
    """dword reads at dword offset off: resource5 when amdgpu is not bound, amdgpu's debugfs when it is"""

    def __init__(self, dev):
        self.how = None
        if bound(dev):
            for f in glob.glob('/sys/kernel/debug/dri/*/amdgpu_regs'):
                n = os.path.basename(os.path.dirname(f))
                name = os.path.join(os.path.dirname(f), 'name')
                if os.path.exists(name) and os.path.basename(dev) in open(name).read():
                    self.fd, self.how = os.open(f, os.O_RDONLY), 'debugfs'
                    break
            if self.how is None:
                sys.exit('amdgpu is loaded but its debugfs amdgpu_regs was not found (mount -t debugfs none /sys/kernel/debug)')
        else:
            fd = os.open(dev + '/resource5', os.O_RDONLY)
            self.size = os.fstat(fd).st_size
            self.map, self.how = mmap.mmap(fd, self.size, mmap.MAP_SHARED, mmap.PROT_READ), 'resource5'

    def rd(self, off):
        if self.how == 'debugfs':
            return struct.unpack('<I', os.pread(self.fd, 4, off * 4))[0]
        if (off + 1) * 4 > self.size:
            raise SystemExit(f'register {off:#x} beyond BAR5')
        return struct.unpack('<I', self.map[off * 4:off * 4 + 4])[0]


def decode(raw):
    """raw register values of one pipe -> the fields the guard uses (masks from dcn_3_5_0_sh_mask.h)"""
    return dict(otg_enabled=raw['otg'] & 1, hubp_blank=raw['cntl'] & 1, format=raw['config'] & 0x7f,
                width=raw['viewport'] & 0x3fff, height=(raw['viewport'] >> 16) & 0x3fff,
                pitch=(raw['pitch'] & 0x3fff) + 1,	# the register holds pitch - 1 (DC: surface_pitch - 1)
                addr=(raw['addr_hi'] & 0xffff) << 32 | raw['addr'])


def learn():
    dev = device()
    if not bound(dev):
        sys.exit('learn needs amdgpu loaded (a normal boot)')
    bases = {}
    for key, hwid in (('dcn', DMU_HWID), ('mmhub', MMHUB_HWID)):
        f = glob.glob(f'{dev}/ip_discovery/die/0/{hwid}/0/base_addr')
        if not f:
            sys.exit(f'{dev}/ip_discovery/die/0/{hwid}/0/base_addr missing')
        bases[key] = [int(x, 16) for x in open(f[0]).read().split()]
    json.dump(bases, open(BASES, 'w'), indent=1)
    print(f'bases stored in {BASES}: dcn segment 2 = {bases["dcn"][2]:#x}, mmhub segment 1 = {bases["mmhub"][1]:#x}')


def read(tag):
    dev = device()
    try:
        bases = json.load(open(BASES))
    except OSError:
        sys.exit(f'{BASES} missing: run "scanout.py learn" once in a normal boot')
    dcn, mm = bases['dcn'][2], bases['mmhub'][1]
    r = Reader(dev)
    print(f'tag={tag} via={r.how} amdgpu_bound={int(bound(dev))}')
    for i, p in enumerate(PIPES):
        raw = {k: r.rd(dcn + v) for k, v in p.items()}
        d = decode(raw)
        print(f'pipe{i} ' + ' '.join(f'{k}={v:#x}' if k == 'addr' else f'{k}={v}' for k, v in d.items()))
    for name, off in MMHUB:
        print(f'mmhub {name}={r.rd(mm + off):#x}')


def diff(a, b):
    la = [l for l in open(a).read().splitlines() if not l.startswith('tag=')]
    lb = [l for l in open(b).read().splitlines() if not l.startswith('tag=')]
    changed = [(x, y) for x, y in zip(la, lb) if x != y]
    print('scanout unchanged' if not any(x.startswith('pipe') for x, _ in changed) else 'SCANOUT CHANGED')
    for x, y in changed:
        print(f'- {x}\n+ {y}')


def selftest():
    # pipe 0 of a 2880x1800 ARGB8888 picture at MC 0x80_0000_0000, OTG on, not blanked
    raw = dict(otg=0x1, cntl=0x0, config=8, viewport=1800 << 16 | 2880, pitch=2879, addr=0x0, addr_hi=0x80)
    d = decode(raw)
    assert d == dict(otg_enabled=1, hubp_blank=0, format=8, width=2880, height=1800, pitch=2880, addr=0x8000000000), d
    assert decode(dict(raw, cntl=1, otg=0))['hubp_blank'] == 1
    print('scanout.py selftest ok')


if __name__ == '__main__':
    cmd = sys.argv[1] if len(sys.argv) > 1 else ''
    if cmd == 'learn':
        learn()
    elif cmd == 'read':
        read(sys.argv[2] if len(sys.argv) > 2 else '-')
    elif cmd == 'diff' and len(sys.argv) == 4:
        diff(sys.argv[2], sys.argv[3])
    elif cmd == 'selftest':
        selftest()
    else:
        sys.exit(__doc__ or 'usage: scanout.py learn | read [TAG] | diff A B | selftest')
