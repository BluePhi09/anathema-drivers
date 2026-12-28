#!/usr/bin/env python3
"""radv_licences.py NVK BUILD MESA OUT TARGET: NVK's licence check (NVClean/tools/nvk/package.py) for RADV.

The files below name no licence. Looked at by hand for Mesa 26.3.1, none says it is somebody else's: Mesa's docs/license.rst puts them
under MIT. They are listed here and not in package.py, because NVK's and hasvk's builds are named after that file. A new one stops the build."""
import os
import sys

nvk, build, mesa, out, target = sys.argv[1:]
sys.path.insert(0, nvk)
sys.dont_write_bytecode = True
import package  # noqa: E402

GFX = 'gfx6 gfx7 gfx8 gfx81 gfx9 gfx940 gfx10 gfx103 gfx11 gfx115 gfx12 gfx10-rsrc gfx11-rsrc gfx12-rsrc pkt3 registers-manually-defined'
for d, names in {
    'src/amd/common': 'ac_vcn_enc_av1_default_cdf.h',  # a table of numbers
    'src/amd/registers': ' '.join(f'{g}.json' for g in GFX.split()),  # lists of registers
    'src/amd/vulkan': '00-radv-defaults.conf 01-radv-performance.conf',
    'src/util': 'box.h',
    'src/vulkan': 'runtime/bvh/vk_debug.h vulkan_api.def.in',
}.items():
    package.BY_HAND.update({f'{d}/{n}': package.MESA for n in names.split()})

plain = package.licence


def licence(path):
    """AMD's packet tables carry the line inside a JSON string, whose end is not part of the licence's name."""
    name = plain(path)
    return name.rstrip('",') if name and path.endswith('.json') else name


package.licence = licence
package.licences(build, mesa, '-', out, target)
