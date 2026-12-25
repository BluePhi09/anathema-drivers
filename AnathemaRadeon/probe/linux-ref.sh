#!/bin/bash
# Referenzwerte unter Linux (CachyOS am Laptop) für den Vergleich mit AnathemaRadeonP0. Nur lesen, Ausgabe nach stdout.
# Ergebnis nicht ins Repo legen (enthält Daten des Geräts). usage: sudo tools/m27/kext/AnathemaRadeon/probe/linux-ref.sh [> ref.txt]
set -uo pipefail
for c in /sys/class/drm/card[0-9]*; do
  [ "$(cat "$c/device/vendor" 2>/dev/null)" = 0x1002 ] && [ -d "$c/device/ip_discovery" ] && break
  c=
done
[ -n "${c:-}" ] || { echo "keine AMD-GPU mit ip_discovery (amdgpu geladen?)" >&2; exit 1; }
dev=$c/device; bdf=$(basename "$(readlink -f "$dev")")
echo "== PCI $bdf $(cat "$dev/vendor" "$dev/device" "$dev/revision" "$dev/class" "$dev/subsystem_vendor" "$dev/subsystem_device" | tr '\n' ' ')"
lspci -nn -vv -s "$bdf" | grep -E "Region|Expansion ROM|Subsystem|Kernel driver"
echo "== VRAM $(( $(cat "$dev/mem_info_vram_total") >> 20 )) MiB (mem_info_vram_total; Kext: RCC_CONFIG_MEMSIZE)"
echo "== IP discovery (sysfs, die 0): (HWID) #inst major.minor.revision base0  (Kext-Zeilen: Name(HWID) die0 #inst …)"
for hw in "$dev"/ip_discovery/die/0/[0-9]*/; do   # numerische Ordner; die Namen (GC, MP0 …) sind nur Verweise darauf
  for i in "$hw"[0-9]*/; do
    printf '(%s) #%s %s.%s.%s base %s\n' "$(basename "$hw")" "$(basename "$i")" "$(cat "$i/major")" "$(cat "$i/minor")" \
      "$(cat "$i/revision")" "$(head -1 "$i/base_addr")"
  done
done | sort -t'(' -k2 -n
dri=/sys/kernel/debug/dri/$(basename "$(readlink -f "$c")" | tr -dc 0-9)
[ -d "$dri" ] || dri=/sys/kernel/debug/dri/$bdf
echo "== amdgpu_firmware_info ($dri)"; cat "$dri/amdgpu_firmware_info" 2>/dev/null || echo "(debugfs fehlt oder kein root)"
echo "== VBIOS aus ACPI VFCT (gleiche FNV-1a wie der Kext)"
python3 -I - /sys/firmware/acpi/tables/VFCT "$bdf" <<'PY'
import struct, sys
try: t = open(sys.argv[1], 'rb').read()
except OSError as e: sys.exit(f'kein VFCT: {e}')
b = sys.argv[2].split(':'); bus = int(b[1], 16); d, f = (int(x, 16) for x in b[2].split('.'))
off = struct.unpack_from('<I', t, 0x34)[0]
while off + 0x1c <= len(t):
    pb, pd, pf, v, dv, sv, sd, rev, n = struct.unpack_from('<IIIHHHHII', t, off); img = t[off + 0x1c:off + 0x1c + n]; off += 0x1c + n
    if n and (pb, pd, pf) == (bus, d, f):
        h = 2166136261
        for x in img: h = ((h ^ x) * 16777619) & 0xffffffff
        hs = img[0x48] | img[0x49] << 8
        print(f'VFCT {n} bytes, ATOM {"ok" if img[:2] == b"\x55\xaa" and img[hs + 4:hs + 8] in (b"ATOM", b"MOTA") else "INVALID"}, fnv1a 0x{h:08x}')
        break
else: print('kein Bild für dieses Gerät')
PY
echo "== Kernel-Log"; journalctl -k -b 0 --no-pager 2>/dev/null | grep -iE "amdgpu.*(vbios|discovery|ip block|firmware|psp|smu|vcn|vpe|dmub|Initialized)" | head -60
