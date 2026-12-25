#!/bin/bash
# builds AnathemaHSW.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall -Wno-deprecated-declarations -Wno-sign-conversion -Wno-implicit-int-conversion -Wno-inconsistent-missing-override -Wframe-larger-than=2048"
CXX="-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter"
for f in AnathemaHSW hgt hgt_eu hgt_parse; do clang++ $F $CXX -c $f.cpp -o $f.o; done
# the user client is NVClean's, under names of its own: both kexts can be in one collection
N="-DNVCleanGPU=HSWGpuBase -DNVCleanGPUClient=AnathemaHSWClient -DNVCleanPanic=HSWPanicUnused -DAGPU_THIS_DRIVER=AGPU_DRIVER_HASWELL -DAGPU_CONNECTIONS=8,120 -DAGPU_USER_MEMORY=0x8000000ull -DAGPU_USER_QUARTERS=3 -DAGPU_USER_ID=hswUserOf -DAGPU_LEAVES -DAGPU_UNMAP_PART -DAGPU_NO_SURFACE_FENCES -DAGPU_SURFACE_MARKS"       # hgt.h has 127 places
clang++ $F $CXX $N -Wno-unused-private-field -c gpu.cpp -o gpu.o
clang++ $F $CXX $N -c accel_hsw.cpp -o accel.o
# whether the desktop is drawn on the chip, kept from start to start: NVClean's record, in a file of its own and for this very build
BID=$(cat ./*.cpp ./*.h build.sh ../shared/intel_desk.h ../NVClean/src/kext/{gpuclient,gpusync,gpulimit,accelkeep}.cpp ../NVClean/src/kext/accelstate.h | shasum -a 256 | cut -c1-12)
R="-DACCEL_NAME=\"anathema-hsw\" -DNVC_BUILD_ID=\"$BID\""
clang++ $F $CXX $N $R $ANA_DEFS_DESK -c desk.cpp -o desk.o
clang++ $F $CXX $N $R -c ../NVClean/src/kext/accelkeep.cpp -o accelkeep.o
for f in gpuclient gpusync gpulimit surffence; do clang++ $F $CXX $N -Wno-unused-private-field -c ../NVClean/src/kext/$f.cpp -o c_$f.o; done
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic AnathemaHSW.o hgt.o hgt_eu.o hgt_parse.o gpu.o accel.o desk.o accelkeep.o c_*.o i.o k.o -o AnathemaHSW
rm -rf AnathemaHSW.kext && mkdir -p AnathemaHSW.kext/Contents/MacOS
cp Info.plist AnathemaHSW.kext/Contents/ && cp AnathemaHSW AnathemaHSW.kext/Contents/MacOS/
rm -f ./*.o AnathemaHSW
