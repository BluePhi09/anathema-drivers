#!/bin/bash
# rebuild the kext collection with AnathemaAccel appended (its folder must be the FIRST --ext), patch the IONDRV
# timing id, and put it on debian's 27 stick. usage: mkkc_ana.sh TAG
set -e
cd ~/aiyansclaude-work/kdk
TAG=$1
rm -rf ext_ana/AnathemaAccel.kext && cp -R ~/aiyansclaude-work/m27/kext/AnathemaAccel/AnathemaAccel.kext ext_ana/
T=~/aiyansclaude-work/xboot-m27/tools
python3 $T/kcbuild.py --kernel k_26B131/kdk_files/System/Library/Kernels/kernel \
  --ext $PWD/ext_ana --ext $PWD/k_25G342/kdk_files/System/Library/Extensions --ext $PWD/k_26B131/kdk_files/System/Library/Extensions \
  --prefer-last com.apple.kec.corecrypto --prefer-last com.apple.kec.Compression --prefer-last com.apple.kec.pthread --prefer-last com.apple.kec.Libm \
  --prefer-last com.apple.kec.AppleEncryptedArchive --prefer-last com.apple.kec.XrtHostedXnu --prefer-last com.apple.security.AppleImage4 \
  --override com.apple.filesystems.lifs=$PWD/ext_ovr/lifs.kext --override com.apple.iokit.CoreAnalyticsFamily=$PWD/ext_ovr/CoreAnalyticsFamily.kext --override com.apple.iokit.IOHIDFamily=$PWD/ext_ovr/IOHIDFamily.kext --override com.apple.iokit.IOGraphicsFamily=$PWD/ext_ovr/IOGraphicsFamily.kext \
  --override com.apple.iokit.IOAcceleratorFamily2=$PWD/ext_ovr/IOAcceleratorFamily2.kext --override com.apple.AppleGPUWrangler=$PWD/ext_ovr/AppleGPUWrangler.kext --override com.apple.AppleGraphicsDeviceControl=$PWD/ext_ovr/AppleGraphicsDeviceControl.kext \
  --strip com.apple.security.AppleImage4:AppleSecurityExtension --strip com.apple.kext.CoreTrust:AppleSecurityExtension \
  --codeless com.apple.driver.AppleMobileFileIntegrity --base 0xffffff8002000000 --out $PWD/xkc_$TAG.bin $(cat $T/kc-roots.txt) com.apple.iokit.IOSurface com.apple.iokit.IOAcceleratorFamily2 com.apple.AppleGPUWrangler com.apple.AppleGraphicsDeviceControl net.summyt.anathema.accel 2>&1 | grep -E 'selected|rror' || true
if [ "$(diff <(awk '{print $1, $2}' xkc_wr2.bin.map) <(awk '{print $1, $2}' xkc_$TAG.bin.map) | grep -c '^<')" != 0 ]; then echo "LAYOUT CHANGED, not deploying"; exit 1; fi
python3 -c "
d=bytearray(open('xkc_$TAG.bin','rb').read()); pat=bytes.fromhex('48b86c636564aaaaaaaa'); new=bytes.fromhex('48b86c63656400000000'); n=0
i=d.find(pat)
while i>=0: d[i:i+10]=new; n+=1; i=d.find(pat)
open('xkc_${TAG}p.bin','wb').write(d); print('timing patched',n)"
scp -q xkc_${TAG}p.bin debian-lan:m27/
ssh debian-lan "cd ~/m27 && cp xkc_${TAG}p.bin stick/xkc.bin && ./mkstick.sh stick_m27.img EC448544-7214-4858-BDD5-5065010092B7 >/dev/null && mcopy -o -i stick_m27.img /tmp/xp ::/anathema/xpatch-amd && echo stick ready"
