// Made by gen_gpu_names.py, do not edit.
//
// NVIDIA and part of AMD: the PCI ID Project's pci.ids, https://pci-ids.ucw.cz/, used under the
// 3-clause BSD license. Copyright Martin Mares and Albert Pool.
// AMD by revision: libdrm's data/amdgpu.ids (MIT). Intel: Mesa's include/pci_ids (MIT).
// The license texts are in THIRD_PARTY.md of the Anathema repository.
#ifndef ANATHEMA_GPU_NAMES_TABLE_H
#define ANATHEMA_GPU_NAMES_TABLE_H
#include <stdint.h>
struct AnGPUName { uint32_t id; uint16_t rev; uint32_t name; };     // sorted by id, then rev
static const char anGPUNameText[] =
    "AMD 3D Rage I/II\0"
    "AMD 3D Rage II+ DVD\0"
    "AMD 3D Rage IIC AGP\0"
    "AMD 3D Rage LT PRO AGP\0"
    "AMD 3D Rage PRO AGP 1X\0"
    "AMD 3D Rage PRO AGP 2X\0"
    "AMD ATI FirePro (FireGL) Graphics Adapter\0"
    "AMD ATI FirePro V (FireGL V) Graphics Adapter\0"
    "AMD ATI FirePro W5000\0"
    "AMD All-In-Wonder Radeon 8500 DV\0"
    "AMD All-In-Wonder X800 GT\0"
    "AMD BC-250\0"
    "AMD Custom GPU 0405\0"
    "AMD Custom GPU 0932\0"
    "AMD Embedded Radeon E9170 Series\0"
    "AMD Embedded Radeon E9171\0"
    "AMD FireGL 8800\0"
    "AMD FireGL T2\0"
    "AMD FireGL V3100\0"
    "AMD FireGL V3200\0"
    "AMD FireGL V3300\0"
    "AMD FireGL V3350\0"
    "AMD FireGL V3400\0"
    "AMD FireGL V3600\0"
    "AMD FireGL V5000\0"
    "AMD FireGL V5100\0"
    "AMD FireGL V5600\0"
    "AMD FireGL V7100\0"
    "AMD FireGL V7200\0"
    "AMD FireGL V7200 / Barco MXTR-5100\0"
    "AMD FireGL V7300\0"
    "AMD FireGL V7350\0"
    "AMD FireGL V7600\0"
    "AMD FireGL V7700\0"
    "AMD FireGL V8600\0"
    "AMD FireGL V8650\0"
    "AMD FireGL X1\0"
    "AMD FireGL X2 AGP Pro\0"
    "AMD FireGL X3-256\0"
    "AMD FireGL Z1\0"
    "AMD FireMV 2200\0"
    "AMD FireMV 2250\0"
    "AMD FireMV 2400\0"
    "AMD FirePro 2260\0"
    "AMD FirePro 2270\0"
    "AMD FirePro 2450\0"
    "AMD FirePro 2460\0"
    "AMD FirePro A300\0"
    "AMD FirePro A320\0"
    "AMD FirePro M4000\0"
    "AMD FirePro M6100\0"
    "AMD FirePro M7740\0"
    "AMD FirePro M7750\0"
    "AMD FirePro RG220\0"
    "AMD FirePro S7100X\0"
    "AMD FirePro S7150\0"
    "AMD FirePro S7150V\0"
    "AMD FirePro S9300 x2\0"
    "AMD FirePro Series\0"
    "AMD FirePro Series Graphics Adapter\0"
    "AMD FirePro V3700\0"
    "AMD FirePro V3750\0"
    "AMD FirePro V3800\0"
    "AMD FirePro V3900\0"
    "AMD FirePro V4800\0"
    "AMD FirePro V4900\0"
    "AMD FirePro V5700\0"
    "AMD FirePro V5800\0"
    "AMD FirePro V5900\0"
    "AMD FirePro V7750\0"
    "AMD FirePro V7760\0"
    "AMD FirePro V7800\0"
    "AMD FirePro V7900\0"
    "AMD FirePro V8700\0"
    "AMD FirePro V8750\0"
    "AMD FirePro V8800\0"
    "AMD FirePro V9800\0"
    "AMD FirePro W2100\0"
    "AMD FirePro W2100 / Barco MXRT 2600\0"
    "AMD FirePro W4100\0"
    "AMD FirePro W5000\0"
    "AMD FirePro W5100\0"
    "AMD FirePro W5100 / Barco MXRT-5600\0"
    "AMD FirePro W600\0"
    "AMD FirePro W7000\0"
    "AMD FirePro W7100\0"
    "AMD FirePro W7100 / Barco MXRT-7600\0"
    "AMD FirePro W8000\0"
    "AMD FirePro W8100\0"
    "AMD FirePro W9000\0"
    "AMD FirePro W9100\0"
    "AMD FireStream 9170\0"
    "AMD FireStream 9250\0"
    "AMD FireStream 9270\0"
    "AMD FireStream 9350\0"
    "AMD FireStream 9370\0"
    "AMD Graphics Xpression\0"
    "AMD Instinct MI100\0"
    "AMD Instinct MI210\0"
    "AMD Instinct MI25 MxGPU/MI25x2 MxGPU/V340 MxGPU/V340L MxGPU\0"
    "AMD Instinct MI25/MI25x2/V340/V320\0"
    "AMD Instinct MI250X\0"
    "AMD Instinct MI250X / MI250\0"
    "AMD Instinct MI250X/MI250\0"
    "AMD Instinct MI300A\0"
    "AMD Instinct MI300X\0"
    "AMD Instinct MI300X HF\0"
    "AMD Instinct MI300X VF\0"
    "AMD Instinct MI308X\0"
    "AMD Instinct MI308X HF\0"
    "AMD Instinct MI325X\0"
    "AMD Instinct MI325X VF\0"
    "AMD Instinct MI350P\0"
    "AMD Instinct MI350X\0"
    "AMD Instinct MI350X VF\0"
    "AMD Instinct MI355X\0"
    "AMD Instinct MI355X VF\0"
    "AMD Instinct MI60 / MI50\0"
    "AMD Mach64 ET\0"
    "AMD Mach64 LT\0"
    "AMD Mach64 VT3\0"
    "AMD Mobility FireGL 7800\0"
    "AMD Mobility FireGL 9000/Radeon 9000\0"
    "AMD Mobility FireGL T2\0"
    "AMD Mobility FireGL V3100\0"
    "AMD Mobility FireGL V3200\0"
    "AMD Mobility FireGL V5000\0"
    "AMD Mobility FireGL V5100\0"
    "AMD Mobility FireGL V5200\0"
    "AMD Mobility FireGL V5250\0"
    "AMD Mobility FireGL V5700\0"
    "AMD Mobility FireGL V5725\0"
    "AMD Mobility IGP 320M\0"
    "AMD Mobility Radeon 7000 IGP\0"
    "AMD Mobility Radeon 7500\0"
    "AMD Mobility Radeon 9000 IGP\0"
    "AMD Mobility Radeon 9100 IGP\0"
    "AMD Mobility Radeon 9200 AGP\0"
    "AMD Mobility Radeon 9500/9700 SE\0"
    "AMD Mobility Radeon 9550\0"
    "AMD Mobility Radeon 9600 (PRO) / 9700\0"
    "AMD Mobility Radeon 9800\0"
    "AMD Mobility Radeon HD 2300\0"
    "AMD Mobility Radeon HD 2400\0"
    "AMD Mobility Radeon HD 2400 XT\0"
    "AMD Mobility Radeon HD 2600\0"
    "AMD Mobility Radeon HD 2600 XT\0"
    "AMD Mobility Radeon HD 2600 XT/2700\0"
    "AMD Mobility Radeon HD 3100\0"
    "AMD Mobility Radeon HD 3200\0"
    "AMD Mobility Radeon HD 3410/3430\0"
    "AMD Mobility Radeon HD 3450/3470\0"
    "AMD Mobility Radeon HD 3650\0"
    "AMD Mobility Radeon HD 3670\0"
    "AMD Mobility Radeon HD 3850\0"
    "AMD Mobility Radeon HD 3850 X2\0"
    "AMD Mobility Radeon HD 3870\0"
    "AMD Mobility Radeon HD 3870 X2\0"
    "AMD Mobility Radeon HD 4100\0"
    "AMD Mobility Radeon HD 4225/4250\0"
    "AMD Mobility Radeon HD 4330\0"
    "AMD Mobility Radeon HD 4330/4350/4550\0"
    "AMD Mobility Radeon HD 4350/4550/530v/540v/545v / FirePro RG220\0"
    "AMD Mobility Radeon HD 4530/4570/5145/530v/540v/545v\0"
    "AMD Mobility Radeon HD 4650/5165\0"
    "AMD Mobility Radeon HD 4670\0"
    "AMD Mobility Radeon HD 4830\0"
    "AMD Mobility Radeon HD 4850\0"
    "AMD Mobility Radeon HD 4850 X2\0"
    "AMD Mobility Radeon HD 4860\0"
    "AMD Mobility Radeon HD 4870\0"
    "AMD Mobility Radeon HD 5430\0"
    "AMD Mobility Radeon HD 5430/5450/5470\0"
    "AMD Mobility Radeon HD 5570/6550A\0"
    "AMD Mobility Radeon HD 5650/5750 / 6530M/6550M\0"
    "AMD Mobility Radeon HD 5730 / 6570M\0"
    "AMD Mobility Radeon HD 5850\0"
    "AMD Mobility Radeon HD 5870\0"
    "AMD Mobility Radeon X1300\0"
    "AMD Mobility Radeon X1350\0"
    "AMD Mobility Radeon X1400\0"
    "AMD Mobility Radeon X1450\0"
    "AMD Mobility Radeon X1600\0"
    "AMD Mobility Radeon X1700\0"
    "AMD Mobility Radeon X1700/X2500\0"
    "AMD Mobility Radeon X1800\0"
    "AMD Mobility Radeon X1800 XT\0"
    "AMD Mobility Radeon X2300\0"
    "AMD Mobility Radeon X2300 HD\0"
    "AMD Mobility Radeon X300\0"
    "AMD Mobility Radeon X600\0"
    "AMD Mobility Radeon X600 SE\0"
    "AMD Mobility Radeon X700\0"
    "AMD Mobility Radeon X700 XL\0"
    "AMD Mobility Radeon X800\0"
    "AMD Mobility Radeon X800 XT\0"
    "AMD Mobility Radeon Xpress 200\0"
    "AMD Mobility Radeon Xpress 200M\0"
    "AMD PlayStation 4\0"
    "AMD PlayStation 4 Pro\0"
    "AMD PlayStation 4 Slim\0"
    "AMD PlayStation 5 APU\0"
    "AMD Polaris10\0"
    "AMD Polaris11\0"
    "AMD Radeon 2100\0"
    "AMD Radeon 3000\0"
    "AMD Radeon 3100\0"
    "AMD Radeon 500 Series\0"
    "AMD Radeon 530 Series\0"
    "AMD Radeon 540\0"
    "AMD Radeon 540 Series\0"
    "AMD Radeon 540/540X/550/550X / RX 540X/550/550X\0"
    "AMD Radeon 540X Series\0"
    "AMD Radeon 540X/550X/630 / RX 640 / E9171 MCM\0"
    "AMD Radeon 550 Series\0"
    "AMD Radeon 550X Series\0"
    "AMD Radeon 610M\0"
    "AMD Radeon 6550S\0"
    "AMD Radeon 660M\0"
    "AMD Radeon 660M / 680M\0"
    "AMD Radeon 680M\0"
    "AMD Radeon 7000 / Radeon VE\0"
    "AMD Radeon 7200 / All-In-Wonder Radeon\0"
    "AMD Radeon 740M / 760M / 780M Graphics\0"
    "AMD Radeon 740M Graphics\0"
    "AMD Radeon 7500/7500 LE\0"
    "AMD Radeon 760M / 780M Graphics\0"
    "AMD Radeon 760M Graphics\0"
    "AMD Radeon 7700M Series\0"
    "AMD Radeon 7800M Series\0"
    "AMD Radeon 780M Graphics\0"
    "AMD Radeon 8040S Graphics\0"
    "AMD Radeon 8050S Graphics\0"
    "AMD Radeon 8060S Graphics\0"
    "AMD Radeon 820M / 840M Graphics\0"
    "AMD Radeon 820M Graphics\0"
    "AMD Radeon 840M / 860M Graphics\0"
    "AMD Radeon 840M Graphics\0"
    "AMD Radeon 8500/8500 LE\0"
    "AMD Radeon 860M Graphics\0"
    "AMD Radeon 880M / 890M\0"
    "AMD Radeon 880M Graphics\0"
    "AMD Radeon 890M Graphics\0"
    "AMD Radeon 9000 Series\0"
    "AMD Radeon 9100\0"
    "AMD Radeon 9100 IGP\0"
    "AMD Radeon 9100 PRO/XT IGP\0"
    "AMD Radeon 9200\0"
    "AMD Radeon 9200 PRO / 9250\0"
    "AMD Radeon 9200 SE\0"
    "AMD Radeon 9500\0"
    "AMD Radeon 9500 PRO/9700\0"
    "AMD Radeon 9550\0"
    "AMD Radeon 9550/9600/X1050 Series\0"
    "AMD Radeon 9600\0"
    "AMD Radeon 9600 Series\0"
    "AMD Radeon 9600 TX\0"
    "AMD Radeon 9600/X1050 Series\0"
    "AMD Radeon 9700 PRO\0"
    "AMD Radeon 9700/9700 PRO\0"
    "AMD Radeon 9800\0"
    "AMD Radeon 9800 Series\0"
    "AMD Radeon 9800 XXL/XT\0"
    "AMD Radeon 9800/9800 SE\0"
    "AMD Radeon AI PRO R9600D\0"
    "AMD Radeon AI PRO R9700\0"
    "AMD Radeon APU XX-2200M with R2 Graphics\0"
    "AMD Radeon E1 Graphics\0"
    "AMD Radeon E2400\0"
    "AMD Radeon E4690\0"
    "AMD Radeon E6460\0"
    "AMD Radeon E6760\0"
    "AMD Radeon E8860\0"
    "AMD Radeon E9260 Graphics\0"
    "AMD Radeon E9390 Graphics\0"
    "AMD Radeon E9550\0"
    "AMD Radeon E9560 / E9565 Graphics\0"
    "AMD Radeon FirePro W8100\0"
    "AMD Radeon FirePro W9100\0"
    "AMD Radeon Graphics\0"
    "AMD Radeon Graphics / Radeon 8050S Graphics / Radeon 8060S Graphics\0"
    "AMD Radeon HD 2350\0"
    "AMD Radeon HD 2400 LE\0"
    "AMD Radeon HD 2400 PRO\0"
    "AMD Radeon HD 2400 PRO AGP\0"
    "AMD Radeon HD 2400 PRO/XT\0"
    "AMD Radeon HD 2600 PRO\0"
    "AMD Radeon HD 2600 PRO AGP\0"
    "AMD Radeon HD 2600 X2\0"
    "AMD Radeon HD 2600 XT\0"
    "AMD Radeon HD 2600 XT AGP\0"
    "AMD Radeon HD 2900 GT\0"
    "AMD Radeon HD 2900 PRO\0"
    "AMD Radeon HD 2900 PRO/XT\0"
    "AMD Radeon HD 2900 XT\0"
    "AMD Radeon HD 3200\0"
    "AMD Radeon HD 3300\0"
    "AMD Radeon HD 3450\0"
    "AMD Radeon HD 3450 AGP\0"
    "AMD Radeon HD 3470\0"
    "AMD Radeon HD 3650 AGP\0"
    "AMD Radeon HD 3650/3750/4570/4580\0"
    "AMD Radeon HD 3690/3850\0"
    "AMD Radeon HD 3830\0"
    "AMD Radeon HD 3850 AGP\0"
    "AMD Radeon HD 3850 X2\0"
    "AMD Radeon HD 3870\0"
    "AMD Radeon HD 3870 X2\0"
    "AMD Radeon HD 4200\0"
    "AMD Radeon HD 4250\0"
    "AMD Radeon HD 4290\0"
    "AMD Radeon HD 4350/4550\0"
    "AMD Radeon HD 4550\0"
    "AMD Radeon HD 4600 AGP Series\0"
    "AMD Radeon HD 4650\0"
    "AMD Radeon HD 4670\0"
    "AMD Radeon HD 4710\0"
    "AMD Radeon HD 4750\0"
    "AMD Radeon HD 4770\0"
    "AMD Radeon HD 4830\0"
    "AMD Radeon HD 4850\0"
    "AMD Radeon HD 4850 X2\0"
    "AMD Radeon HD 4860\0"
    "AMD Radeon HD 4870\0"
    "AMD Radeon HD 4870 X2\0"
    "AMD Radeon HD 4890\0"
    "AMD Radeon HD 5000/6000/7350/8350 Series\0"
    "AMD Radeon HD 5550/5570/5630/6390/6490/7570\0"
    "AMD Radeon HD 5550/5570/5630/6510/6610/7570\0"
    "AMD Radeon HD 5570/6510/7510/8510\0"
    "AMD Radeon HD 5670 640SP Edition\0"
    "AMD Radeon HD 5670/5690/5730\0"
    "AMD Radeon HD 5750\0"
    "AMD Radeon HD 5770\0"
    "AMD Radeon HD 5830\0"
    "AMD Radeon HD 5850\0"
    "AMD Radeon HD 5870\0"
    "AMD Radeon HD 5970\0"
    "AMD Radeon HD 6250\0"
    "AMD Radeon HD 6290\0"
    "AMD Radeon HD 6310\0"
    "AMD Radeon HD 6320\0"
    "AMD Radeon HD 6330M\0"
    "AMD Radeon HD 6370D\0"
    "AMD Radeon HD 6370M/7370M\0"
    "AMD Radeon HD 6380G\0"
    "AMD Radeon HD 6400M Series\0"
    "AMD Radeon HD 6400M/7400M Series\0"
    "AMD Radeon HD 6410D\0"
    "AMD Radeon HD 6430M\0"
    "AMD Radeon HD 6450/7450/8450 / R5 230 OEM\0"
    "AMD Radeon HD 6450A/7450A\0"
    "AMD Radeon HD 6480G\0"
    "AMD Radeon HD 6520G\0"
    "AMD Radeon HD 6530D\0"
    "AMD Radeon HD 6550D\0"
    "AMD Radeon HD 6550M\0"
    "AMD Radeon HD 6570/7570/8550 / R5 230\0"
    "AMD Radeon HD 6610M/7610M\0"
    "AMD Radeon HD 6620G\0"
    "AMD Radeon HD 6630M/6650M/6750M/7670M/7690M\0"
    "AMD Radeon HD 6650A/7650A\0"
    "AMD Radeon HD 6670/7670\0"
    "AMD Radeon HD 6730M/6770M/7690M XT\0"
    "AMD Radeon HD 6750\0"
    "AMD Radeon HD 6770\0"
    "AMD Radeon HD 6790\0"
    "AMD Radeon HD 6800 Series\0"
    "AMD Radeon HD 6850\0"
    "AMD Radeon HD 6850M/6870M\0"
    "AMD Radeon HD 6870\0"
    "AMD Radeon HD 6930\0"
    "AMD Radeon HD 6950\0"
    "AMD Radeon HD 6970\0"
    "AMD Radeon HD 6970M/6990M\0"
    "AMD Radeon HD 6990\0"
    "AMD Radeon HD 7000M Series\0"
    "AMD Radeon HD 7290\0"
    "AMD Radeon HD 7300 Series\0"
    "AMD Radeon HD 7310\0"
    "AMD Radeon HD 7340\0"
    "AMD Radeon HD 7350/8350 / R5 220\0"
    "AMD Radeon HD 7400G\0"
    "AMD Radeon HD 7420G\0"
    "AMD Radeon HD 7450\0"
    "AMD Radeon HD 7450A\0"
    "AMD Radeon HD 7470/8470 / R5 235/310 OEM\0"
    "AMD Radeon HD 7480D\0"
    "AMD Radeon HD 7500G\0"
    "AMD Radeon HD 7500M/7600M Series\0"
    "AMD Radeon HD 7520G\0"
    "AMD Radeon HD 7540D\0"
    "AMD Radeon HD 7550M/7570M/7650M\0"
    "AMD Radeon HD 7560D\0"
    "AMD Radeon HD 7570\0"
    "AMD Radeon HD 7600 Series\0"
    "AMD Radeon HD 7600G\0"
    "AMD Radeon HD 7620G\0"
    "AMD Radeon HD 7640G\0"
    "AMD Radeon HD 7650A/7670A\0"
    "AMD Radeon HD 7660D\0"
    "AMD Radeon HD 7660G\0"
    "AMD Radeon HD 7670M\0"
    "AMD Radeon HD 7700 Series\0"
    "AMD Radeon HD 7700M Series\0"
    "AMD Radeon HD 7730/8730\0"
    "AMD Radeon HD 7730M\0"
    "AMD Radeon HD 7750/8740 / R7 250E\0"
    "AMD Radeon HD 7770/8760 / R7 250X\0"
    "AMD Radeon HD 7790/8770 / R7 360 / R9 260/360 OEM\0"
    "AMD Radeon HD 7800 Series\0"
    "AMD Radeon HD 7800M Series\0"
    "AMD Radeon HD 7850 / R7 265 / R9 270 1024SP\0"
    "AMD Radeon HD 7850M/8850M\0"
    "AMD Radeon HD 7870 GHz Edition\0"
    "AMD Radeon HD 7870 XT\0"
    "AMD Radeon HD 7870M\0"
    "AMD Radeon HD 7900 Series\0"
    "AMD Radeon HD 7950/8950 OEM / R9 280\0"
    "AMD Radeon HD 7970/8970 OEM / R9 280X\0"
    "AMD Radeon HD 7970M\0"
    "AMD Radeon HD 7990/8990 OEM\0"
    "AMD Radeon HD 8180\0"
    "AMD Radeon HD 8200 / R3 Series\0"
    "AMD Radeon HD 8200 / R3 series\0"
    "AMD Radeon HD 8210\0"
    "AMD Radeon HD 8210E\0"
    "AMD Radeon HD 8240 / R3 Series\0"
    "AMD Radeon HD 8250\0"
    "AMD Radeon HD 8250/8280G\0"
    "AMD Radeon HD 8280 / R3 Series\0"
    "AMD Radeon HD 8280E\0"
    "AMD Radeon HD 8310E\0"
    "AMD Radeon HD 8310G\0"
    "AMD Radeon HD 8330\0"
    "AMD Radeon HD 8330E\0"
    "AMD Radeon HD 8350G\0"
    "AMD Radeon HD 8370D\0"
    "AMD Radeon HD 8400 / R3 Series\0"
    "AMD Radeon HD 8400E\0"
    "AMD Radeon HD 8410G\0"
    "AMD Radeon HD 8450G\0"
    "AMD Radeon HD 8470D\0"
    "AMD Radeon HD 8490 / R5 235X OEM\0"
    "AMD Radeon HD 8500M\0"
    "AMD Radeon HD 8500M / 8700M\0"
    "AMD Radeon HD 8500M Series\0"
    "AMD Radeon HD 8510G\0"
    "AMD Radeon HD 8530M / R5 M240\0"
    "AMD Radeon HD 8550D\0"
    "AMD Radeon HD 8550G\0"
    "AMD Radeon HD 8550M / R5 M230\0"
    "AMD Radeon HD 8570 / R5 430 OEM / R7 240/340/430 / Radeon 520 OEM\0"
    "AMD Radeon HD 8570A/8570M\0"
    "AMD Radeon HD 8570D\0"
    "AMD Radeon HD 8600 / 8700M\0"
    "AMD Radeon HD 8600M Series\0"
    "AMD Radeon HD 8610G\0"
    "AMD Radeon HD 8650D\0"
    "AMD Radeon HD 8650G\0"
    "AMD Radeon HD 8670 / R5 340X OEM / R7 250/350/350X OEM\0"
    "AMD Radeon HD 8670A/8670M/8690M / R5 M330 / M430 / Radeon 520 Mobile\0"
    "AMD Radeon HD 8670A/8670M/8750M / R7 M370\0"
    "AMD Radeon HD 8670D\0"
    "AMD Radeon HD 8730M\0"
    "AMD Radeon HD 8790M\0"
    "AMD Radeon HD 8800M Series\0"
    "AMD Radeon HD 8830M / R7 250 / R7 M465X\0"
    "AMD Radeon HD 8850M / R9 M265X\0"
    "AMD Radeon HD 8870M / R9 M270X/M370X\0"
    "AMD Radeon HD 8890M / R9 M275X/M375X\0"
    "AMD Radeon HD 8930M\0"
    "AMD Radeon HD 8950\0"
    "AMD Radeon HD 8970M\0"
    "AMD Radeon IGP 320M\0"
    "AMD Radeon IGP 330M/340M/345M/350M\0"
    "AMD Radeon IGP 340\0"
    "AMD Radeon Instinct MI25\0"
    "AMD Radeon Instinct MI25 MxGPU\0"
    "AMD Radeon Instinct MI25x2\0"
    "AMD Radeon Instinct MI25x2 MxGPU\0"
    "AMD Radeon PRO SSG\0"
    "AMD Radeon PRO V710\0"
    "AMD Radeon PRO W6300/W6300M\0"
    "AMD Radeon PRO W6400\0"
    "AMD Radeon PRO W6500M\0"
    "AMD Radeon PRO W6600\0"
    "AMD Radeon PRO W6600M\0"
    "AMD Radeon PRO W6800\0"
    "AMD Radeon PRO W7700\0"
    "AMD Radeon PRO WX 2100\0"
    "AMD Radeon PRO WX 3100\0"
    "AMD Radeon PRO WX 3100 / Barco MXRT 4700\0"
    "AMD Radeon PRO WX 3200\0"
    "AMD Radeon PRO WX 8100/8200\0"
    "AMD Radeon PRO WX 9100\0"
    "AMD Radeon Pro 465\0"
    "AMD Radeon Pro 5600M\0"
    "AMD Radeon Pro 5600M/V520/BC-160\0"
    "AMD Radeon Pro 5700\0"
    "AMD Radeon Pro 5700 XT\0"
    "AMD Radeon Pro 580X\0"
    "AMD Radeon Pro Duo\0"
    "AMD Radeon Pro SSG\0"
    "AMD Radeon Pro Series\0"
    "AMD Radeon Pro V320\0"
    "AMD Radeon Pro V340\0"
    "AMD Radeon Pro V340 MxGPU\0"
    "AMD Radeon Pro V340/Instinct MI25x2\0"
    "AMD Radeon Pro V340L MxGPU\0"
    "AMD Radeon Pro V520\0"
    "AMD Radeon Pro V520/V540\0"
    "AMD Radeon Pro V5300X\0"
    "AMD Radeon Pro V540\0"
    "AMD Radeon Pro V620\0"
    "AMD Radeon Pro V620 MxGPU\0"
    "AMD Radeon Pro V710\0"
    "AMD Radeon Pro V710 MxGPU\0"
    "AMD Radeon Pro V7300X\0"
    "AMD Radeon Pro V7300X / V7350x2\0"
    "AMD Radeon Pro V7350x2\0"
    "AMD Radeon Pro VII\0"
    "AMD Radeon Pro VII/Radeon Instinct MI50\0"
    "AMD Radeon Pro Vega 20\0"
    "AMD Radeon Pro Vega 48\0"
    "AMD Radeon Pro Vega 56\0"
    "AMD Radeon Pro Vega 64X\0"
    "AMD Radeon Pro Vega II/Radeon Pro Vega II Duo\0"
    "AMD Radeon Pro W5300M\0"
    "AMD Radeon Pro W5500\0"
    "AMD Radeon Pro W5500M\0"
    "AMD Radeon Pro W5700\0"
    "AMD Radeon Pro W5700X\0"
    "AMD Radeon Pro W6300\0"
    "AMD Radeon Pro W6300M\0"
    "AMD Radeon Pro W6400\0"
    "AMD Radeon Pro W6500M\0"
    "AMD Radeon Pro W6600\0"
    "AMD Radeon Pro W6600M\0"
    "AMD Radeon Pro W6800\0"
    "AMD Radeon Pro W6800X/Radeon Pro W6800X Duo\0"
    "AMD Radeon Pro W6900X\0"
    "AMD Radeon Pro W7400\0"
    "AMD Radeon Pro W7500\0"
    "AMD Radeon Pro W7600\0"
    "AMD Radeon Pro W7700\0"
    "AMD Radeon Pro W7800\0"
    "AMD Radeon Pro W7800 48GB\0"
    "AMD Radeon Pro W7900\0"
    "AMD Radeon Pro W7900 Dual Slot\0"
    "AMD Radeon Pro W7900D\0"
    "AMD Radeon Pro WX 2100\0"
    "AMD Radeon Pro WX 3100\0"
    "AMD Radeon Pro WX 3200 Series\0"
    "AMD Radeon Pro WX 4100\0"
    "AMD Radeon Pro WX 4130/4150\0"
    "AMD Radeon Pro WX 4170\0"
    "AMD Radeon Pro WX 5100\0"
    "AMD Radeon Pro WX 5100 / Barco MXRT-6700\0"
    "AMD Radeon Pro WX 5100 Graphics\0"
    "AMD Radeon Pro WX 7100\0"
    "AMD Radeon Pro WX 7100 / Barco MXRT-8700\0"
    "AMD Radeon Pro WX 7100 Graphics\0"
    "AMD Radeon Pro WX 7100 Mobile\0"
    "AMD Radeon Pro WX 8200\0"
    "AMD Radeon Pro WX 9100\0"
    "AMD Radeon Pro WX Series\0"
    "AMD Radeon Pro WX Vega M GL\0"
    "AMD Radeon Pro/Radeon Instinct\0"
    "AMD Radeon R1E Graphics\0"
    "AMD Radeon R1E/R2E Graphics\0"
    "AMD Radeon R2 Graphics\0"
    "AMD Radeon R2/R3 Graphics\0"
    "AMD Radeon R2/R3/R4/R5 Graphics\0"
    "AMD Radeon R2E Graphics\0"
    "AMD Radeon R3 Graphics\0"
    "AMD Radeon R3E Graphics\0"
    "AMD Radeon R4 Graphics\0"
    "AMD Radeon R4/R5 Graphics\0"
    "AMD Radeon R4E Graphics\0"
    "AMD Radeon R5 340\0"
    "AMD Radeon R5 Graphics\0"
    "AMD Radeon R5 M200 Series\0"
    "AMD Radeon R5 M230\0"
    "AMD Radeon R5 M230 / R7 M260DX / Radeon 520/610 Mobile\0"
    "AMD Radeon R5 M230 Series\0"
    "AMD Radeon R5 M240\0"
    "AMD Radeon R5 M255\0"
    "AMD Radeon R5 M315\0"
    "AMD Radeon R5 M320\0"
    "AMD Radeon R5 M330\0"
    "AMD Radeon R5 M335\0"
    "AMD Radeon R5 M435\0"
    "AMD Radeon R5 M445 Series\0"
    "AMD Radeon R5 M465 Series\0"
    "AMD Radeon R5/R6/R7 Graphics\0"
    "AMD Radeon R5E Graphics\0"
    "AMD Radeon R6 Graphics\0"
    "AMD Radeon R6/R7 Graphics\0"
    "AMD Radeon R6E Graphics\0"
    "AMD Radeon R7 200 Series\0"
    "AMD Radeon R7 240\0"
    "AMD Radeon R7 240 Series\0"
    "AMD Radeon R7 240/340 / Radeon 520\0"
    "AMD Radeon R7 260X/360\0"
    "AMD Radeon R7 350\0"
    "AMD Radeon R7 360 / R9 360 OEM\0"
    "AMD Radeon R7 360 Series\0"
    "AMD Radeon R7 370 / R9 270/370 OEM\0"
    "AMD Radeon R7 370 / R9 270X/370X\0"
    "AMD Radeon R7 370 Series\0"
    "AMD Radeon R7 Graphics\0"
    "AMD Radeon R7 M260\0"
    "AMD Radeon R7 M260 Series\0"
    "AMD Radeon R7 M260/M265 / M340/M360 / M440/M445 / 530/535 / 620/625 Mobile\0"
    "AMD Radeon R7 M260X\0"
    "AMD Radeon R7 M265 Series\0"
    "AMD Radeon R7 M265/M365X/M465\0"
    "AMD Radeon R7 M340\0"
    "AMD Radeon R7 M350\0"
    "AMD Radeon R7 M360\0"
    "AMD Radeon R7 M370\0"
    "AMD Radeon R7 M380\0"
    "AMD Radeon R7 Series / HD 9000 Series\0"
    "AMD Radeon R7E Graphics\0"
    "AMD Radeon R9 200 / HD 7900 Series\0"
    "AMD Radeon R9 200 Series\0"
    "AMD Radeon R9 255 OEM\0"
    "AMD Radeon R9 285/380\0"
    "AMD Radeon R9 290/390\0"
    "AMD Radeon R9 290X Engineering Sample\0"
    "AMD Radeon R9 290X/390X\0"
    "AMD Radeon R9 295X2\0"
    "AMD Radeon R9 370 Series\0"
    "AMD Radeon R9 380 4GB\0"
    "AMD Radeon R9 380 Series\0"
    "AMD Radeon R9 380X / R9 M295X\0"
    "AMD Radeon R9 390 Series\0"
    "AMD Radeon R9 FURY / NANO Series\0"
    "AMD Radeon R9 Fury Series\0"
    "AMD Radeon R9 M200X Series\0"
    "AMD Radeon R9 M270X/M280X\0"
    "AMD Radeon R9 M275X\0"
    "AMD Radeon R9 M280X\0"
    "AMD Radeon R9 M280X / FirePro W6150M\0"
    "AMD Radeon R9 M290X\0"
    "AMD Radeon R9 M295X / M390X\0"
    "AMD Radeon R9 M360\0"
    "AMD Radeon R9 M370X\0"
    "AMD Radeon R9 M375\0"
    "AMD Radeon R9 M375X\0"
    "AMD Radeon R9 M380\0"
    "AMD Radeon R9 M390X\0"
    "AMD Radeon R9 M395/ M395X Mac Edition\0"
    "AMD Radeon R9 M395X\0"
    "AMD Radeon R9 M470X\0"
    "AMD Radeon RX 350\0"
    "AMD Radeon RX 460 Graphics\0"
    "AMD Radeon RX 460/560D / Pro 450/455/460/555/555X/560/560X\0"
    "AMD Radeon RX 470 Graphics\0"
    "AMD Radeon RX 470 Series\0"
    "AMD Radeon RX 470/480/570/570X/580/580X/590\0"
    "AMD Radeon RX 480 Graphics\0"
    "AMD Radeon RX 5300\0"
    "AMD Radeon RX 5300M\0"
    "AMD Radeon RX 550 / 550 Series\0"
    "AMD Radeon RX 550 640SP / RX 560/560X\0"
    "AMD Radeon RX 550 Series\0"
    "AMD Radeon RX 5500\0"
    "AMD Radeon RX 5500 XT\0"
    "AMD Radeon RX 5500/5500M / Pro 5300/5300M/5500M\0"
    "AMD Radeon RX 5500M\0"
    "AMD Radeon RX 5500XTB\0"
    "AMD Radeon RX 560 Series\0"
    "AMD Radeon RX 5600 OEM\0"
    "AMD Radeon RX 5600 OEM/5600 XT / 5700/5700 XT\0"
    "AMD Radeon RX 5600 XT\0"
    "AMD Radeon RX 5600M\0"
    "AMD Radeon RX 560X\0"
    "AMD Radeon RX 570 Series\0"
    "AMD Radeon RX 5700\0"
    "AMD Radeon RX 5700 XT\0"
    "AMD Radeon RX 5700 XT 50th Anniversary\0"
    "AMD Radeon RX 5700B\0"
    "AMD Radeon RX 5700M\0"
    "AMD Radeon RX 5700XTB\0"
    "AMD Radeon RX 580 2048SP\0"
    "AMD Radeon RX 580 2048SP / RX 590 GME\0"
    "AMD Radeon RX 580 Series\0"
    "AMD Radeon RX 590 GME\0"
    "AMD Radeon RX 590 Series\0"
    "AMD Radeon RX 6300\0"
    "AMD Radeon RX 6300M\0"
    "AMD Radeon RX 640\0"
    "AMD Radeon RX 6400\0"
    "AMD Radeon RX 6400/6500 XT/6500M\0"
    "AMD Radeon RX 6450M\0"
    "AMD Radeon RX 6500 XT\0"
    "AMD Radeon RX 6500M\0"
    "AMD Radeon RX 6550M\0"
    "AMD Radeon RX 6600\0"
    "AMD Radeon RX 6600 LE\0"
    "AMD Radeon RX 6600 XT\0"
    "AMD Radeon RX 6600/6600 XT/6600M\0"
    "AMD Radeon RX 6600M\0"
    "AMD Radeon RX 6600S\0"
    "AMD Radeon RX 6650 XT\0"
    "AMD Radeon RX 6650 XT / 6700S / 6800S\0"
    "AMD Radeon RX 6650M\0"
    "AMD Radeon RX 6650M XT\0"
    "AMD Radeon RX 6700\0"
    "AMD Radeon RX 6700 XT\0"
    "AMD Radeon RX 6700/6700 XT/6750 XT / 6800M/6850M XT\0"
    "AMD Radeon RX 6700M\0"
    "AMD Radeon RX 6700S\0"
    "AMD Radeon RX 6750 GRE 10GB\0"
    "AMD Radeon RX 6750 GRE 12GB\0"
    "AMD Radeon RX 6750 XT\0"
    "AMD Radeon RX 6800\0"
    "AMD Radeon RX 6800 XT\0"
    "AMD Radeon RX 6800/6800 XT / 6900 XT\0"
    "AMD Radeon RX 6800M\0"
    "AMD Radeon RX 6800S\0"
    "AMD Radeon RX 6900 XT\0"
    "AMD Radeon RX 6950 XT\0"
    "AMD Radeon RX 7300\0"
    "AMD Radeon RX 7400\0"
    "AMD Radeon RX 7400/7300/Pro W7400\0"
    "AMD Radeon RX 7500\0"
    "AMD Radeon RX 7600\0"
    "AMD Radeon RX 7600 XT\0"
    "AMD Radeon RX 7600/7600 XT/7600M XT/7600S/7700S / PRO W7600\0"
    "AMD Radeon RX 7600M\0"
    "AMD Radeon RX 7600M XT\0"
    "AMD Radeon RX 7600M/7600M XT\0"
    "AMD Radeon RX 7600S\0"
    "AMD Radeon RX 7650 GRE\0"
    "AMD Radeon RX 7700\0"
    "AMD Radeon RX 7700 XT\0"
    "AMD Radeon RX 7700 XT / 7800 XT\0"
    "AMD Radeon RX 7700S\0"
    "AMD Radeon RX 7800 XT\0"
    "AMD Radeon RX 7800M\0"
    "AMD Radeon RX 7900 GRE\0"
    "AMD Radeon RX 7900 XT\0"
    "AMD Radeon RX 7900 XT/7900 XTX/7900 GRE/7900M\0"
    "AMD Radeon RX 7900 XTX\0"
    "AMD Radeon RX 7900M\0"
    "AMD Radeon RX 9050 / 9060 XT\0"
    "AMD Radeon RX 9060\0"
    "AMD Radeon RX 9060 XT\0"
    "AMD Radeon RX 9060 XT LP\0"
    "AMD Radeon RX 9070\0"
    "AMD Radeon RX 9070 GRE\0"
    "AMD Radeon RX 9070 XT\0"
    "AMD Radeon RX 9070/9070 XT/9070 GRE\0"
    "AMD Radeon RX Graphics\0"
    "AMD Radeon RX P30PH\0"
    "AMD Radeon RX Series\0"
    "AMD Radeon RX Vega\0"
    "AMD Radeon RX Vega 56/64\0"
    "AMD Radeon RX Vega 8 Graphics WS\0"
    "AMD Radeon RX Vega M GH\0"
    "AMD Radeon RX Vega M GH Graphics\0"
    "AMD Radeon RX Vega M GL\0"
    "AMD Radeon RX Vega M GL Graphics\0"
    "AMD Radeon Series\0"
    "AMD Radeon VII\0"
    "AMD Radeon Vega 1 Graphics\0"
    "AMD Radeon Vega 10 Graphics\0"
    "AMD Radeon Vega 11 Graphics\0"
    "AMD Radeon Vega 3 / 10 Graphics\0"
    "AMD Radeon Vega 3 Graphics\0"
    "AMD Radeon Vega 6 Graphics\0"
    "AMD Radeon Vega 8 Graphics\0"
    "AMD Radeon Vega Frontier Edition\0"
    "AMD Radeon Vega Series / Radeon Vega Mobile Series\0"
    "AMD Radeon X1200\0"
    "AMD Radeon X1300 XT/X1600 PRO\0"
    "AMD Radeon X1300/X1550\0"
    "AMD Radeon X1300/X1550 Series\0"
    "AMD Radeon X1300/X1550/X1600 Series\0"
    "AMD Radeon X1550 64-bit\0"
    "AMD Radeon X1550 Series\0"
    "AMD Radeon X1600 PRO\0"
    "AMD Radeon X1600 XT/X1650 GTO\0"
    "AMD Radeon X1600/X1650 PRO\0"
    "AMD Radeon X1600/X1650 Series\0"
    "AMD Radeon X1650 GT\0"
    "AMD Radeon X1650 PRO\0"
    "AMD Radeon X1650 XT\0"
    "AMD Radeon X1800 GTO\0"
    "AMD Radeon X1800 XL\0"
    "AMD Radeon X1800 XT\0"
    "AMD Radeon X1900 GT\0"
    "AMD Radeon X1900 XT\0"
    "AMD Radeon X1950\0"
    "AMD Radeon X1950 GT\0"
    "AMD Radeon X1950 PRO\0"
    "AMD Radeon X1950 XT\0"
    "AMD Radeon X1950 XTX\0"
    "AMD Radeon X300\0"
    "AMD Radeon X300 SE\0"
    "AMD Radeon X300/X550/X1050 Series\0"
    "AMD Radeon X550 XTX / X700\0"
    "AMD Radeon X550/X600\0"
    "AMD Radeon X600/X600 SE\0"
    "AMD Radeon X700\0"
    "AMD Radeon X700 PRO\0"
    "AMD Radeon X700 SE\0"
    "AMD Radeon X700 Series\0"
    "AMD Radeon X700 XT\0"
    "AMD Radeon X800\0"
    "AMD Radeon X800 AGP Series\0"
    "AMD Radeon X800 GT AGP\0"
    "AMD Radeon X800 GT/SE\0"
    "AMD Radeon X800 GTO\0"
    "AMD Radeon X800 GTO2/XL\0"
    "AMD Radeon X800 PRO/GTO AGP\0"
    "AMD Radeon X800 VE AGP\0"
    "AMD Radeon X800 XT\0"
    "AMD Radeon X800 XT Platinum Edition\0"
    "AMD Radeon X800 XT Platinum Edition AGP\0"
    "AMD Radeon X850 AGP\0"
    "AMD Radeon X850 PRO AGP\0"
    "AMD Radeon X850 SE\0"
    "AMD Radeon X850 XT\0"
    "AMD Radeon X850 XT AGP\0"
    "AMD Radeon X850 XT Platinum Edition\0"
    "AMD Radeon X850 XT Platinum Edition AGP\0"
    "AMD Radeon Xpress 1100/1150\0"
    "AMD Radeon Xpress 1200/1250/1270\0"
    "AMD Radeon Xpress 1250\0"
    "AMD Radeon Xpress 200\0"
    "AMD Radeon Xpress 200 Series\0"
    "AMD Radeon Xpress 200/1100\0"
    "AMD Radeon Xpress 200M\0"
    "AMD Rage 128 PRO AGP 4X\0"
    "AMD Rage/Radeon Mobility Series\0"
    "AMD Ryzen Embedded R1102G with Radeon Vega Gfx\0"
    "AMD Ryzen Embedded R1305G with Radeon Vega Gfx\0"
    "AMD Ryzen Embedded R1505G with Radeon Vega Gfx\0"
    "AMD Ryzen Embedded R1606G with Radeon Vega Gfx\0"
    "AMD Ryzen Embedded V1202B with Radeon Vega Gfx\0"
    "AMD Ryzen Embedded V1605B with Radeon Vega Gfx\0"
    "AMD Ryzen Embedded V1756B with Radeon Vega Gfx\0"
    "AMD Ryzen Embedded V1807B with Radeon Vega Gfx\0"
    "AMD Steam Machine\0"
    "AMD TDC-235\0"
    "AMD Video Xpression\0"
    "AMD Video Xpression+\0"
    "AMD WinTurbo\0"
    "AMD XENOS Parent Die (XBOX 360)\0"
    "AMD Xbox One S APU\0"
    "AMD Zhongshan Subor Z+\0"
    "Intel 946GZ\0"
    "Intel 965G\0"
    "Intel 965GM\0"
    "Intel 965GME/GLE\0"
    "Intel 965Q\0"
    "Intel Arc A310 Graphics\0"
    "Intel Arc A310E Graphics\0"
    "Intel Arc A350E Graphics\0"
    "Intel Arc A350M Graphics\0"
    "Intel Arc A370E Graphics\0"
    "Intel Arc A370M Graphics\0"
    "Intel Arc A380 Graphics\0"
    "Intel Arc A380E Graphics\0"
    "Intel Arc A530M Graphics\0"
    "Intel Arc A550M Graphics\0"
    "Intel Arc A570M Graphics\0"
    "Intel Arc A580 Graphics\0"
    "Intel Arc A580E Graphics\0"
    "Intel Arc A730M Graphics\0"
    "Intel Arc A750 Graphics\0"
    "Intel Arc A750E Graphics\0"
    "Intel Arc A770 Graphics\0"
    "Intel Arc A770M Graphics\0"
    "Intel Arc B370\0"
    "Intel Arc B390\0"
    "Intel Arc B570 Graphics\0"
    "Intel Arc B580 Graphics\0"
    "Intel Arc Graphics\0"
    "Intel Arc Pro A30M Graphics\0"
    "Intel Arc Pro A40/A50 Graphics\0"
    "Intel Arc Pro A60 Graphics\0"
    "Intel Arc Pro A60M Graphics\0"
    "Intel Arc Pro B370\0"
    "Intel Arc Pro B390\0"
    "Intel Arc Pro B50 Graphics\0"
    "Intel Arc Pro B60 Graphics\0"
    "Intel B43\0"
    "Intel Data Center GPU Flex 140\0"
    "Intel Data Center GPU Flex 170\0"
    "Intel Data Center GPU Flex 170V\0"
    "Intel G41\0"
    "Intel G45/G43\0"
    "Intel Graphics\0"
    "Intel HD Graphics\0"
    "Intel HD Graphics 2000\0"
    "Intel HD Graphics 2500\0"
    "Intel HD Graphics 3000\0"
    "Intel HD Graphics 4000\0"
    "Intel HD Graphics 4200\0"
    "Intel HD Graphics 4400\0"
    "Intel HD Graphics 4600\0"
    "Intel HD Graphics 500\0"
    "Intel HD Graphics 5000\0"
    "Intel HD Graphics 505\0"
    "Intel HD Graphics 510\0"
    "Intel HD Graphics 515\0"
    "Intel HD Graphics 520\0"
    "Intel HD Graphics 530\0"
    "Intel HD Graphics 5300\0"
    "Intel HD Graphics 535\0"
    "Intel HD Graphics 5500\0"
    "Intel HD Graphics 5600\0"
    "Intel HD Graphics 6000\0"
    "Intel HD Graphics 610\0"
    "Intel HD Graphics 615\0"
    "Intel HD Graphics 620\0"
    "Intel HD Graphics 630\0"
    "Intel HD Graphics 635\0"
    "Intel HD Graphics P4000\0"
    "Intel HD Graphics P4600/P4700\0"
    "Intel HD Graphics P530\0"
    "Intel HD Graphics P5700\0"
    "Intel HD Graphics P630\0"
    "Intel HD Graphics XXX\0"
    "Intel Integrated Graphics Device\0"
    "Intel Iris Graphics 5100\0"
    "Intel Iris Graphics 540\0"
    "Intel Iris Graphics 550\0"
    "Intel Iris Graphics 555\0"
    "Intel Iris Graphics 6100\0"
    "Intel Iris Graphics P555\0"
    "Intel Iris Plus Graphics\0"
    "Intel Iris Plus Graphics 640 (Kaby Lake GT3e)\0"
    "Intel Iris Plus Graphics 645\0"
    "Intel Iris Plus Graphics 650 (Kaby Lake GT3e)\0"
    "Intel Iris Plus Graphics 655\0"
    "Intel Iris Pro Graphics 5200\0"
    "Intel Iris Pro Graphics 580\0"
    "Intel Iris Pro Graphics 6200\0"
    "Intel Iris Pro Graphics P5200\0"
    "Intel Iris Pro Graphics P580\0"
    "Intel Iris Pro Graphics P6300\0"
    "Intel Iris Xe Graphics\0"
    "Intel Iris Xe MAX Graphics\0"
    "Intel Mobile Intel GM45 Express Chipset\0"
    "Intel Q45/Q43\0"
    "Intel UHD Graphics\0"
    "Intel UHD Graphics 600\0"
    "Intel UHD Graphics 605\0"
    "Intel UHD Graphics 610\0"
    "Intel UHD Graphics 615\0"
    "Intel UHD Graphics 617\0"
    "Intel UHD Graphics 620\0"
    "Intel UHD Graphics 630\0"
    "Intel UHD Graphics 710\0"
    "Intel UHD Graphics 730\0"
    "Intel UHD Graphics 770\0"
    "Intel UHD Graphics P630\0"
    "NVIDIA A10\0"
    "NVIDIA A100 SXM4 40GB\0"
    "NVIDIA A100 SXM4 80GB\0"
    "NVIDIA A100-PG506-207\0"
    "NVIDIA A100-PG506-217\0"
    "NVIDIA A100-SXM-64GB\0"
    "NVIDIA A100X\0"
    "NVIDIA A10G\0"
    "NVIDIA A10M\0"
    "NVIDIA A2 / A16\0"
    "NVIDIA A30X\0"
    "NVIDIA A40\0"
    "NVIDIA A800 SXM4 40GB\0"
    "NVIDIA A800-SXM4-80GB\0"
    "NVIDIA AC AD104 20GB\0"
    "NVIDIA AX800 Converged Accelerator\0"
    "NVIDIA Aladdin TNT2 IGP\0"
    "NVIDIA B100\0"
    "NVIDIA B200\0"
    "NVIDIA B300 SXM6 AC\0"
    "NVIDIA CMP 100-100\0"
    "NVIDIA CMP 100-200\0"
    "NVIDIA CMP 100-210\0"
    "NVIDIA CMP 170HX\0"
    "NVIDIA CMP 30HX\0"
    "NVIDIA CMP 40HX\0"
    "NVIDIA CMP 50HX\0"
    "NVIDIA CMP 70HX\0"
    "NVIDIA CMP 90HX\0"
    "NVIDIA D14P1-15\0"
    "NVIDIA D14P2-30\0"
    "NVIDIA D15M2-10\0"
    "NVIDIA D17U-20\0"
    "NVIDIA D9M-10\0"
    "NVIDIA DGX Station / PH402 SKU 200\0"
    "NVIDIA DRIVE A100 PROD\0"
    "NVIDIA DRIVE P2021\0"
    "NVIDIA EXK107\0"
    "NVIDIA GB10\0"
    "NVIDIA GB300\0"
    "NVIDIA GB300 MaxQ\0"
    "NVIDIA GB300-252\0"
    "NVIDIA GEN3 ESI\0"
    "NVIDIA GH100-88K-A1\0"
    "NVIDIA GH200 120GB / 480GB\0"
    "NVIDIA GH200 144G HBM3e\0"
    "NVIDIA GK104-CS\0"
    "NVIDIA GK104-ESA\0"
    "NVIDIA GK104-INT\0"
    "NVIDIA GK106-ES\0"
    "NVIDIA GK106-INT232\0"
    "NVIDIA GK106-INT343\0"
    "NVIDIA GK106-INT353\0"
    "NVIDIA GK107-ES-A1\0"
    "NVIDIA GK107-ES-KA-E1\0"
    "NVIDIA GK107-ESP-A1\0"
    "NVIDIA GK107-GTX\0"
    "NVIDIA GK107-INT11-A1\0"
    "NVIDIA GK107-INT22-A1\0"
    "NVIDIA GK11x_FPGA\0"
    "NVIDIA GK208 INT\0"
    "NVIDIA GK208-100\0"
    "NVIDIA GK208-CS-Q\0"
    "NVIDIA GK208-CS1-C\0"
    "NVIDIA GK208-ES\0"
    "NVIDIA GK208-INT\0"
    "NVIDIA GM107 CS1\0"
    "NVIDIA GM107 INT52\0"
    "NVIDIA GP100 SKU 15ff\0"
    "NVIDIA GP100 SKU 200\0"
    "NVIDIA GRID A100A\0"
    "NVIDIA GRID A100B\0"
    "NVIDIA GRID IceCube\0"
    "NVIDIA GRID K1\0"
    "NVIDIA GRID K1 NVS USM\0"
    "NVIDIA GRID K1 Tesla USM\0"
    "NVIDIA GRID K100 vGPU\0"
    "NVIDIA GRID K140Q vGPU\0"
    "NVIDIA GRID K2\0"
    "NVIDIA GRID K2 GeForce USM\0"
    "NVIDIA GRID K2 NVS USM\0"
    "NVIDIA GRID K2 Tesla USM\0"
    "NVIDIA GRID K200 vGPU\0"
    "NVIDIA GRID K240Q / K260Q vGPU\0"
    "NVIDIA GRID K340\0"
    "NVIDIA GRID K520\0"
    "NVIDIA GRID M3-3020\0"
    "NVIDIA GRID M30\0"
    "NVIDIA GRID M60 Service Provider\0"
    "NVIDIA GeForce 205\0"
    "NVIDIA GeForce 210\0"
    "NVIDIA GeForce 256 DDR\0"
    "NVIDIA GeForce 256 SDR\0"
    "NVIDIA GeForce 305M\0"
    "NVIDIA GeForce 310\0"
    "NVIDIA GeForce 310M\0"
    "NVIDIA GeForce 315\0"
    "NVIDIA GeForce 315M\0"
    "NVIDIA GeForce 320M\0"
    "NVIDIA GeForce 405\0"
    "NVIDIA GeForce 410M\0"
    "NVIDIA GeForce 505\0"
    "NVIDIA GeForce 510\0"
    "NVIDIA GeForce 605\0"
    "NVIDIA GeForce 6100\0"
    "NVIDIA GeForce 6100 nForce 400\0"
    "NVIDIA GeForce 6100 nForce 405\0"
    "NVIDIA GeForce 6100 nForce 420\0"
    "NVIDIA GeForce 610M\0"
    "NVIDIA GeForce 610M/710M/810M/820M / GT 620M/625M/630M/720M\0"
    "NVIDIA GeForce 6150\0"
    "NVIDIA GeForce 6150 LE\0"
    "NVIDIA GeForce 6150SE nForce 430\0"
    "NVIDIA GeForce 6200\0"
    "NVIDIA GeForce 6200 A-LE\0"
    "NVIDIA GeForce 6200 LE\0"
    "NVIDIA GeForce 6200 SE TurboCache\0"
    "NVIDIA GeForce 6200 TurboCache\0"
    "NVIDIA GeForce 6250\0"
    "NVIDIA GeForce 6500\0"
    "NVIDIA GeForce 6600\0"
    "NVIDIA GeForce 6600 GT\0"
    "NVIDIA GeForce 6600 LE\0"
    "NVIDIA GeForce 6600 VE\0"
    "NVIDIA GeForce 6610 XL\0"
    "NVIDIA GeForce 6700 XL\0"
    "NVIDIA GeForce 6800\0"
    "NVIDIA GeForce 6800 GS\0"
    "NVIDIA GeForce 6800 GS/XT\0"
    "NVIDIA GeForce 6800 GT\0"
    "NVIDIA GeForce 6800 GT/GTO/Ultra\0"
    "NVIDIA GeForce 6800 LE\0"
    "NVIDIA GeForce 6800 Ultra\0"
    "NVIDIA GeForce 6800 XE\0"
    "NVIDIA GeForce 6800 XT\0"
    "NVIDIA GeForce 7000M / nForce 610M\0"
    "NVIDIA GeForce 7025 / nForce 630a\0"
    "NVIDIA GeForce 7050 / nForce 610i\0"
    "NVIDIA GeForce 7050 / nForce 630i\0"
    "NVIDIA GeForce 7050 PV / nForce 630a\0"
    "NVIDIA GeForce 705M\0"
    "NVIDIA GeForce 7100 / nForce 620i\0"
    "NVIDIA GeForce 7100 / nForce 630i\0"
    "NVIDIA GeForce 7100 GS\0"
    "NVIDIA GeForce 710A\0"
    "NVIDIA GeForce 710M\0"
    "NVIDIA GeForce 7150 / nForce 630i\0"
    "NVIDIA GeForce 7150M / nForce 630M\0"
    "NVIDIA GeForce 7200 GS / 7300 SE\0"
    "NVIDIA GeForce 7300 GS\0"
    "NVIDIA GeForce 7300 GT\0"
    "NVIDIA GeForce 7300 GT AGP\0"
    "NVIDIA GeForce 7300 LE\0"
    "NVIDIA GeForce 7350 LE\0"
    "NVIDIA GeForce 7500 LE\0"
    "NVIDIA GeForce 7550 LE\0"
    "NVIDIA GeForce 7600 GS\0"
    "NVIDIA GeForce 7600 GS AGP\0"
    "NVIDIA GeForce 7600 GT\0"
    "NVIDIA GeForce 7600 GT AGP\0"
    "NVIDIA GeForce 7600 LE\0"
    "NVIDIA GeForce 7650 GS\0"
    "NVIDIA GeForce 7800 GS\0"
    "NVIDIA GeForce 7800 GS AGP\0"
    "NVIDIA GeForce 7800 GT\0"
    "NVIDIA GeForce 7800 GTX\0"
    "NVIDIA GeForce 7800 SLI\0"
    "NVIDIA GeForce 7900 GS\0"
    "NVIDIA GeForce 7900 GS AGP\0"
    "NVIDIA GeForce 7900 GT/GTO\0"
    "NVIDIA GeForce 7900 GTX\0"
    "NVIDIA GeForce 7900 GX2\0"
    "NVIDIA GeForce 7950 GT\0"
    "NVIDIA GeForce 7950 GT AGP\0"
    "NVIDIA GeForce 7950 GX2\0"
    "NVIDIA GeForce 8100 / nForce 720a\0"
    "NVIDIA GeForce 810M\0"
    "NVIDIA GeForce 8200\0"
    "NVIDIA GeForce 8200M\0"
    "NVIDIA GeForce 8200M G\0"
    "NVIDIA GeForce 820M\0"
    "NVIDIA GeForce 825M\0"
    "NVIDIA GeForce 8300\0"
    "NVIDIA GeForce 8300 GS\0"
    "NVIDIA GeForce 830M\0"
    "NVIDIA GeForce 8400\0"
    "NVIDIA GeForce 8400 GS\0"
    "NVIDIA GeForce 8400 GS Rev. 2\0"
    "NVIDIA GeForce 8400 GS Rev. 3\0"
    "NVIDIA GeForce 8400 SE\0"
    "NVIDIA GeForce 8400M G\0"
    "NVIDIA GeForce 8400M GS\0"
    "NVIDIA GeForce 8400M GT\0"
    "NVIDIA GeForce 840M\0"
    "NVIDIA GeForce 845M\0"
    "NVIDIA GeForce 8500 GT\0"
    "NVIDIA GeForce 8600 GS\0"
    "NVIDIA GeForce 8600 GT\0"
    "NVIDIA GeForce 8600 GTS\0"
    "NVIDIA GeForce 8600M GS\0"
    "NVIDIA GeForce 8600M GT\0"
    "NVIDIA GeForce 8700M GT\0"
    "NVIDIA GeForce 8800 GS\0"
    "NVIDIA GeForce 8800 GT\0"
    "NVIDIA GeForce 8800 GTS\0"
    "NVIDIA GeForce 8800 GTS / 8800 GTX\0"
    "NVIDIA GeForce 8800 GTS 512\0"
    "NVIDIA GeForce 8800 GTX\0"
    "NVIDIA GeForce 8800 Ultra\0"
    "NVIDIA GeForce 8800M GTS\0"
    "NVIDIA GeForce 8800M GTX\0"
    "NVIDIA GeForce 9100\0"
    "NVIDIA GeForce 9100M G\0"
    "NVIDIA GeForce 910M\0"
    "NVIDIA GeForce 9200\0"
    "NVIDIA GeForce 9200M GS\0"
    "NVIDIA GeForce 920M\0"
    "NVIDIA GeForce 920MX\0"
    "NVIDIA GeForce 9300\0"
    "NVIDIA GeForce 9300 / ION\0"
    "NVIDIA GeForce 9300 / nForce 730i\0"
    "NVIDIA GeForce 9300 GE\0"
    "NVIDIA GeForce 9300 GS\0"
    "NVIDIA GeForce 9300 GS Rev. 2\0"
    "NVIDIA GeForce 9300 SE\0"
    "NVIDIA GeForce 9300M G\0"
    "NVIDIA GeForce 9300M GS\0"
    "NVIDIA GeForce 930M\0"
    "NVIDIA GeForce 930MX\0"
    "NVIDIA GeForce 9400\0"
    "NVIDIA GeForce 9400 GT\0"
    "NVIDIA GeForce 9400M\0"
    "NVIDIA GeForce 9400M / ION\0"
    "NVIDIA GeForce 9400M G\0"
    "NVIDIA GeForce 940A\0"
    "NVIDIA GeForce 940M\0"
    "NVIDIA GeForce 940MX\0"
    "NVIDIA GeForce 945M\0"
    "NVIDIA GeForce 945M / 945A\0"
    "NVIDIA GeForce 9500 GA / 9600 GT / GTS 250\0"
    "NVIDIA GeForce 9500 GS\0"
    "NVIDIA GeForce 9500 GT\0"
    "NVIDIA GeForce 9500M G\0"
    "NVIDIA GeForce 9500M GS\0"
    "NVIDIA GeForce 9600 GE\0"
    "NVIDIA GeForce 9600 GS\0"
    "NVIDIA GeForce 9600 GSO\0"
    "NVIDIA GeForce 9600 GSO / 9800 GT\0"
    "NVIDIA GeForce 9600 GSO 512\0"
    "NVIDIA GeForce 9600 GT\0"
    "NVIDIA GeForce 9600 GT / 9800 GT\0"
    "NVIDIA GeForce 9600 GT / 9800 GT / GT 240\0"
    "NVIDIA GeForce 9600 GT Green Edition\0"
    "NVIDIA GeForce 9600M GS\0"
    "NVIDIA GeForce 9600M GT\0"
    "NVIDIA GeForce 9650M GS\0"
    "NVIDIA GeForce 9650M GT\0"
    "NVIDIA GeForce 9700M GT\0"
    "NVIDIA GeForce 9700M GTS\0"
    "NVIDIA GeForce 9800 GT\0"
    "NVIDIA GeForce 9800 GTX / 9800 GTX+\0"
    "NVIDIA GeForce 9800 GTX+\0"
    "NVIDIA GeForce 9800 GX2\0"
    "NVIDIA GeForce 9800 S\0"
    "NVIDIA GeForce 9800M GS\0"
    "NVIDIA GeForce 9800M GT\0"
    "NVIDIA GeForce 9800M GTS\0"
    "NVIDIA GeForce 9800M GTX\0"
    "NVIDIA GeForce FX\0"
    "NVIDIA GeForce FX 5100\0"
    "NVIDIA GeForce FX 5200\0"
    "NVIDIA GeForce FX 5200 Ultra\0"
    "NVIDIA GeForce FX 5200LE\0"
    "NVIDIA GeForce FX 5500\0"
    "NVIDIA GeForce FX 5600\0"
    "NVIDIA GeForce FX 5600 Ultra\0"
    "NVIDIA GeForce FX 5600XT\0"
    "NVIDIA GeForce FX 5700\0"
    "NVIDIA GeForce FX 5700 Ultra\0"
    "NVIDIA GeForce FX 5700LE\0"
    "NVIDIA GeForce FX 5700VE\0"
    "NVIDIA GeForce FX 5800\0"
    "NVIDIA GeForce FX 5800 Ultra\0"
    "NVIDIA GeForce FX 5900\0"
    "NVIDIA GeForce FX 5900 Ultra\0"
    "NVIDIA GeForce FX 5900XT\0"
    "NVIDIA GeForce FX 5900ZT\0"
    "NVIDIA GeForce FX 5950 Ultra\0"
    "NVIDIA GeForce FX Go5100\0"
    "NVIDIA GeForce FX Go5200\0"
    "NVIDIA GeForce FX Go5200 32M/64M\0"
    "NVIDIA GeForce FX Go5200 64M\0"
    "NVIDIA GeForce FX Go5250\0"
    "NVIDIA GeForce FX Go5300 / Go5350\0"
    "NVIDIA GeForce FX Go5600\0"
    "NVIDIA GeForce FX Go5650\0"
    "NVIDIA GeForce FX Go5700\0"
    "NVIDIA GeForce G 100\0"
    "NVIDIA GeForce G 103M\0"
    "NVIDIA GeForce G 105M\0"
    "NVIDIA GeForce G 110M\0"
    "NVIDIA GeForce G102M\0"
    "NVIDIA GeForce G210\0"
    "NVIDIA GeForce G210M\0"
    "NVIDIA GeForce GT 1010\0"
    "NVIDIA GeForce GT 1030\0"
    "NVIDIA GeForce GT 120\0"
    "NVIDIA GeForce GT 120 Mac Edition\0"
    "NVIDIA GeForce GT 120M\0"
    "NVIDIA GeForce GT 130\0"
    "NVIDIA GeForce GT 130M\0"
    "NVIDIA GeForce GT 140\0"
    "NVIDIA GeForce GT 220\0"
    "NVIDIA GeForce GT 220/315\0"
    "NVIDIA GeForce GT 220M\0"
    "NVIDIA GeForce GT 230\0"
    "NVIDIA GeForce GT 230 OEM\0"
    "NVIDIA GeForce GT 230M\0"
    "NVIDIA GeForce GT 240\0"
    "NVIDIA GeForce GT 240M\0"
    "NVIDIA GeForce GT 320\0"
    "NVIDIA GeForce GT 320M\0"
    "NVIDIA GeForce GT 325M\0"
    "NVIDIA GeForce GT 330\0"
    "NVIDIA GeForce GT 330 OEM\0"
    "NVIDIA GeForce GT 330M\0"
    "NVIDIA GeForce GT 335M\0"
    "NVIDIA GeForce GT 340\0"
    "NVIDIA GeForce GT 415\0"
    "NVIDIA GeForce GT 415M\0"
    "NVIDIA GeForce GT 420\0"
    "NVIDIA GeForce GT 420M\0"
    "NVIDIA GeForce GT 425M\0"
    "NVIDIA GeForce GT 430\0"
    "NVIDIA GeForce GT 435M\0"
    "NVIDIA GeForce GT 440\0"
    "NVIDIA GeForce GT 445M\0"
    "NVIDIA GeForce GT 520\0"
    "NVIDIA GeForce GT 520M\0"
    "NVIDIA GeForce GT 520MX\0"
    "NVIDIA GeForce GT 525M\0"
    "NVIDIA GeForce GT 530\0"
    "NVIDIA GeForce GT 540M\0"
    "NVIDIA GeForce GT 545\0"
    "NVIDIA GeForce GT 545 OEM\0"
    "NVIDIA GeForce GT 550M\0"
    "NVIDIA GeForce GT 555M\0"
    "NVIDIA GeForce GT 555M/635M\0"
    "NVIDIA GeForce GT 560M\0"
    "NVIDIA GeForce GT 610\0"
    "NVIDIA GeForce GT 620\0"
    "NVIDIA GeForce GT 620 OEM\0"
    "NVIDIA GeForce GT 620M\0"
    "NVIDIA GeForce GT 620M/630M/635M/640M LE\0"
    "NVIDIA GeForce GT 625 OEM\0"
    "NVIDIA GeForce GT 630\0"
    "NVIDIA GeForce GT 630 OEM\0"
    "NVIDIA GeForce GT 630 Rev. 2\0"
    "NVIDIA GeForce GT 635\0"
    "NVIDIA GeForce GT 635M\0"
    "NVIDIA GeForce GT 640\0"
    "NVIDIA GeForce GT 640 OEM\0"
    "NVIDIA GeForce GT 640 Rev. 2\0"
    "NVIDIA GeForce GT 640M\0"
    "NVIDIA GeForce GT 640M LE\0"
    "NVIDIA GeForce GT 640M Mac Edition\0"
    "NVIDIA GeForce GT 645 OEM\0"
    "NVIDIA GeForce GT 645M\0"
    "NVIDIA GeForce GT 650M\0"
    "NVIDIA GeForce GT 650M Mac Edition\0"
    "NVIDIA GeForce GT 705\0"
    "NVIDIA GeForce GT 710\0"
    "NVIDIA GeForce GT 720\0"
    "NVIDIA GeForce GT 720M\0"
    "NVIDIA GeForce GT 730\0"
    "NVIDIA GeForce GT 730M\0"
    "NVIDIA GeForce GT 735M\0"
    "NVIDIA GeForce GT 740\0"
    "NVIDIA GeForce GT 740M\0"
    "NVIDIA GeForce GT 745M\0"
    "NVIDIA GeForce GT 750M\0"
    "NVIDIA GeForce GT 750M Mac Edition\0"
    "NVIDIA GeForce GT 755M\0"
    "NVIDIA GeForce GT 755M Mac Edition\0"
    "NVIDIA GeForce GTS 150M\0"
    "NVIDIA GeForce GTS 160M\0"
    "NVIDIA GeForce GTS 240\0"
    "NVIDIA GeForce GTS 250\0"
    "NVIDIA GeForce GTS 250M\0"
    "NVIDIA GeForce GTS 260M\0"
    "NVIDIA GeForce GTS 350M\0"
    "NVIDIA GeForce GTS 360M\0"
    "NVIDIA GeForce GTS 450\0"
    "NVIDIA GeForce GTS 450 OEM\0"
    "NVIDIA GeForce GTS 450 Rev. 2\0"
    "NVIDIA GeForce GTS 450 Rev. 3\0"
    "NVIDIA GeForce GTX 1050\0"
    "NVIDIA GeForce GTX 1050 3 GB Max-Q\0"
    "NVIDIA GeForce GTX 1050 3GB\0"
    "NVIDIA GeForce GTX 1050 Mobile\0"
    "NVIDIA GeForce GTX 1050 Ti\0"
    "NVIDIA GeForce GTX 1050 Ti Max-Q\0"
    "NVIDIA GeForce GTX 1050 Ti Mobile\0"
    "NVIDIA GeForce GTX 1060 3GB\0"
    "NVIDIA GeForce GTX 1060 5GB\0"
    "NVIDIA GeForce GTX 1060 6GB\0"
    "NVIDIA GeForce GTX 1060 6GB Rev. 2\0"
    "NVIDIA GeForce GTX 1060 Mobile\0"
    "NVIDIA GeForce GTX 1060 Mobile 6GB\0"
    "NVIDIA GeForce GTX 1060 Mobile Rev. 2\0"
    "NVIDIA GeForce GTX 1070\0"
    "NVIDIA GeForce GTX 1070 Engineering Sample\0"
    "NVIDIA GeForce GTX 1070 Mobile\0"
    "NVIDIA GeForce GTX 1070 Ti\0"
    "NVIDIA GeForce GTX 1080\0"
    "NVIDIA GeForce GTX 1080 Mobile\0"
    "NVIDIA GeForce GTX 1080 Ti\0"
    "NVIDIA GeForce GTX 1080 Ti 10GB\0"
    "NVIDIA GeForce GTX 1630\0"
    "NVIDIA GeForce GTX 1650\0"
    "NVIDIA GeForce GTX 1650 Mobile\0"
    "NVIDIA GeForce GTX 1650 Mobile / Max-Q\0"
    "NVIDIA GeForce GTX 1650 Mobile Refresh\0"
    "NVIDIA GeForce GTX 1650 SUPER\0"
    "NVIDIA GeForce GTX 1650 Ti Mobile\0"
    "NVIDIA GeForce GTX 1660\0"
    "NVIDIA GeForce GTX 1660 SUPER\0"
    "NVIDIA GeForce GTX 1660 Ti\0"
    "NVIDIA GeForce GTX 1660 Ti Mobile\0"
    "NVIDIA GeForce GTX 2080 Engineering Sample\0"
    "NVIDIA GeForce GTX 260\0"
    "NVIDIA GeForce GTX 260M\0"
    "NVIDIA GeForce GTX 275\0"
    "NVIDIA GeForce GTX 280\0"
    "NVIDIA GeForce GTX 280M\0"
    "NVIDIA GeForce GTX 285\0"
    "NVIDIA GeForce GTX 285M\0"
    "NVIDIA GeForce GTX 295\0"
    "NVIDIA GeForce GTX 460\0"
    "NVIDIA GeForce GTX 460 OEM\0"
    "NVIDIA GeForce GTX 460 SE\0"
    "NVIDIA GeForce GTX 460 SE v2\0"
    "NVIDIA GeForce GTX 460 v2\0"
    "NVIDIA GeForce GTX 460M\0"
    "NVIDIA GeForce GTX 465\0"
    "NVIDIA GeForce GTX 470\0"
    "NVIDIA GeForce GTX 470M\0"
    "NVIDIA GeForce GTX 480\0"
    "NVIDIA GeForce GTX 480M\0"
    "NVIDIA GeForce GTX 485M\0"
    "NVIDIA GeForce GTX 550 Ti\0"
    "NVIDIA GeForce GTX 555\0"
    "NVIDIA GeForce GTX 560\0"
    "NVIDIA GeForce GTX 560 OEM\0"
    "NVIDIA GeForce GTX 560 SE\0"
    "NVIDIA GeForce GTX 560 Ti\0"
    "NVIDIA GeForce GTX 560 Ti 448 Cores\0"
    "NVIDIA GeForce GTX 560 Ti OEM\0"
    "NVIDIA GeForce GTX 570\0"
    "NVIDIA GeForce GTX 570 Rev. 2\0"
    "NVIDIA GeForce GTX 570M\0"
    "NVIDIA GeForce GTX 580\0"
    "NVIDIA GeForce GTX 580 Rev. 2\0"
    "NVIDIA GeForce GTX 580M\0"
    "NVIDIA GeForce GTX 590\0"
    "NVIDIA GeForce GTX 645 OEM\0"
    "NVIDIA GeForce GTX 650\0"
    "NVIDIA GeForce GTX 650 OEM\0"
    "NVIDIA GeForce GTX 650 Ti\0"
    "NVIDIA GeForce GTX 650 Ti Boost\0"
    "NVIDIA GeForce GTX 650 Ti OEM\0"
    "NVIDIA GeForce GTX 660\0"
    "NVIDIA GeForce GTX 660 OEM\0"
    "NVIDIA GeForce GTX 660 Rev. 2\0"
    "NVIDIA GeForce GTX 660 Ti\0"
    "NVIDIA GeForce GTX 660M\0"
    "NVIDIA GeForce GTX 660M Mac Edition\0"
    "NVIDIA GeForce GTX 670\0"
    "NVIDIA GeForce GTX 670M\0"
    "NVIDIA GeForce GTX 670MX\0"
    "NVIDIA GeForce GTX 675M\0"
    "NVIDIA GeForce GTX 675MX\0"
    "NVIDIA GeForce GTX 675MX Mac Edition\0"
    "NVIDIA GeForce GTX 680\0"
    "NVIDIA GeForce GTX 680M\0"
    "NVIDIA GeForce GTX 680MX\0"
    "NVIDIA GeForce GTX 690\0"
    "NVIDIA GeForce GTX 745\0"
    "NVIDIA GeForce GTX 750\0"
    "NVIDIA GeForce GTX 750 Ti\0"
    "NVIDIA GeForce GTX 750 v2\0"
    "NVIDIA GeForce GTX 760\0"
    "NVIDIA GeForce GTX 760 OEM\0"
    "NVIDIA GeForce GTX 760 Rev. 2\0"
    "NVIDIA GeForce GTX 760 Ti\0"
    "NVIDIA GeForce GTX 760 Ti OEM\0"
    "NVIDIA GeForce GTX 760M\0"
    "NVIDIA GeForce GTX 765M\0"
    "NVIDIA GeForce GTX 770\0"
    "NVIDIA GeForce GTX 770M\0"
    "NVIDIA GeForce GTX 775M Mac Edition\0"
    "NVIDIA GeForce GTX 780\0"
    "NVIDIA GeForce GTX 780 Rev. 2\0"
    "NVIDIA GeForce GTX 780 Ti\0"
    "NVIDIA GeForce GTX 780 Ti 6GB\0"
    "NVIDIA GeForce GTX 780M\0"
    "NVIDIA GeForce GTX 780M Mac Edition\0"
    "NVIDIA GeForce GTX 850M\0"
    "NVIDIA GeForce GTX 860M\0"
    "NVIDIA GeForce GTX 870M\0"
    "NVIDIA GeForce GTX 880M\0"
    "NVIDIA GeForce GTX 950\0"
    "NVIDIA GeForce GTX 950M\0"
    "NVIDIA GeForce GTX 960\0"
    "NVIDIA GeForce GTX 960 FAKE\0"
    "NVIDIA GeForce GTX 960 OEM\0"
    "NVIDIA GeForce GTX 960 OEM / 970M\0"
    "NVIDIA GeForce GTX 960M\0"
    "NVIDIA GeForce GTX 965M\0"
    "NVIDIA GeForce GTX 970\0"
    "NVIDIA GeForce GTX 970M\0"
    "NVIDIA GeForce GTX 980\0"
    "NVIDIA GeForce GTX 980 Engineering Sample\0"
    "NVIDIA GeForce GTX 980 Mobile\0"
    "NVIDIA GeForce GTX 980 Ti\0"
    "NVIDIA GeForce GTX 980M\0"
    "NVIDIA GeForce GTX TITAN\0"
    "NVIDIA GeForce GTX TITAN Black\0"
    "NVIDIA GeForce GTX TITAN X\0"
    "NVIDIA GeForce GTX TITAN Z\0"
    "NVIDIA GeForce GTX Titan LE\0"
    "NVIDIA GeForce Go 6100\0"
    "NVIDIA GeForce Go 6150\0"
    "NVIDIA GeForce Go 6200\0"
    "NVIDIA GeForce Go 6400\0"
    "NVIDIA GeForce Go 6600\0"
    "NVIDIA GeForce Go 6600 GT\0"
    "NVIDIA GeForce Go 6800\0"
    "NVIDIA GeForce Go 6800 Ultra\0"
    "NVIDIA GeForce Go 7200\0"
    "NVIDIA GeForce Go 7400\0"
    "NVIDIA GeForce Go 7450\0"
    "NVIDIA GeForce Go 7600\0"
    "NVIDIA GeForce Go 7600 GT\0"
    "NVIDIA GeForce Go 7700\0"
    "NVIDIA GeForce Go 7800\0"
    "NVIDIA GeForce Go 7800 GTX\0"
    "NVIDIA GeForce Go 7900 GS\0"
    "NVIDIA GeForce Go 7900 GTX\0"
    "NVIDIA GeForce Go 7900 SE\0"
    "NVIDIA GeForce Go 7950 GTX\0"
    "NVIDIA GeForce Go6200 TE / 6600 TE\0"
    "NVIDIA GeForce K340 USM\0"
    "NVIDIA GeForce MX110\0"
    "NVIDIA GeForce MX130\0"
    "NVIDIA GeForce MX150\0"
    "NVIDIA GeForce MX230\0"
    "NVIDIA GeForce MX250\0"
    "NVIDIA GeForce MX330\0"
    "NVIDIA GeForce MX350\0"
    "NVIDIA GeForce MX450\0"
    "NVIDIA GeForce MX550\0"
    "NVIDIA GeForce MX570\0"
    "NVIDIA GeForce MX570 A\0"
    "NVIDIA GeForce PCX 4300\0"
    "NVIDIA GeForce PCX 5750\0"
    "NVIDIA GeForce PCX 5900\0"
    "NVIDIA GeForce RTX 2050\0"
    "NVIDIA GeForce RTX 2060\0"
    "NVIDIA GeForce RTX 2060 12GB\0"
    "NVIDIA GeForce RTX 2060 Max-Q\0"
    "NVIDIA GeForce RTX 2060 Mobile\0"
    "NVIDIA GeForce RTX 2060 Rev. A\0"
    "NVIDIA GeForce RTX 2060 SUPER\0"
    "NVIDIA GeForce RTX 2070\0"
    "NVIDIA GeForce RTX 2070 Mobile\0"
    "NVIDIA GeForce RTX 2070 Mobile / Max-Q\0"
    "NVIDIA GeForce RTX 2070 Mobile / Max-Q Refresh\0"
    "NVIDIA GeForce RTX 2070 Rev. A\0"
    "NVIDIA GeForce RTX 2070 SUPER\0"
    "NVIDIA GeForce RTX 2070 SUPER Mobile / Max-Q\0"
    "NVIDIA GeForce RTX 2080\0"
    "NVIDIA GeForce RTX 2080 Mobile\0"
    "NVIDIA GeForce RTX 2080 Rev. A\0"
    "NVIDIA GeForce RTX 2080 SUPER\0"
    "NVIDIA GeForce RTX 2080 SUPER Mobile / Max-Q\0"
    "NVIDIA GeForce RTX 2080 Ti\0"
    "NVIDIA GeForce RTX 2080 Ti 12GB\0"
    "NVIDIA GeForce RTX 2080 Ti 12GB Engineering Sample\0"
    "NVIDIA GeForce RTX 2080 Ti Engineering Sample\0"
    "NVIDIA GeForce RTX 2080 Ti Rev. A\0"
    "NVIDIA GeForce RTX 3050 4GB\0"
    "NVIDIA GeForce RTX 3050 4GB Laptop GPU\0"
    "NVIDIA GeForce RTX 3050 6GB\0"
    "NVIDIA GeForce RTX 3050 6GB Laptop GPU\0"
    "NVIDIA GeForce RTX 3050 8GB\0"
    "NVIDIA GeForce RTX 3050 A Laptop GPU\0"
    "NVIDIA GeForce RTX 3050 Engineering Sample\0"
    "NVIDIA GeForce RTX 3050 Mobile\0"
    "NVIDIA GeForce RTX 3050 OEM\0"
    "NVIDIA GeForce RTX 3050 Ti Mobile\0"
    "NVIDIA GeForce RTX 3050 Ti Mobile / Max-Q\0"
    "NVIDIA GeForce RTX 3060\0"
    "NVIDIA GeForce RTX 3060 12GB Rev. 2\0"
    "NVIDIA GeForce RTX 3060 8GB\0"
    "NVIDIA GeForce RTX 3060 Engineering Sample\0"
    "NVIDIA GeForce RTX 3060 Laptop GPU\0"
    "NVIDIA GeForce RTX 3060 Lite Hash Rate\0"
    "NVIDIA GeForce RTX 3060 Mobile / Max-Q\0"
    "NVIDIA GeForce RTX 3060 Ti\0"
    "NVIDIA GeForce RTX 3060 Ti GDDR6X\0"
    "NVIDIA GeForce RTX 3060 Ti Lite Hash Rate\0"
    "NVIDIA GeForce RTX 3070\0"
    "NVIDIA GeForce RTX 3070 Engineering Sample\0"
    "NVIDIA GeForce RTX 3070 GDDR6X\0"
    "NVIDIA GeForce RTX 3070 Lite Hash Rate\0"
    "NVIDIA GeForce RTX 3070 Mobile / Max-Q\0"
    "NVIDIA GeForce RTX 3070 Ti\0"
    "NVIDIA GeForce RTX 3080\0"
    "NVIDIA GeForce RTX 3080 11GB / 12GB Engineering Sample\0"
    "NVIDIA GeForce RTX 3080 12GB\0"
    "NVIDIA GeForce RTX 3080 Lite Hash Rate\0"
    "NVIDIA GeForce RTX 3080 Mobile / Max-Q 8GB/16GB\0"
    "NVIDIA GeForce RTX 3080 Ti\0"
    "NVIDIA GeForce RTX 3080 Ti 20GB\0"
    "NVIDIA GeForce RTX 3080 Ti Laptop GPU\0"
    "NVIDIA GeForce RTX 3080 Ti Mobile\0"
    "NVIDIA GeForce RTX 3090\0"
    "NVIDIA GeForce RTX 3090 Engineering Sample\0"
    "NVIDIA GeForce RTX 3090 Ti\0"
    "NVIDIA GeForce RTX 30x0 Engineering Sample\0"
    "NVIDIA GeForce RTX 4050 Max-Q / Mobile\0"
    "NVIDIA GeForce RTX 4060\0"
    "NVIDIA GeForce RTX 4060 Max-Q / Mobile\0"
    "NVIDIA GeForce RTX 4060 Ti\0"
    "NVIDIA GeForce RTX 4060 Ti 16GB\0"
    "NVIDIA GeForce RTX 4070\0"
    "NVIDIA GeForce RTX 4070 Max-Q / Mobile\0"
    "NVIDIA GeForce RTX 4070 SUPER\0"
    "NVIDIA GeForce RTX 4070 Ti\0"
    "NVIDIA GeForce RTX 4070 Ti SUPER\0"
    "NVIDIA GeForce RTX 4080\0"
    "NVIDIA GeForce RTX 4080 Max-Q / Mobile\0"
    "NVIDIA GeForce RTX 4080 SUPER\0"
    "NVIDIA GeForce RTX 4090\0"
    "NVIDIA GeForce RTX 4090 D\0"
    "NVIDIA GeForce RTX 4090 Laptop GPU\0"
    "NVIDIA GeForce RTX 4090 Ti\0"
    "NVIDIA GeForce RTX 5050\0"
    "NVIDIA GeForce RTX 5050 Max-Q / Mobile\0"
    "NVIDIA GeForce RTX 5060\0"
    "NVIDIA GeForce RTX 5060 Max-Q / Mobile\0"
    "NVIDIA GeForce RTX 5060 Ti\0"
    "NVIDIA GeForce RTX 5070\0"
    "NVIDIA GeForce RTX 5070 Max-Q / Mobile\0"
    "NVIDIA GeForce RTX 5070 SUPER\0"
    "NVIDIA GeForce RTX 5070 Ti\0"
    "NVIDIA GeForce RTX 5070 Ti Mobile\0"
    "NVIDIA GeForce RTX 5080\0"
    "NVIDIA GeForce RTX 5080 Max-Q / Mobile\0"
    "NVIDIA GeForce RTX 5090\0"
    "NVIDIA GeForce RTX 5090 D\0"
    "NVIDIA GeForce RTX 5090 D V2\0"
    "NVIDIA GeForce RTX 5090 Max-Q / Mobile\0"
    "NVIDIA GeForce2 GTS/Pro\0"
    "NVIDIA GeForce2 Go\0"
    "NVIDIA GeForce2 MX\0"
    "NVIDIA GeForce2 MX/MX 400\0"
    "NVIDIA GeForce2 MX200\0"
    "NVIDIA GeForce2 Ti\0"
    "NVIDIA GeForce2 Ultra\0"
    "NVIDIA GeForce3\0"
    "NVIDIA GeForce3 Ti 200\0"
    "NVIDIA GeForce3 Ti 500\0"
    "NVIDIA GeForce4 420 Go\0"
    "NVIDIA GeForce4 420 Go 32M\0"
    "NVIDIA GeForce4 440 Go\0"
    "NVIDIA GeForce4 440 Go 64M\0"
    "NVIDIA GeForce4 448 Go\0"
    "NVIDIA GeForce4 460 Go\0"
    "NVIDIA GeForce4 488 Go\0"
    "NVIDIA GeForce4 MX\0"
    "NVIDIA GeForce4 MX 4000\0"
    "NVIDIA GeForce4 MX 420\0"
    "NVIDIA GeForce4 MX 420 AGP 8x\0"
    "NVIDIA GeForce4 MX 440\0"
    "NVIDIA GeForce4 MX 440 AGP 8x\0"
    "NVIDIA GeForce4 MX 440-SE\0"
    "NVIDIA GeForce4 MX 440SE AGP 8x\0"
    "NVIDIA GeForce4 MX 460\0"
    "NVIDIA GeForce4 MX IGP\0"
    "NVIDIA GeForce4 MX with AGP8X (Mac)\0"
    "NVIDIA GeForce4 Ti\0"
    "NVIDIA GeForce4 Ti 4200\0"
    "NVIDIA GeForce4 Ti 4200 AGP 8x\0"
    "NVIDIA GeForce4 Ti 4200 Go AGP 8x\0"
    "NVIDIA GeForce4 Ti 4400\0"
    "NVIDIA GeForce4 Ti 4600\0"
    "NVIDIA GeForce4 Ti 4800\0"
    "NVIDIA GeForce4 Ti 4800 SE\0"
    "NVIDIA Geforce RTX 3050\0"
    "NVIDIA Geforce RTX 3070 Ti Laptop GPU\0"
    "NVIDIA Graphics Device ES-A\0"
    "NVIDIA H100\0"
    "NVIDIA H100 96GB\0"
    "NVIDIA H100 CNX\0"
    "NVIDIA H100 GH3\0"
    "NVIDIA H100 SXM5 64GB\0"
    "NVIDIA H100 SXM5 80GB\0"
    "NVIDIA H100 SXM5 94GB\0"
    "NVIDIA H100 SXM5 96GB\0"
    "NVIDIA H100L 94GB\0"
    "NVIDIA H20\0"
    "NVIDIA H20 HBM3e\0"
    "NVIDIA H20 NVL16\0"
    "NVIDIA H200 NVL\0"
    "NVIDIA H200 SXM 141GB\0"
    "NVIDIA H20B\0"
    "NVIDIA H800\0"
    "NVIDIA H800L 94GB\0"
    "NVIDIA HGX B200 168GB\0"
    "NVIDIA HGX GB200\0"
    "NVIDIA HICx16 + Graphics\0"
    "NVIDIA INT SKU\0"
    "NVIDIA ION\0"
    "NVIDIA ION 2\0"
    "NVIDIA ION LE\0"
    "NVIDIA Initial Dev ID B\0"
    "NVIDIA Initial DevID\0"
    "NVIDIA JMJWOA-Generic-GPU\0"
    "NVIDIA Jetson AGX Thor\0"
    "NVIDIA L16\0"
    "NVIDIA L2\0"
    "NVIDIA L20\0"
    "NVIDIA L30\0"
    "NVIDIA L4\0"
    "NVIDIA L40\0"
    "NVIDIA L40 CNX\0"
    "NVIDIA L40G\0"
    "NVIDIA L40S\0"
    "NVIDIA N13P-GS-W\0"
    "NVIDIA N14P-GS\0"
    "NVIDIA NB1G\0"
    "NVIDIA NB1Q\0"
    "NVIDIA NV1 Series\0"
    "NVIDIA NVS 1000\0"
    "NVIDIA NVS 2100M\0"
    "NVIDIA NVS 300\0"
    "NVIDIA NVS 310\0"
    "NVIDIA NVS 3100M\0"
    "NVIDIA NVS 315\0"
    "NVIDIA NVS 4200M\0"
    "NVIDIA NVS 510\0"
    "NVIDIA NVS 5100M\0"
    "NVIDIA NVS 5200M\0"
    "NVIDIA NVS 5400M\0"
    "NVIDIA NVS 810\0"
    "NVIDIA P102-100\0"
    "NVIDIA P104-100\0"
    "NVIDIA P104-101\0"
    "NVIDIA P106-090\0"
    "NVIDIA P106-100\0"
    "NVIDIA P106M\0"
    "NVIDIA PG137\0"
    "NVIDIA PG160 SKU18\0"
    "NVIDIA PG189 SKU600\0"
    "NVIDIA PG506-232\0"
    "NVIDIA Q12U-1\0"
    "NVIDIA Quadro\0"
    "NVIDIA Quadro 1000M\0"
    "NVIDIA Quadro 2000\0"
    "NVIDIA Quadro 2000M\0"
    "NVIDIA Quadro 3000M\0"
    "NVIDIA Quadro 400\0"
    "NVIDIA Quadro 4000\0"
    "NVIDIA Quadro 4000M\0"
    "NVIDIA Quadro 410\0"
    "NVIDIA Quadro 4100\0"
    "NVIDIA Quadro 5000\0"
    "NVIDIA Quadro 5000M\0"
    "NVIDIA Quadro 500M\0"
    "NVIDIA Quadro 5010M\0"
    "NVIDIA Quadro 600\0"
    "NVIDIA Quadro 6000\0"
    "NVIDIA Quadro 7000\0"
    "NVIDIA Quadro CX\0"
    "NVIDIA Quadro DCC\0"
    "NVIDIA Quadro FX 1000\0"
    "NVIDIA Quadro FX 1100\0"
    "NVIDIA Quadro FX 1300\0"
    "NVIDIA Quadro FX 1400\0"
    "NVIDIA Quadro FX 1500\0"
    "NVIDIA Quadro FX 1500M\0"
    "NVIDIA Quadro FX 1600M\0"
    "NVIDIA Quadro FX 1700\0"
    "NVIDIA Quadro FX 1700M\0"
    "NVIDIA Quadro FX 1800\0"
    "NVIDIA Quadro FX 1800M\0"
    "NVIDIA Quadro FX 2000\0"
    "NVIDIA Quadro FX 2500M\0"
    "NVIDIA Quadro FX 2700M\0"
    "NVIDIA Quadro FX 2800M\0"
    "NVIDIA Quadro FX 3000\0"
    "NVIDIA Quadro FX 330/GeForce PCX 5300\0"
    "NVIDIA Quadro FX 3400/4400\0"
    "NVIDIA Quadro FX 3450/4000 SDI\0"
    "NVIDIA Quadro FX 350\0"
    "NVIDIA Quadro FX 3500\0"
    "NVIDIA Quadro FX 350M\0"
    "NVIDIA Quadro FX 3600M\0"
    "NVIDIA Quadro FX 360M\0"
    "NVIDIA Quadro FX 370\0"
    "NVIDIA Quadro FX 370 LP\0"
    "NVIDIA Quadro FX 3700\0"
    "NVIDIA Quadro FX 3700M\0"
    "NVIDIA Quadro FX 370M\0"
    "NVIDIA Quadro FX 380\0"
    "NVIDIA Quadro FX 380 LP\0"
    "NVIDIA Quadro FX 3800\0"
    "NVIDIA Quadro FX 3800M\0"
    "NVIDIA Quadro FX 380M\0"
    "NVIDIA Quadro FX 4000\0"
    "NVIDIA Quadro FX 4500\0"
    "NVIDIA Quadro FX 4500 X2\0"
    "NVIDIA Quadro FX 4600\0"
    "NVIDIA Quadro FX 4700 X2\0"
    "NVIDIA Quadro FX 4800\0"
    "NVIDIA Quadro FX 540\0"
    "NVIDIA Quadro FX 550\0"
    "NVIDIA Quadro FX 5500\0"
    "NVIDIA Quadro FX 550M\0"
    "NVIDIA Quadro FX 560\0"
    "NVIDIA Quadro FX 5600\0"
    "NVIDIA Quadro FX 570\0"
    "NVIDIA Quadro FX 570M\0"
    "NVIDIA Quadro FX 580\0"
    "NVIDIA Quadro FX 5800\0"
    "NVIDIA Quadro FX 700\0"
    "NVIDIA Quadro FX 770M\0"
    "NVIDIA Quadro FX 880M\0"
    "NVIDIA Quadro FX Go1000\0"
    "NVIDIA Quadro FX Go1400\0"
    "NVIDIA Quadro FX Go700\0"
    "NVIDIA Quadro GP100\0"
    "NVIDIA Quadro GV100\0"
    "NVIDIA Quadro K1000M\0"
    "NVIDIA Quadro K1100M\0"
    "NVIDIA Quadro K1200\0"
    "NVIDIA Quadro K2000\0"
    "NVIDIA Quadro K2000D\0"
    "NVIDIA Quadro K2000M\0"
    "NVIDIA Quadro K2100M\0"
    "NVIDIA Quadro K2200\0"
    "NVIDIA Quadro K2200M\0"
    "NVIDIA Quadro K3000M\0"
    "NVIDIA Quadro K3100M\0"
    "NVIDIA Quadro K4000\0"
    "NVIDIA Quadro K4000M\0"
    "NVIDIA Quadro K4100M\0"
    "NVIDIA Quadro K420\0"
    "NVIDIA Quadro K4200\0"
    "NVIDIA Quadro K5000\0"
    "NVIDIA Quadro K5000M\0"
    "NVIDIA Quadro K500M\0"
    "NVIDIA Quadro K5100M\0"
    "NVIDIA Quadro K510M\0"
    "NVIDIA Quadro K5200\0"
    "NVIDIA Quadro K600\0"
    "NVIDIA Quadro K6000\0"
    "NVIDIA Quadro K610M\0"
    "NVIDIA Quadro K620\0"
    "NVIDIA Quadro K620M / Quadro M500M\0"
    "NVIDIA Quadro M1000M\0"
    "NVIDIA Quadro M1200 Mobile\0"
    "NVIDIA Quadro M2000\0"
    "NVIDIA Quadro M2000M\0"
    "NVIDIA Quadro M2200 Mobile\0"
    "NVIDIA Quadro M3000M\0"
    "NVIDIA Quadro M4000\0"
    "NVIDIA Quadro M4000M\0"
    "NVIDIA Quadro M5000\0"
    "NVIDIA Quadro M5000M / M5000 SE\0"
    "NVIDIA Quadro M520 Mobile\0"
    "NVIDIA Quadro M5500\0"
    "NVIDIA Quadro M6000\0"
    "NVIDIA Quadro M6000 24GB\0"
    "NVIDIA Quadro M600M\0"
    "NVIDIA Quadro M620 Mobile\0"
    "NVIDIA Quadro NVS\0"
    "NVIDIA Quadro NVS 110M\0"
    "NVIDIA Quadro NVS 110M/GeForce Go 7300\0"
    "NVIDIA Quadro NVS 120M\0"
    "NVIDIA Quadro NVS 130M\0"
    "NVIDIA Quadro NVS 135M\0"
    "NVIDIA Quadro NVS 140M\0"
    "NVIDIA Quadro NVS 150M\0"
    "NVIDIA Quadro NVS 160M\0"
    "NVIDIA Quadro NVS 210S/GeForce 6150LE\0"
    "NVIDIA Quadro NVS 280 SD\0"
    "NVIDIA Quadro NVS 285\0"
    "NVIDIA Quadro NVS 290\0"
    "NVIDIA Quadro NVS 295\0"
    "NVIDIA Quadro NVS 300M\0"
    "NVIDIA Quadro NVS 320M\0"
    "NVIDIA Quadro NVS 420\0"
    "NVIDIA Quadro NVS 4200M\0"
    "NVIDIA Quadro NVS 440\0"
    "NVIDIA Quadro NVS 450\0"
    "NVIDIA Quadro P1000\0"
    "NVIDIA Quadro P1000 Mobile\0"
    "NVIDIA Quadro P2000\0"
    "NVIDIA Quadro P2000 Mobile\0"
    "NVIDIA Quadro P2000 Mobile / DRIVE PX 2 AutoChauffeur\0"
    "NVIDIA Quadro P2200\0"
    "NVIDIA Quadro P3000 Mobile\0"
    "NVIDIA Quadro P3200 Mobile\0"
    "NVIDIA Quadro P400\0"
    "NVIDIA Quadro P4000\0"
    "NVIDIA Quadro P4000 Mobile\0"
    "NVIDIA Quadro P4200 Mobile\0"
    "NVIDIA Quadro P500 Mobile\0"
    "NVIDIA Quadro P5000\0"
    "NVIDIA Quadro P5000 Mobile\0"
    "NVIDIA Quadro P520\0"
    "NVIDIA Quadro P5200 Mobile\0"
    "NVIDIA Quadro P600\0"
    "NVIDIA Quadro P600 Mobile\0"
    "NVIDIA Quadro P6000\0"
    "NVIDIA Quadro P620\0"
    "NVIDIA Quadro Plex 2200 D2\0"
    "NVIDIA Quadro Plex 2200 S4\0"
    "NVIDIA Quadro RTX 3000 Mobile / Max-Q\0"
    "NVIDIA Quadro RTX 3000 Mobile Refresh\0"
    "NVIDIA Quadro RTX 4000\0"
    "NVIDIA Quadro RTX 4000 Mobile / Max-Q\0"
    "NVIDIA Quadro RTX 5000\0"
    "NVIDIA Quadro RTX 5000 Mobile / Max-Q\0"
    "NVIDIA Quadro RTX 5000 Mobile Refresh\0"
    "NVIDIA Quadro RTX 6000\0"
    "NVIDIA Quadro RTX 6000/8000\0"
    "NVIDIA Quadro T1000 Mobile\0"
    "NVIDIA Quadro T2000 Mobile / Max-Q\0"
    "NVIDIA Quadro T400 Mobile\0"
    "NVIDIA Quadro T500 Mobile\0"
    "NVIDIA Quadro VX 200\0"
    "NVIDIA Quadro2 MXR/EX/Go\0"
    "NVIDIA Quadro2 Pro\0"
    "NVIDIA Quadro4 380 XGL\0"
    "NVIDIA Quadro4 500 GoGL\0"
    "NVIDIA Quadro4 550 XGL\0"
    "NVIDIA Quadro4 580 XGL\0"
    "NVIDIA Quadro4 700 XGL\0"
    "NVIDIA Quadro4 750 XGL\0"
    "NVIDIA Quadro4 780 XGL\0"
    "NVIDIA Quadro4 900 XGL\0"
    "NVIDIA Quadro4 980 XGL\0"
    "NVIDIA Quadro4 Go700\0"
    "NVIDIA RTX 1000 Ada Generation Laptop GPU\0"
    "NVIDIA RTX 2000 / 2000E Ada Generation\0"
    "NVIDIA RTX 2000 Ada Generation Embedded GPU\0"
    "NVIDIA RTX 2000 Ada Generation Laptop GPU\0"
    "NVIDIA RTX 3000 Ada Generation Embedded GPU\0"
    "NVIDIA RTX 3000 Ada Generation Laptop GPU\0"
    "NVIDIA RTX 3500 Ada Generation Embedded GPU\0"
    "NVIDIA RTX 3500 Ada Generation Laptop GPU\0"
    "NVIDIA RTX 4000 Ada Generation\0"
    "NVIDIA RTX 4000 Ada Generation Embedded GPU\0"
    "NVIDIA RTX 4000 Ada Generation Laptop GPU\0"
    "NVIDIA RTX 4000 SFF Ada Generation\0"
    "NVIDIA RTX 4500 Ada Generation\0"
    "NVIDIA RTX 500 Ada Generation Laptop GPU\0"
    "NVIDIA RTX 5000 Ada Generation\0"
    "NVIDIA RTX 5000 Ada Generation Embedded GPU\0"
    "NVIDIA RTX 5000 Ada Generation Laptop GPU\0"
    "NVIDIA RTX 5880 Ada Generation\0"
    "NVIDIA RTX 6000 Ada Generation\0"
    "NVIDIA RTX 6000D\0"
    "NVIDIA RTX A1000\0"
    "NVIDIA RTX A1000 6GB Laptop GPU\0"
    "NVIDIA RTX A1000 Embedded GPU\0"
    "NVIDIA RTX A1000 Laptop GPU\0"
    "NVIDIA RTX A2000\0"
    "NVIDIA RTX A2000 12GB\0"
    "NVIDIA RTX A2000 8GB Laptop GPU\0"
    "NVIDIA RTX A2000 Embedded GPU\0"
    "NVIDIA RTX A2000 Mobile\0"
    "NVIDIA RTX A3000 12GB Laptop GPU\0"
    "NVIDIA RTX A3000 Laptop GPU\0"
    "NVIDIA RTX A3000 Mobile\0"
    "NVIDIA RTX A4 Mobile\0"
    "NVIDIA RTX A400\0"
    "NVIDIA RTX A4000\0"
    "NVIDIA RTX A4000 Mobile\0"
    "NVIDIA RTX A4000H\0"
    "NVIDIA RTX A4500\0"
    "NVIDIA RTX A4500 Embedded GPU\0"
    "NVIDIA RTX A4500 Laptop GPU\0"
    "NVIDIA RTX A500 Embedded GPU\0"
    "NVIDIA RTX A500 Laptop GPU\0"
    "NVIDIA RTX A5000\0"
    "NVIDIA RTX A5000 Mobile\0"
    "NVIDIA RTX A5500\0"
    "NVIDIA RTX A5500 Laptop GPU\0"
    "NVIDIA RTX A6000\0"
    "NVIDIA RTX PRO 1000 Blackwell Generation Laptop GPU\0"
    "NVIDIA RTX PRO 2000 Blackwell\0"
    "NVIDIA RTX PRO 2000 Blackwell Embedded GPU\0"
    "NVIDIA RTX PRO 2000 Blackwell Generation Laptop GPU\0"
    "NVIDIA RTX PRO 3000 Blackwell Generation Laptop GPU\0"
    "NVIDIA RTX PRO 4000 Blackwell\0"
    "NVIDIA RTX PRO 4000 Blackwell Embedded GPU\0"
    "NVIDIA RTX PRO 4000 Blackwell Generation Laptop GPU\0"
    "NVIDIA RTX PRO 4000 Blackwell SFF Edition\0"
    "NVIDIA RTX PRO 4500 Blackwell\0"
    "NVIDIA RTX PRO 4500 Blackwell Server Edition\0"
    "NVIDIA RTX PRO 500 Blackwell Embedded GPU\0"
    "NVIDIA RTX PRO 500 Blackwell Generation Laptop GPU\0"
    "NVIDIA RTX PRO 5000 Blackwell / RTX PRO 5000 72GB Blackwell\0"
    "NVIDIA RTX PRO 5000 Blackwell Embedded GPU\0"
    "NVIDIA RTX PRO 5000 Blackwell Generation Laptop GPU\0"
    "NVIDIA RTX PRO 5500 Blackwell Workstation Edition\0"
    "NVIDIA RTX PRO 6000 Blackwell Max-Q Workstation Edition\0"
    "NVIDIA RTX PRO 6000 Blackwell Server Edition\0"
    "NVIDIA RTX PRO 6000 Blackwell Workstation Edition\0"
    "NVIDIA RTX PRO 6000D Blackwell Max-Q Workstation Edition\0"
    "NVIDIA RTX PRO 6000D Blackwell Workstation Edition\0"
    "NVIDIA RTX Spark N1X (5120-core Blackwell RTX GPU)\0"
    "NVIDIA RTX Spark N1X (6144-core Blackwell RTX GPU)\0"
    "NVIDIA RTX TITAN Ada\0"
    "NVIDIA Reserved Dev ID A\0"
    "NVIDIA Reserved Dev ID B\0"
    "NVIDIA Riva 128\0"
    "NVIDIA Riva 128ZX\0"
    "NVIDIA Riva TNT\0"
    "NVIDIA Riva TNT2 / TNT2 Pro\0"
    "NVIDIA Riva TNT2 Model 64 / Model 64 Pro\0"
    "NVIDIA Riva TNT2 Ultra\0"
    "NVIDIA STG2000X-B Series\0"
    "NVIDIA Skinny Joe\0"
    "NVIDIA T1000 8GB\0"
    "NVIDIA T1200 Laptop GPU\0"
    "NVIDIA T400 4GB / T400E\0"
    "NVIDIA T4G\0"
    "NVIDIA T550 Laptop GPU\0"
    "NVIDIA T600\0"
    "NVIDIA T600 Laptop GPU\0"
    "NVIDIA T600 Mobile\0"
    "NVIDIA TITAN RTX\0"
    "NVIDIA TITAN V\0"
    "NVIDIA TITAN X Pascal\0"
    "NVIDIA TITAN Xp\0"
    "NVIDIA TS4 / B100\0"
    "NVIDIA Tegra RP iGPU\0"
    "NVIDIA Tegra on x86 (PEATRANS)\0"
    "NVIDIA Tesla C1060 / M1060\0"
    "NVIDIA Tesla C2050 / C2070\0"
    "NVIDIA Tesla C2050 / C2075\0"
    "NVIDIA Tesla C2090\0"
    "NVIDIA Tesla C870\0"
    "NVIDIA Tesla GV100 DGX1-V\0"
    "NVIDIA Tesla GV100 SXM2-16GB SKU 890\0"
    "NVIDIA Tesla K10\0"
    "NVIDIA Tesla K20\0"
    "NVIDIA Tesla K20X\0"
    "NVIDIA Tesla K20Xm\0"
    "NVIDIA Tesla K20c\0"
    "NVIDIA Tesla K20m\0"
    "NVIDIA Tesla K20s\0"
    "NVIDIA Tesla K40c\0"
    "NVIDIA Tesla K40d\0"
    "NVIDIA Tesla K40m\0"
    "NVIDIA Tesla K40s\0"
    "NVIDIA Tesla K40st\0"
    "NVIDIA Tesla K40t\0"
    "NVIDIA Tesla K8\0"
    "NVIDIA Tesla K80\0"
    "NVIDIA Tesla M10\0"
    "NVIDIA Tesla M2070\0"
    "NVIDIA Tesla M2070-Q\0"
    "NVIDIA Tesla M2075\0"
    "NVIDIA Tesla M2090\0"
    "NVIDIA Tesla M4\0"
    "NVIDIA Tesla M40\0"
    "NVIDIA Tesla M6\0"
    "NVIDIA Tesla M60\0"
    "NVIDIA Tesla P10\0"
    "NVIDIA Tesla P100 SXM2 16GB\0"
    "NVIDIA Tesla P100-DGXS-16GB\0"
    "NVIDIA Tesla P4\0"
    "NVIDIA Tesla P40\0"
    "NVIDIA Tesla P6\0"
    "NVIDIA Tesla PG500-216\0"
    "NVIDIA Tesla PG503-216\0"
    "NVIDIA Tesla Stella SXM\0"
    "NVIDIA Tesla Stella Solo\0"
    "NVIDIA Tesla T10\0"
    "NVIDIA Tesla T10 16GB / GRID RTX T10-2/T10-4/T10-8\0"
    "NVIDIA Tesla T20 Processor\0"
    "NVIDIA Tesla T4\0"
    "NVIDIA Tesla T40 24GB\0"
    "NVIDIA Tesla V100 DGXS 16GB\0"
    "NVIDIA Tesla V100 DGXS 32GB\0"
    "NVIDIA Tesla V100 FHHL 16GB\0"
    "NVIDIA Tesla V100 SXM2 16GB\0"
    "NVIDIA Tesla V100 SXM2 32GB\0"
    "NVIDIA Tesla V100 SXM3 32GB\0"
    "NVIDIA VR NVL72 / NVL4\0"
    "NVIDIA Vanta LT / Vanta / Vanta-16\0"
    "NVIDIA XGPU\0"
    "NVIDIA nForce 730a\0"
    "NVIDIA nForce 750a SLI\0"
    "NVIDIA nForce 760i SLI\0"
    "NVIDIA nForce 780a/980a SLI\0"
    "QEMU Standard VGA\0"
    "QXL paravirtual graphics\0"
    "VMware SVGA II\0"
    "Virtio GPU\0"
    ;
static const AnGPUName anGPUNames[] = {
    {0x10021114, 0xc2, 5766},
    {0x10021114, 0xc3, 5717},
    {0x10021114, 0xd2, 5766},
    {0x10021114, 0xd3, 5717},
    {0x10021114, 0xe2, 5766},
    {0x10021114, 0xe4, 5766},
    {0x10021114, 0xe5, 5717},
    {0x10021114, 0xe9, 5766},
    {0x10021114, 0xea, 5717},
    {0x10021114, 0xed, 5766},
    {0x10021114, 0xee, 5717},
    {0x10021114, 0xf2, 5766},
    {0x10021114, 0xf3, 5717},
    {0x10021114, 0xf9, 5766},
    {0x10021114, 0xfa, 5717},
    {0x10021114, 0xfc, 5766},
    {0x10021114, 0xfd, 5717},
    {0x10021114, 0x100, 5685},
    {0x10021309, 0x0, 14940},
    {0x10021309, 0x100, 14597},
    {0x1002130a, 0x0, 14574},
    {0x1002130a, 0x100, 14574},
    {0x1002130b, 0x0, 14096},
    {0x1002130b, 0x100, 14096},
    {0x1002130c, 0x0, 14940},
    {0x1002130c, 0x100, 14940},
    {0x1002130d, 0x0, 14574},
    {0x1002130d, 0x100, 14574},
    {0x1002130e, 0x0, 14187},
    {0x1002130e, 0x100, 14187},
    {0x1002130f, 0x0, 14940},
    {0x1002130f, 0xd4, 14940},
    {0x1002130f, 0xd5, 14940},
    {0x1002130f, 0xd6, 14940},
    {0x1002130f, 0xd7, 14940},
    {0x1002130f, 0x100, 14940},
    {0x10021313, 0x0, 14940},
    {0x10021313, 0xd4, 14940},
    {0x10021313, 0xd5, 14940},
    {0x10021313, 0xd6, 14940},
    {0x10021313, 0x100, 14940},
    {0x10021315, 0x0, 14187},
    {0x10021315, 0xd4, 14187},
    {0x10021315, 0xd5, 14187},
    {0x10021315, 0xd6, 14187},
    {0x10021315, 0xd7, 14187},
    {0x10021315, 0x100, 14187},
    {0x10021316, 0x0, 14187},
    {0x10021316, 0x100, 14187},
    {0x10021318, 0x0, 14187},
    {0x10021318, 0x100, 14187},
    {0x1002131b, 0x0, 14096},
    {0x1002131b, 0x100, 14096},
    {0x1002131c, 0x0, 14940},
    {0x1002131c, 0x100, 14940},
    {0x1002131d, 0x0, 14574},
    {0x1002131d, 0x100, 14574},
    {0x100213c0, 0x100, 5177},
    {0x100213db, 0x100, 4836},
    {0x100213fb, 0x100, 4836},
    {0x100213fe, 0x100, 295},
    {0x10021435, 0xae, 326},
    {0x10021435, 0x100, 306},
    {0x10021506, 0xc1, 5177},
    {0x10021506, 0xc2, 5177},
    {0x10021506, 0xc3, 5177},
    {0x10021506, 0xc4, 5177},
    {0x10021506, 0x100, 5177},
    {0x1002150e, 0xc1, 5839},
    {0x1002150e, 0xc4, 5814},
    {0x1002150e, 0xc5, 5839},
    {0x1002150e, 0xc6, 5839},
    {0x1002150e, 0xc7, 5839},
    {0x1002150e, 0xd1, 5839},
    {0x1002150e, 0xd2, 5814},
    {0x1002150e, 0xd3, 5839},
    {0x1002150e, 0xe1, 5839},
    {0x1002150e, 0xe3, 5839},
    {0x1002150e, 0xe4, 5839},
    {0x1002150e, 0xf1, 5839},
    {0x1002150e, 0xf3, 5839},
    {0x1002150e, 0x100, 5791},
    {0x1002154c, 0x100, 16083},
    {0x10021586, 0xc1, 5602},
    {0x10021586, 0xc2, 5576},
    {0x10021586, 0xc3, 5602},
    {0x10021586, 0xc4, 5576},
    {0x10021586, 0xc6, 5602},
    {0x10021586, 0xd1, 5602},
    {0x10021586, 0xd2, 5576},
    {0x10021586, 0xd4, 5576},
    {0x10021586, 0xd5, 5550},
    {0x10021586, 0x100, 6692},
    {0x100215bf, 0x0, 5525},
    {0x100215bf, 0x1, 5452},
    {0x100215bf, 0x2, 5525},
    {0x100215bf, 0x3, 5452},
    {0x100215bf, 0x5, 5452},
    {0x100215bf, 0x6, 5525},
    {0x100215bf, 0x7, 5371},
    {0x100215bf, 0x8, 5371},
    {0x100215bf, 0xc1, 5525},
    {0x100215bf, 0xc2, 5525},
    {0x100215bf, 0xc3, 5452},
    {0x100215bf, 0xc4, 5525},
    {0x100215bf, 0xc5, 5371},
    {0x100215bf, 0xc6, 5525},
    {0x100215bf, 0xc7, 5525},
    {0x100215bf, 0xc8, 5452},
    {0x100215bf, 0xc9, 5525},
    {0x100215bf, 0xca, 5371},
    {0x100215bf, 0xcb, 5452},
    {0x100215bf, 0xcc, 5371},
    {0x100215bf, 0xcd, 5452},
    {0x100215bf, 0xce, 5371},
    {0x100215bf, 0xcf, 5525},
    {0x100215bf, 0xd0, 5525},
    {0x100215bf, 0xd1, 5525},
    {0x100215bf, 0xd2, 5525},
    {0x100215bf, 0xd3, 5525},
    {0x100215bf, 0xd4, 5525},
    {0x100215bf, 0xd5, 5452},
    {0x100215bf, 0xd6, 5452},
    {0x100215bf, 0xd7, 5525},
    {0x100215bf, 0xd8, 5371},
    {0x100215bf, 0xd9, 5525},
    {0x100215bf, 0xda, 5525},
    {0x100215bf, 0xdb, 5452},
    {0x100215bf, 0xdc, 5452},
    {0x100215bf, 0xdd, 5525},
    {0x100215bf, 0xde, 5371},
    {0x100215bf, 0xdf, 5452},
    {0x100215bf, 0xf0, 5452},
    {0x100215bf, 0x100, 5332},
    {0x100215c8, 0xc1, 5371},
    {0x100215c8, 0xc2, 5371},
    {0x100215c8, 0xc3, 5371},
    {0x100215c8, 0xc4, 5371},
    {0x100215c8, 0xc5, 5371},
    {0x100215c8, 0xc6, 5371},
    {0x100215c8, 0xc7, 5371},
    {0x100215c8, 0xc8, 5371},
    {0x100215c8, 0xd1, 5371},
    {0x100215c8, 0xd2, 5371},
    {0x100215c8, 0xd3, 5371},
    {0x100215c8, 0xd4, 5371},
    {0x100215c8, 0xd5, 5371},
    {0x100215c8, 0xd6, 5371},
    {0x100215c8, 0xd7, 5371},
    {0x100215c8, 0xd8, 5371},
    {0x100215c8, 0x100, 5371},
    {0x100215d8, 0x0, 18713},
    {0x100215d8, 0x91, 20805},
    {0x100215d8, 0x92, 20758},
    {0x100215d8, 0x93, 18893},
    {0x100215d8, 0xa1, 18920},
    {0x100215d8, 0xa2, 19062},
    {0x100215d8, 0xa3, 19035},
    {0x100215d8, 0xa4, 19008},
    {0x100215d8, 0xb1, 18920},
    {0x100215d8, 0xb2, 19062},
    {0x100215d8, 0xb3, 19035},
    {0x100215d8, 0xb4, 19008},
    {0x100215d8, 0xc1, 18920},
    {0x100215d8, 0xc2, 19062},
    {0x100215d8, 0xc3, 19035},
    {0x100215d8, 0xc4, 19008},
    {0x100215d8, 0xc5, 19008},
    {0x100215d8, 0xc8, 18948},
    {0x100215d8, 0xc9, 19062},
    {0x100215d8, 0xca, 18948},
    {0x100215d8, 0xcb, 19062},
    {0x100215d8, 0xcc, 19008},
    {0x100215d8, 0xce, 19008},
    {0x100215d8, 0xcf, 20711},
    {0x100215d8, 0xd1, 18920},
    {0x100215d8, 0xd2, 19062},
    {0x100215d8, 0xd3, 19035},
    {0x100215d8, 0xd4, 19008},
    {0x100215d8, 0xd8, 18948},
    {0x100215d8, 0xd9, 19062},
    {0x100215d8, 0xda, 18948},
    {0x100215d8, 0xdb, 19062},
    {0x100215d8, 0xdc, 19008},
    {0x100215d8, 0xdd, 19008},
    {0x100215d8, 0xde, 19008},
    {0x100215d8, 0xdf, 19008},
    {0x100215d8, 0xe3, 19008},
    {0x100215d8, 0xe4, 20664},
    {0x100215d8, 0x100, 19122},
    {0x100215dd, 0x81, 20993},
    {0x100215dd, 0x82, 20946},
    {0x100215dd, 0x83, 20899},
    {0x100215dd, 0x84, 19035},
    {0x100215dd, 0x85, 20852},
    {0x100215dd, 0x86, 18948},
    {0x100215dd, 0x88, 19062},
    {0x100215dd, 0xc1, 18948},
    {0x100215dd, 0xc2, 19062},
    {0x100215dd, 0xc3, 18976},
    {0x100215dd, 0xc4, 19062},
    {0x100215dd, 0xc5, 19008},
    {0x100215dd, 0xc6, 18948},
    {0x100215dd, 0xc8, 19062},
    {0x100215dd, 0xc9, 18948},
    {0x100215dd, 0xca, 19062},
    {0x100215dd, 0xcb, 19008},
    {0x100215dd, 0xcc, 19035},
    {0x100215dd, 0xce, 19008},
    {0x100215dd, 0xcf, 19008},
    {0x100215dd, 0xd0, 18920},
    {0x100215dd, 0xd1, 19062},
    {0x100215dd, 0xd3, 18948},
    {0x100215dd, 0xd5, 19062},
    {0x100215dd, 0xd6, 18948},
    {0x100215dd, 0xd7, 19062},
    {0x100215dd, 0xd8, 19008},
    {0x100215dd, 0xd9, 19035},
    {0x100215dd, 0xe1, 19008},
    {0x100215dd, 0xe2, 19008},
    {0x100215dd, 0x100, 19122},
    {0x100215ff, 0x100, 21175},
    {0x10021636, 0x100, 19122},
    {0x10021638, 0x100, 19122},
    {0x1002163f, 0xae, 306},
    {0x1002163f, 0xe1, 306},
    {0x1002163f, 0x100, 306},
    {0x1002164e, 0xd8, 5177},
    {0x1002164e, 0xd9, 5177},
    {0x1002164e, 0xda, 5177},
    {0x1002164e, 0xdb, 5177},
    {0x1002164e, 0xdc, 5177},
    {0x1002164e, 0x100, 5177},
    {0x10021681, 0x6, 5249},
    {0x10021681, 0x7, 5210},
    {0x10021681, 0xa, 5249},
    {0x10021681, 0xb, 5210},
    {0x10021681, 0xc7, 5249},
    {0x10021681, 0xc8, 5249},
    {0x10021681, 0xc9, 5210},
    {0x10021681, 0x100, 5226},
    {0x10021900, 0x1, 5525},
    {0x10021900, 0x2, 5452},
    {0x10021900, 0x3, 5525},
    {0x10021900, 0x4, 5452},
    {0x10021900, 0x5, 5525},
    {0x10021900, 0x6, 5525},
    {0x10021900, 0x7, 5452},
    {0x10021900, 0xb0, 5525},
    {0x10021900, 0xb1, 5525},
    {0x10021900, 0xb2, 5525},
    {0x10021900, 0xb3, 5525},
    {0x10021900, 0xb4, 5525},
    {0x10021900, 0xb5, 5525},
    {0x10021900, 0xb6, 5525},
    {0x10021900, 0xb7, 5452},
    {0x10021900, 0xb8, 5452},
    {0x10021900, 0xb9, 5525},
    {0x10021900, 0xba, 5525},
    {0x10021900, 0xbb, 5525},
    {0x10021900, 0xc0, 5525},
    {0x10021900, 0xc1, 5452},
    {0x10021900, 0xc2, 5525},
    {0x10021900, 0xc3, 5452},
    {0x10021900, 0xc4, 5525},
    {0x10021900, 0xc5, 5525},
    {0x10021900, 0xc6, 5452},
    {0x10021900, 0xc7, 5525},
    {0x10021900, 0xc8, 5452},
    {0x10021900, 0xc9, 5525},
    {0x10021900, 0xca, 5452},
    {0x10021900, 0xcb, 5525},
    {0x10021900, 0xcc, 5525},
    {0x10021900, 0xcd, 5452},
    {0x10021900, 0xce, 5525},
    {0x10021900, 0xcf, 5452},
    {0x10021900, 0xd0, 5525},
    {0x10021900, 0xd1, 5452},
    {0x10021900, 0xd2, 5525},
    {0x10021900, 0xd3, 5452},
    {0x10021900, 0xd4, 5525},
    {0x10021900, 0xd5, 5525},
    {0x10021900, 0xd6, 5452},
    {0x10021900, 0xd7, 5525},
    {0x10021900, 0xd8, 5452},
    {0x10021900, 0xd9, 5525},
    {0x10021900, 0xda, 5452},
    {0x10021900, 0xdb, 5525},
    {0x10021900, 0xdc, 5525},
    {0x10021900, 0xdd, 5452},
    {0x10021900, 0xde, 5525},
    {0x10021900, 0xdf, 5452},
    {0x10021900, 0xf0, 5525},
    {0x10021900, 0xf1, 5525},
    {0x10021900, 0xf2, 5525},
    {0x10021900, 0x100, 5420},
    {0x10021901, 0xc1, 5371},
    {0x10021901, 0xc2, 5371},
    {0x10021901, 0xc3, 5371},
    {0x10021901, 0xc6, 5371},
    {0x10021901, 0xc7, 5371},
    {0x10021901, 0xc8, 5371},
    {0x10021901, 0xc9, 5371},
    {0x10021901, 0xca, 5371},
    {0x10021901, 0xd1, 5371},
    {0x10021901, 0xd2, 5371},
    {0x10021901, 0xd3, 5371},
    {0x10021901, 0xd4, 5371},
    {0x10021901, 0xd5, 5371},
    {0x10021901, 0xd6, 5371},
    {0x10021901, 0xd7, 5371},
    {0x10021901, 0xd8, 5371},
    {0x10021901, 0x100, 5371},
    {0x10021902, 0xc0, 5717},
    {0x10021902, 0xc1, 5717},
    {0x10021902, 0xc2, 5660},
    {0x10021902, 0xc3, 5717},
    {0x10021902, 0xc6, 5660},
    {0x10021902, 0xc7, 5717},
    {0x10021902, 0xc8, 5717},
    {0x10021902, 0xc9, 5660},
    {0x10021902, 0xca, 5717},
    {0x10021902, 0xd1, 5717},
    {0x10021902, 0xd3, 5717},
    {0x10021902, 0xd7, 5717},
    {0x10021902, 0xd8, 5717},
    {0x10021902, 0x100, 5628},
    {0x10023150, 0x100, 4551},
    {0x10023151, 0x100, 859},
    {0x10023152, 0x100, 4526},
    {0x10023154, 0x100, 2597},
    {0x10023155, 0x100, 859},
    {0x10023e50, 0x100, 19822},
    {0x10023e54, 0x100, 452},
    {0x10024136, 0x100, 2779},
    {0x10024137, 0x100, 11591},
    {0x10024144, 0x100, 6012},
    {0x10024146, 0x100, 6190},
    {0x10024147, 0x100, 813},
    {0x10024148, 0x100, 6297},
    {0x10024150, 0x100, 6069},
    {0x10024151, 0x100, 6119},
    {0x10024152, 0x100, 6161},
    {0x10024153, 0x100, 6053},
    {0x10024154, 0x100, 421},
    {0x10024155, 0x100, 6103},
    {0x10024157, 0x100, 421},
    {0x10024242, 0x100, 236},
    {0x10024336, 0x100, 11536},
    {0x10024337, 0x100, 11556},
    {0x10024346, 0x100, 21124},
    {0x10024358, 0x100, 1910},
    {0x10024437, 0x100, 2801},
    {0x10024554, 0x100, 2443},
    {0x10024742, 0x100, 103},
    {0x10024744, 0x100, 80},
    {0x10024754, 0x100, 0},
    {0x10024755, 0x100, 17},
    {0x10024757, 0x100, 37},
    {0x10024758, 0x100, 21111},
    {0x10024966, 0x100, 5864},
    {0x10024a49, 0x100, 20096},
    {0x10024a4a, 0x100, 20007},
    {0x10024a4b, 0x100, 19980},
    {0x10024a4d, 0x100, 795},
    {0x10024a4e, 0x100, 3038},
    {0x10024a4f, 0x100, 20242},
    {0x10024a50, 0x100, 20202},
    {0x10024a54, 0x100, 20124},
    {0x10024b49, 0x100, 20324},
    {0x10024b4b, 0x100, 20262},
    {0x10024b4c, 0x100, 20383},
    {0x10024c42, 0x100, 57},
    {0x10024c54, 0x100, 2457},
    {0x10024c57, 0x100, 2830},
    {0x10024c58, 0x100, 2486},
    {0x10024c59, 0x100, 20632},
    {0x10024c66, 0x100, 2511},
    {0x10024e44, 0x100, 6210},
    {0x10024e45, 0x100, 6028},
    {0x10024e46, 0x100, 6142},
    {0x10024e47, 0x100, 759},
    {0x10024e48, 0x100, 6251},
    {0x10024e49, 0x100, 6235},
    {0x10024e4a, 0x100, 6274},
    {0x10024e4b, 0x100, 773},
    {0x10024e50, 0x100, 3000},
    {0x10024e51, 0x100, 6069},
    {0x10024e52, 0x100, 2942},
    {0x10024e54, 0x100, 2548},
    {0x10024e56, 0x100, 2975},
    {0x10024f72, 0x100, 5864},
    {0x10025046, 0x100, 20608},
    {0x10025052, 0x100, 20608},
    {0x10025144, 0x100, 5293},
    {0x10025148, 0x100, 405},
    {0x1002514c, 0x100, 5742},
    {0x1002514d, 0x100, 5887},
    {0x10025157, 0x100, 5396},
    {0x10025159, 0x100, 5265},
    {0x10025460, 0x100, 4526},
    {0x10025461, 0x100, 4526},
    {0x10025462, 0x100, 4576},
    {0x10025464, 0x100, 2571},
    {0x10025549, 0x100, 20052},
    {0x1002554a, 0x100, 20166},
    {0x1002554b, 0x100, 20030},
    {0x1002554d, 0x100, 20072},
    {0x1002554e, 0x100, 269},
    {0x1002554f, 0x100, 19964},
    {0x10025550, 0x100, 588},
    {0x10025551, 0x100, 554},
    {0x1002564b, 0x100, 2623},
    {0x1002564f, 0x100, 4629},
    {0x10025652, 0x100, 4604},
    {0x10025653, 0x100, 4604},
    {0x10025654, 0x100, 21070},
    {0x10025655, 0x100, 2471},
    {0x10025656, 0x100, 21090},
    {0x10025657, 0x100, 19795},
    {0x10025834, 0x100, 5903},
    {0x10025835, 0x100, 2884},
    {0x10025954, 0x100, 20529},
    {0x10025955, 0x100, 4710},
    {0x10025960, 0x100, 5966},
    {0x10025961, 0x100, 5950},
    {0x10025962, 0x100, 5950},
    {0x10025964, 0x100, 5993},
    {0x10025974, 0x100, 20423},
    {0x10025975, 0x100, 4710},
    {0x10025a41, 0x100, 20507},
    {0x10025a42, 0x100, 20585},
    {0x10025a61, 0x100, 20558},
    {0x10025a62, 0x100, 4741},
    {0x10025b60, 0x100, 19726},
    {0x10025b62, 0x100, 19843},
    {0x10025b63, 0x100, 19761},
    {0x10025b64, 0x100, 435},
    {0x10025b65, 0x100, 827},
    {0x10025b70, 0x100, 19742},
    {0x10025c61, 0x100, 2913},
    {0x10025c63, 0x100, 2913},
    {0x10025d48, 0x100, 4682},
    {0x10025d49, 0x100, 2649},
    {0x10025d4a, 0x100, 4657},
    {0x10025d4d, 0x100, 20347},
    {0x10025d4e, 0x100, 20286},
    {0x10025d4f, 0x100, 20052},
    {0x10025d50, 0x100, 605},
    {0x10025d52, 0x100, 20305},
    {0x10025d57, 0x100, 20147},
    {0x10025e48, 0x100, 537},
    {0x10025e49, 0x100, 19922},
    {0x10025e4a, 0x100, 19945},
    {0x10025e4b, 0x100, 19883},
    {0x10025e4c, 0x100, 19903},
    {0x10025e4d, 0x100, 19867},
    {0x10025e4f, 0x100, 19867},
    {0x10025f57, 0x100, 20147},
    {0x10026600, 0x0, 10965},
    {0x10026600, 0x81, 15216},
    {0x10026600, 0x100, 11203},
    {0x10026601, 0x0, 10678},
    {0x10026601, 0x100, 11265},
    {0x10026604, 0x0, 15103},
    {0x10026604, 0x81, 15178},
    {0x10026604, 0x100, 15129},
    {0x10026605, 0x0, 14982},
    {0x10026605, 0x81, 15159},
    {0x10026605, 0x100, 15083},
    {0x10026606, 0x0, 11285},
    {0x10026606, 0x100, 11285},
    {0x10026607, 0x0, 14336},
    {0x10026607, 0x100, 10753},
    {0x10026608, 0x0, 1505},
    {0x10026608, 0x100, 1505},
    {0x10026609, 0x100, 1523},
    {0x10026610, 0x0, 14647},
    {0x10026610, 0x81, 14773},
    {0x10026610, 0x83, 14169},
    {0x10026610, 0x87, 14647},
    {0x10026610, 0x100, 11079},
    {0x10026611, 0x0, 14647},
    {0x10026611, 0x87, 14647},
    {0x10026611, 0x100, 10853},
    {0x10026613, 0x0, 14647},
    {0x10026613, 0x100, 14715},
    {0x10026617, 0x0, 14690},
    {0x10026617, 0x87, 14647},
    {0x10026617, 0xc7, 14690},
    {0x10026617, 0x100, 14672},
    {0x10026640, 0x0, 11497},
    {0x10026640, 0x80, 15966},
    {0x10026640, 0x100, 995},
    {0x10026641, 0x100, 11477},
    {0x10026646, 0x0, 15783},
    {0x10026646, 0x80, 16063},
    {0x10026646, 0x100, 15803},
    {0x10026647, 0x0, 15710},
    {0x10026647, 0x80, 15966},
    {0x10026647, 0x100, 15737},
    {0x10026649, 0x0, 1595},
    {0x10026649, 0x100, 1595},
    {0x1002664d, 0x100, 1613},
    {0x10026658, 0x0, 14647},
    {0x10026658, 0x100, 14750},
    {0x1002665c, 0x0, 9589},
    {0x1002665c, 0x100, 9754},
    {0x1002665d, 0x0, 14647},
    {0x1002665d, 0x100, 14647},
    {0x1002665f, 0x81, 14822},
    {0x1002665f, 0x100, 14791},
    {0x10026660, 0x0, 10992},
    {0x10026660, 0x81, 14431},
    {0x10026660, 0x83, 14412},
    {0x10026660, 0x100, 11134},
    {0x10026663, 0x0, 10706},
    {0x10026663, 0x83, 14393},
    {0x10026663, 0x100, 10919},
    {0x10026664, 0x0, 14210},
    {0x10026664, 0x100, 14336},
    {0x10026665, 0x0, 14310},
    {0x10026665, 0x83, 14393},
    {0x10026665, 0xc3, 14450},
    {0x10026665, 0x100, 14255},
    {0x10026666, 0x0, 14210},
    {0x10026666, 0x100, 14210},
    {0x10026667, 0x0, 14210},
    {0x10026667, 0x100, 14236},
    {0x1002666f, 0x0, 10658},
    {0x1002666f, 0x100, 10823},
    {0x100266a0, 0x100, 13861},
    {0x100266a1, 0x2, 2418},
    {0x100266a1, 0x6, 12663},
    {0x100266a1, 0x100, 12682},
    {0x100266a3, 0x100, 12815},
    {0x100266a7, 0x100, 12722},
    {0x100266af, 0xc1, 18878},
    {0x100266af, 0x100, 18878},
    {0x10026704, 0x100, 1415},
    {0x10026707, 0x100, 1343},
    {0x10026718, 0x100, 8906},
    {0x10026719, 0x100, 8887},
    {0x1002671c, 0x100, 8951},
    {0x1002671d, 0x100, 8951},
    {0x1002671f, 0x100, 8868},
    {0x10026720, 0x100, 8925},
    {0x10026738, 0x100, 8849},
    {0x10026739, 0x100, 8804},
    {0x1002673e, 0x100, 8759},
    {0x10026740, 0x100, 8686},
    {0x10026741, 0x100, 8592},
    {0x10026742, 0x100, 8546},
    {0x10026743, 0x100, 6485},
    {0x10026749, 0x100, 1289},
    {0x1002674a, 0x100, 1253},
    {0x10026750, 0x100, 8636},
    {0x10026751, 0x100, 9503},
    {0x10026758, 0x100, 8662},
    {0x10026759, 0x100, 8508},
    {0x1002675b, 0x100, 9417},
    {0x1002675d, 0x100, 9398},
    {0x1002675f, 0x100, 7868},
    {0x10026760, 0x100, 8267},
    {0x10026761, 0x100, 8320},
    {0x10026763, 0x100, 6468},
    {0x10026764, 0x100, 8240},
    {0x10026765, 0x100, 8240},
    {0x10026770, 0x100, 8382},
    {0x10026771, 0x100, 10625},
    {0x10026772, 0x100, 9172},
    {0x10026778, 0x100, 9192},
    {0x10026779, 0x100, 8340},
    {0x1002677b, 0x100, 9153},
    {0x10026780, 0x0, 1774},
    {0x10026780, 0x100, 1774},
    {0x10026784, 0x0, 168},
    {0x10026784, 0x100, 1163},
    {0x10026788, 0x0, 168},
    {0x10026788, 0x100, 1163},
    {0x1002678a, 0x0, 1738},
    {0x1002678a, 0x100, 1144},
    {0x10026798, 0x0, 15316},
    {0x10026798, 0x100, 10063},
    {0x10026799, 0x0, 10000},
    {0x10026799, 0x100, 10000},
    {0x1002679a, 0x0, 10000},
    {0x1002679a, 0x100, 10026},
    {0x1002679b, 0x0, 10000},
    {0x1002679b, 0x100, 10121},
    {0x1002679e, 0x0, 9804},
    {0x1002679e, 0x100, 9958},
    {0x100267a0, 0x0, 6647},
    {0x100267a0, 0x100, 1792},
    {0x100267a1, 0x0, 6622},
    {0x100267a1, 0x100, 1756},
    {0x100267b0, 0x0, 15351},
    {0x100267b0, 0x80, 15626},
    {0x100267b0, 0x100, 15480},
    {0x100267b1, 0x0, 15351},
    {0x100267b1, 0x80, 15626},
    {0x100267b1, 0x100, 15420},
    {0x100267b8, 0x100, 15442},
    {0x100267b9, 0x0, 15351},
    {0x100267b9, 0x100, 15504},
    {0x100267c0, 0x0, 13700},
    {0x100267c0, 0x80, 6571},
    {0x100267c0, 0x100, 13732},
    {0x100267c2, 0x1, 12640},
    {0x100267c2, 0x2, 12586},
    {0x100267c2, 0x100, 12608},
    {0x100267c4, 0x0, 13700},
    {0x100267c4, 0x80, 6588},
    {0x100267c4, 0x100, 13636},
    {0x100267c7, 0x0, 13604},
    {0x100267c7, 0x80, 6545},
    {0x100267c7, 0x100, 13540},
    {0x100267ca, 0x100, 4858},
    {0x100267cc, 0x100, 4858},
    {0x100267cf, 0x100, 4858},
    {0x100267d0, 0x1, 12640},
    {0x100267d0, 0x2, 12586},
    {0x100267d0, 0x100, 12608},
    {0x100267d4, 0x100, 13659},
    {0x100267d7, 0x100, 13563},
    {0x100267df, 0xc0, 12198},
    {0x100267df, 0xc1, 16959},
    {0x100267df, 0xc2, 16729},
    {0x100267df, 0xc3, 16959},
    {0x100267df, 0xc4, 16283},
    {0x100267df, 0xc5, 16187},
    {0x100267df, 0xc6, 16729},
    {0x100267df, 0xc7, 16283},
    {0x100267df, 0xcf, 16187},
    {0x100267df, 0xd7, 16187},
    {0x100267df, 0xe0, 16214},
    {0x100267df, 0xe1, 17006},
    {0x100267df, 0xe3, 18648},
    {0x100267df, 0xe7, 16959},
    {0x100267df, 0xeb, 12198},
    {0x100267df, 0xef, 16729},
    {0x100267df, 0xf7, 18628},
    {0x100267df, 0xff, 16214},
    {0x100267df, 0x100, 16239},
    {0x100267e0, 0x0, 13808},
    {0x100267e0, 0x100, 13517},
    {0x100267e1, 0x100, 4872},
    {0x100267e3, 0x0, 13466},
    {0x100267e3, 0x100, 13466},
    {0x100267e8, 0x0, 13808},
    {0x100267e8, 0x1, 13808},
    {0x100267e8, 0x80, 6519},
    {0x100267e8, 0x100, 13489},
    {0x100267e9, 0x100, 4872},
    {0x100267eb, 0x0, 12452},
    {0x100267eb, 0x100, 12452},
    {0x100267ef, 0xc0, 18605},
    {0x100267ef, 0xc1, 16101},
    {0x100267ef, 0xc2, 12256},
    {0x100267ef, 0xc3, 18648},
    {0x100267ef, 0xc5, 16101},
    {0x100267ef, 0xc7, 18605},
    {0x100267ef, 0xcf, 16101},
    {0x100267ef, 0xe0, 16574},
    {0x100267ef, 0xe1, 18648},
    {0x100267ef, 0xe2, 16710},
    {0x100267ef, 0xe3, 18648},
    {0x100267ef, 0xe5, 16574},
    {0x100267ef, 0xe7, 16574},
    {0x100267ef, 0xef, 5132},
    {0x100267ef, 0xff, 16101},
    {0x100267ef, 0x100, 16128},
    {0x100267ff, 0xc0, 12082},
    {0x100267ff, 0xc1, 16574},
    {0x100267ff, 0xcf, 16574},
    {0x100267ff, 0xef, 16574},
    {0x100267ff, 0xff, 16418},
    {0x100267ff, 0x100, 16380},
    {0x10026800, 0x0, 10101},
    {0x10026800, 0x100, 10101},
    {0x10026801, 0x0, 11516},
    {0x10026801, 0x100, 11516},
    {0x10026806, 0x0, 15840},
    {0x10026806, 0x100, 15840},
    {0x10026808, 0x0, 168},
    {0x10026808, 0x100, 1666},
    {0x10026809, 0x0, 214},
    {0x10026809, 0x100, 1577},
    {0x10026810, 0x0, 15351},
    {0x10026810, 0x81, 15524},
    {0x10026810, 0x100, 14882},
    {0x10026811, 0x0, 15351},
    {0x10026811, 0x81, 14915},
    {0x10026811, 0x100, 14847},
    {0x10026818, 0x0, 9804},
    {0x10026818, 0x100, 9927},
    {0x10026819, 0x0, 9804},
    {0x10026819, 0x100, 9857},
    {0x10026820, 0x0, 15763},
    {0x10026820, 0x81, 15927},
    {0x10026820, 0x83, 15946},
    {0x10026820, 0x100, 11440},
    {0x10026821, 0x0, 15710},
    {0x10026821, 0x83, 15907},
    {0x10026821, 0x87, 15235},
    {0x10026821, 0x100, 11403},
    {0x10026822, 0x0, 6502},
    {0x10026822, 0x100, 6502},
    {0x10026823, 0x0, 15710},
    {0x10026823, 0x100, 11372},
    {0x10026825, 0x0, 9830},
    {0x10026825, 0x100, 9980},
    {0x10026826, 0x0, 9615},
    {0x10026826, 0x100, 9615},
    {0x10026827, 0x0, 9830},
    {0x10026827, 0x100, 9901},
    {0x10026828, 0x0, 1649},
    {0x10026828, 0x100, 1649},
    {0x1002682b, 0x0, 11305},
    {0x1002682b, 0x87, 15888},
    {0x1002682b, 0x100, 11332},
    {0x1002682c, 0x0, 1559},
    {0x1002682c, 0x100, 1559},
    {0x1002682d, 0x0, 9615},
    {0x1002682d, 0x100, 977},
    {0x1002682f, 0x0, 9615},
    {0x1002682f, 0x100, 9666},
    {0x10026830, 0x0, 5501},
    {0x10026830, 0x100, 5501},
    {0x10026831, 0x0, 5477},
    {0x10026831, 0x100, 5477},
    {0x10026835, 0x0, 15254},
    {0x10026835, 0x100, 15376},
    {0x10026837, 0x0, 9589},
    {0x10026837, 0x100, 9642},
    {0x1002683d, 0x0, 9589},
    {0x1002683d, 0x100, 9720},
    {0x1002683f, 0x0, 9589},
    {0x1002683f, 0x100, 9686},
    {0x10026840, 0x100, 9273},
    {0x10026841, 0x100, 9346},
    {0x10026842, 0x100, 8970},
    {0x10026843, 0x100, 9569},
    {0x1002684c, 0x0, 168},
    {0x1002684c, 0x100, 168},
    {0x10026860, 0x0, 11610},
    {0x10026860, 0x1, 11610},
    {0x10026860, 0x2, 11610},
    {0x10026860, 0x3, 12298},
    {0x10026860, 0x4, 11666},
    {0x10026860, 0x7, 12278},
    {0x10026860, 0x100, 2031},
    {0x10026861, 0x0, 13785},
    {0x10026861, 0x100, 12059},
    {0x10026862, 0x0, 12237},
    {0x10026862, 0x100, 11726},
    {0x10026863, 0x0, 19089},
    {0x10026863, 0x100, 19089},
    {0x10026864, 0x3, 12298},
    {0x10026864, 0x4, 11666},
    {0x10026864, 0x5, 12298},
    {0x10026864, 0x100, 12344},
    {0x10026867, 0x100, 12768},
    {0x10026868, 0x0, 13762},
    {0x10026868, 0x100, 12031},
    {0x10026869, 0x100, 12745},
    {0x1002686b, 0x100, 12791},
    {0x1002686c, 0x0, 11635},
    {0x1002686c, 0x1, 11635},
    {0x1002686c, 0x2, 11635},
    {0x1002686c, 0x3, 12318},
    {0x1002686c, 0x4, 11693},
    {0x1002686c, 0x5, 12380},
    {0x1002686c, 0x6, 11635},
    {0x1002686c, 0x100, 1971},
    {0x1002687f, 0x1, 18669},
    {0x1002687f, 0xc0, 18669},
    {0x1002687f, 0xc1, 18669},
    {0x1002687f, 0xc3, 18669},
    {0x1002687f, 0xc7, 18669},
    {0x1002687f, 0x100, 18688},
    {0x10026880, 0x100, 8488},
    {0x10026888, 0x100, 1469},
    {0x10026889, 0x100, 1397},
    {0x1002688a, 0x100, 1487},
    {0x1002688c, 0x100, 1890},
    {0x1002688d, 0x100, 1870},
    {0x10026898, 0x100, 8040},
    {0x10026899, 0x100, 8021},
    {0x1002689b, 0x100, 8778},
    {0x1002689c, 0x100, 8059},
    {0x1002689d, 0x100, 8059},
    {0x1002689e, 0x100, 8002},
    {0x100268a0, 0x100, 4200},
    {0x100268a1, 0x100, 4172},
    {0x100268a8, 0x100, 8823},
    {0x100268a9, 0x100, 1325},
    {0x100268b8, 0x100, 7983},
    {0x100268b9, 0x100, 7902},
    {0x100268ba, 0x100, 8740},
    {0x100268be, 0x100, 7964},
    {0x100268bf, 0x100, 8721},
    {0x100268c0, 0x100, 4136},
    {0x100268c1, 0x100, 4089},
    {0x100268c7, 0x100, 4055},
    {0x100268c8, 0x100, 1271},
    {0x100268c9, 0x100, 1235},
    {0x100268d8, 0x100, 7935},
    {0x100268d9, 0x100, 7824},
    {0x100268da, 0x100, 7780},
    {0x100268e0, 0x100, 4017},
    {0x100268e1, 0x100, 3989},
    {0x100268e4, 0x100, 8194},
    {0x100268e5, 0x100, 8154},
    {0x100268e9, 0x100, 126},
    {0x100268f1, 0x100, 926},
    {0x100268f2, 0x100, 892},
    {0x100268f8, 0x100, 9016},
    {0x100268f9, 0x100, 7739},
    {0x100268fa, 0x100, 9080},
    {0x10026900, 0x0, 14963},
    {0x10026900, 0x81, 15197},
    {0x10026900, 0x83, 15159},
    {0x10026900, 0xc1, 14495},
    {0x10026900, 0xc3, 14469},
    {0x10026900, 0xd1, 4956},
    {0x10026900, 0xd3, 4956},
    {0x10026900, 0x100, 15008},
    {0x10026901, 0x0, 14355},
    {0x10026901, 0x100, 14355},
    {0x10026902, 0x0, 18860},
    {0x10026902, 0x100, 18860},
    {0x10026907, 0x0, 14355},
    {0x10026907, 0x87, 14374},
    {0x10026907, 0x100, 14374},
    {0x10026920, 0x0, 16043},
    {0x10026920, 0x1, 15985},
    {0x10026920, 0x100, 16005},
    {0x10026921, 0x0, 15985},
    {0x10026921, 0x100, 15860},
    {0x10026929, 0x0, 1086},
    {0x10026929, 0x1, 1067},
    {0x10026929, 0x100, 1086},
    {0x1002692b, 0x0, 1684},
    {0x1002692b, 0x100, 1684},
    {0x1002692f, 0x100, 1104},
    {0x10026930, 0x100, 15549},
    {0x10026938, 0x0, 15351},
    {0x10026938, 0xf0, 15351},
    {0x10026938, 0xf1, 15571},
    {0x10026938, 0x100, 15596},
    {0x10026939, 0x0, 15351},
    {0x10026939, 0xf0, 15351},
    {0x10026939, 0xf1, 15571},
    {0x10026939, 0x100, 15398},
    {0x1002693b, 0x100, 1702},
    {0x1002694c, 0xc0, 18770},
    {0x1002694c, 0x100, 18746},
    {0x1002694e, 0xc0, 18827},
    {0x1002694e, 0x100, 18803},
    {0x1002694f, 0x100, 13833},
    {0x10026980, 0x0, 13413},
    {0x10026980, 0x100, 13413},
    {0x10026981, 0x0, 13436},
    {0x10026981, 0x1, 13436},
    {0x10026981, 0x10, 13436},
    {0x10026981, 0x100, 12008},
    {0x10026985, 0x0, 13413},
    {0x10026985, 0x100, 11944},
    {0x10026986, 0x0, 13390},
    {0x10026986, 0x100, 13390},
    {0x10026987, 0x80, 379},
    {0x10026987, 0xc0, 5154},
    {0x10026987, 0xc1, 17070},
    {0x10026987, 0xc3, 5063},
    {0x10026987, 0xc7, 4978},
    {0x10026987, 0x100, 5086},
    {0x1002698f, 0x100, 11967},
    {0x10026995, 0x0, 13390},
    {0x10026995, 0x100, 11921},
    {0x10026997, 0x0, 13390},
    {0x10026997, 0x100, 13390},
    {0x1002699f, 0x81, 346},
    {0x1002699f, 0xc0, 4934},
    {0x1002699f, 0xc1, 4993},
    {0x1002699f, 0xc3, 4934},
    {0x1002699f, 0xc7, 16349},
    {0x1002699f, 0xc9, 4978},
    {0x1002699f, 0x100, 5015},
    {0x100269af, 0x100, 12722},
    {0x10026fdf, 0xe7, 16984},
    {0x10026fdf, 0xef, 16896},
    {0x10026fdf, 0x100, 16921},
    {0x10027100, 0x100, 19567},
    {0x10027101, 0x100, 4442},
    {0x10027102, 0x100, 4416},
    {0x10027104, 0x100, 622},
    {0x10027109, 0x100, 19547},
    {0x1002710a, 0x100, 19526},
    {0x1002710b, 0x100, 19526},
    {0x1002710e, 0x100, 657},
    {0x1002710f, 0x100, 674},
    {0x10027140, 0x100, 19273},
    {0x10027142, 0x100, 19243},
    {0x10027143, 0x100, 19243},
    {0x10027145, 0x100, 4280},
    {0x10027146, 0x100, 19220},
    {0x10027147, 0x100, 19309},
    {0x10027149, 0x100, 4228},
    {0x1002714a, 0x100, 4228},
    {0x10027152, 0x100, 469},
    {0x10027153, 0x100, 486},
    {0x1002715f, 0x100, 19309},
    {0x10027181, 0x100, 19435},
    {0x10027183, 0x100, 19243},
    {0x10027186, 0x100, 4306},
    {0x10027187, 0x100, 19243},
    {0x10027188, 0x100, 4471},
    {0x1002718a, 0x100, 4471},
    {0x1002718b, 0x100, 4254},
    {0x1002718c, 0x100, 4254},
    {0x1002718d, 0x100, 4306},
    {0x10027193, 0x100, 19333},
    {0x10027196, 0x100, 4254},
    {0x1002719b, 0x100, 843},
    {0x1002719f, 0x100, 19333},
    {0x100271c0, 0x100, 19378},
    {0x100271c1, 0x100, 19485},
    {0x100271c2, 0x100, 19357},
    {0x100271c3, 0x100, 19357},
    {0x100271c4, 0x100, 2675},
    {0x100271c5, 0x100, 4332},
    {0x100271c6, 0x100, 19408},
    {0x100271c7, 0x100, 19485},
    {0x100271ce, 0x100, 19190},
    {0x100271d2, 0x100, 503},
    {0x100271d4, 0x100, 2701},
    {0x100271d5, 0x100, 4358},
    {0x100271d6, 0x100, 4358},
    {0x100271de, 0x100, 4384},
    {0x10027210, 0x100, 3063},
    {0x10027211, 0x100, 4497},
    {0x10027240, 0x100, 19705},
    {0x10027244, 0x100, 19685},
    {0x10027248, 0x100, 19627},
    {0x10027249, 0x100, 19607},
    {0x1002724b, 0x100, 19587},
    {0x1002724e, 0x100, 674},
    {0x10027280, 0x100, 19664},
    {0x10027288, 0x100, 19644},
    {0x10027291, 0x100, 19506},
    {0x10027293, 0x100, 19465},
    {0x10027300, 0xc1, 1123},
    {0x10027300, 0xc8, 15684},
    {0x10027300, 0xc9, 12218},
    {0x10027300, 0xca, 15684},
    {0x10027300, 0xcb, 15684},
    {0x10027300, 0x100, 15651},
    {0x10027310, 0x100, 12947},
    {0x10027312, 0x0, 12926},
    {0x10027312, 0x100, 12926},
    {0x10027319, 0x100, 12175},
    {0x1002731b, 0x100, 12155},
    {0x1002731e, 0xc6, 16874},
    {0x1002731e, 0xc7, 16834},
    {0x1002731f, 0xc0, 16795},
    {0x1002731f, 0xc1, 16773},
    {0x1002731f, 0xc2, 16690},
    {0x1002731f, 0xc3, 16854},
    {0x1002731f, 0xc4, 16754},
    {0x1002731f, 0xc5, 16773},
    {0x1002731f, 0xca, 16668},
    {0x1002731f, 0xcb, 16599},
    {0x1002731f, 0x100, 16622},
    {0x10027340, 0xc1, 16532},
    {0x10027340, 0xc3, 16329},
    {0x10027340, 0xc5, 16462},
    {0x10027340, 0xc7, 16443},
    {0x10027340, 0xc9, 16552},
    {0x10027340, 0xcf, 16310},
    {0x10027340, 0x100, 16484},
    {0x10027341, 0x0, 12883},
    {0x10027341, 0x100, 12883},
    {0x10027347, 0x0, 12904},
    {0x10027347, 0x100, 12904},
    {0x1002734f, 0x100, 12861},
    {0x10027360, 0x41, 12101},
    {0x10027360, 0xc3, 12407},
    {0x10027360, 0x100, 12122},
    {0x10027362, 0xc1, 12474},
    {0x10027362, 0xc3, 12407},
    {0x10027362, 0x100, 12427},
    {0x1002738c, 0x1, 1933},
    {0x1002738c, 0x100, 1933},
    {0x1002738e, 0x100, 1933},
    {0x100273a1, 0x0, 12494},
    {0x100273a1, 0x100, 12494},
    {0x100273a2, 0x100, 13163},
    {0x100273a3, 0x0, 13098},
    {0x100273a3, 0x100, 11879},
    {0x100273a5, 0xc0, 17812},
    {0x100273a5, 0x100, 17812},
    {0x100273ab, 0x100, 13119},
    {0x100273ae, 0x0, 12514},
    {0x100273ae, 0x100, 12514},
    {0x100273af, 0xc0, 17790},
    {0x100273af, 0x100, 17790},
    {0x100273bf, 0xc0, 17790},
    {0x100273bf, 0xc1, 17691},
    {0x100273bf, 0xc3, 17672},
    {0x100273bf, 0x100, 17713},
    {0x100273df, 0xc0, 17650},
    {0x100273df, 0xc1, 17480},
    {0x100273df, 0xc2, 17750},
    {0x100273df, 0xc3, 17750},
    {0x100273df, 0xc5, 17480},
    {0x100273df, 0xcf, 17554},
    {0x100273df, 0xd5, 17622},
    {0x100273df, 0xd7, 21058},
    {0x100273df, 0xdf, 17461},
    {0x100273df, 0xe5, 17622},
    {0x100273df, 0xff, 17461},
    {0x100273df, 0x100, 17502},
    {0x100273e0, 0x0, 17318},
    {0x100273e0, 0x100, 17318},
    {0x100273e1, 0x0, 13076},
    {0x100273e1, 0x100, 11857},
    {0x100273e3, 0x0, 13055},
    {0x100273e3, 0x100, 11836},
    {0x100273ef, 0xc0, 17770},
    {0x100273ef, 0xc1, 17358},
    {0x100273ef, 0xc2, 17574},
    {0x100273ef, 0xc3, 17418},
    {0x100273ef, 0xc4, 17438},
    {0x100273ef, 0x100, 17380},
    {0x100273f0, 0x100, 18046},
    {0x100273ff, 0xc1, 17263},
    {0x100273ff, 0xc3, 17318},
    {0x100273ff, 0xc7, 17222},
    {0x100273ff, 0xcb, 17338},
    {0x100273ff, 0xcf, 17241},
    {0x100273ff, 0xdf, 17594},
    {0x100273ff, 0x100, 17285},
    {0x10027408, 0x0, 2066},
    {0x10027408, 0x100, 2066},
    {0x1002740c, 0x1, 2086},
    {0x1002740c, 0x100, 2114},
    {0x1002740f, 0x2, 1952},
    {0x1002740f, 0x100, 1952},
    {0x10027421, 0x0, 13033},
    {0x10027421, 0x100, 11814},
    {0x10027422, 0x0, 13012},
    {0x10027422, 0x100, 11793},
    {0x10027423, 0x0, 12990},
    {0x10027423, 0x1, 12969},
    {0x10027423, 0x100, 11765},
    {0x10027424, 0x0, 17031},
    {0x10027424, 0x100, 17031},
    {0x1002743f, 0xc1, 17160},
    {0x1002743f, 0xc3, 17182},
    {0x1002743f, 0xc7, 17088},
    {0x1002743f, 0xc8, 17182},
    {0x1002743f, 0xcc, 5193},
    {0x1002743f, 0xce, 17140},
    {0x1002743f, 0xcf, 17050},
    {0x1002743f, 0xd3, 17202},
    {0x1002743f, 0xd7, 17088},
    {0x1002743f, 0x100, 17107},
    {0x10027448, 0x0, 13316},
    {0x10027448, 0x100, 13316},
    {0x10027449, 0x0, 13290},
    {0x10027449, 0x100, 13290},
    {0x1002744a, 0x0, 13337},
    {0x1002744a, 0x100, 13337},
    {0x1002744b, 0x0, 13368},
    {0x1002744b, 0x100, 13368},
    {0x1002744c, 0xc8, 18367},
    {0x1002744c, 0xcc, 18299},
    {0x1002744c, 0xce, 18276},
    {0x1002744c, 0xcf, 18390},
    {0x1002744c, 0x100, 18321},
    {0x1002745e, 0xcc, 13269},
    {0x1002745e, 0x100, 13269},
    {0x10027460, 0x0, 12540},
    {0x10027460, 0x100, 11745},
    {0x10027461, 0x0, 12560},
    {0x10027461, 0x100, 11745},
    {0x10027470, 0x0, 13248},
    {0x10027470, 0x100, 11900},
    {0x1002747e, 0xc8, 18234},
    {0x1002747e, 0xd8, 18256},
    {0x1002747e, 0xdb, 18141},
    {0x1002747e, 0xff, 18160},
    {0x1002747e, 0x100, 18182},
    {0x10027480, 0x0, 13227},
    {0x10027480, 0xc0, 17944},
    {0x10027480, 0xc1, 18214},
    {0x10027480, 0xc2, 18118},
    {0x10027480, 0xc3, 18098},
    {0x10027480, 0xc7, 18046},
    {0x10027480, 0xcf, 17925},
    {0x10027480, 0x100, 17966},
    {0x10027481, 0xc7, 21040},
    {0x10027481, 0x100, 21040},
    {0x10027483, 0xcf, 18026},
    {0x10027483, 0x100, 18069},
    {0x10027487, 0x100, 6672},
    {0x10027489, 0x0, 13206},
    {0x10027489, 0x100, 13206},
    {0x1002748b, 0x100, 6672},
    {0x10027499, 0x0, 13185},
    {0x10027499, 0xc0, 17853},
    {0x10027499, 0xc1, 17834},
    {0x10027499, 0x100, 17872},
    {0x1002749f, 0x100, 17906},
    {0x100274a0, 0x0, 2140},
    {0x100274a0, 0x100, 2140},
    {0x100274a1, 0x0, 2160},
    {0x100274a1, 0x100, 2160},
    {0x100274a2, 0x0, 2226},
    {0x100274a2, 0x100, 2226},
    {0x100274a5, 0x0, 2269},
    {0x100274a5, 0x100, 2269},
    {0x100274a8, 0x0, 2246},
    {0x100274a8, 0x100, 2246},
    {0x100274a9, 0x0, 2180},
    {0x100274a9, 0x100, 2180},
    {0x100274b5, 0x0, 2203},
    {0x100274b5, 0x100, 2203},
    {0x100274b6, 0x0, 2226},
    {0x100274b6, 0x100, 2226},
    {0x100274b9, 0x100, 2289},
    {0x100274bd, 0x0, 2180},
    {0x100274bd, 0x100, 2180},
    {0x10027550, 0xc0, 18547},
    {0x10027550, 0xc2, 18524},
    {0x10027550, 0xc3, 18505},
    {0x10027550, 0x100, 18569},
    {0x10027551, 0xc0, 6346},
    {0x10027551, 0xc8, 6321},
    {0x10027551, 0x100, 6346},
    {0x10027590, 0xc0, 18458},
    {0x10027590, 0xc1, 18480},
    {0x10027590, 0xc7, 18439},
    {0x10027590, 0x100, 18410},
    {0x100275a0, 0x0, 2332},
    {0x100275a0, 0x100, 2332},
    {0x100275a3, 0x0, 2375},
    {0x100275a3, 0x100, 2375},
    {0x100275a8, 0x100, 2312},
    {0x100275b0, 0x0, 2352},
    {0x100275b0, 0x100, 2352},
    {0x100275b3, 0x0, 2395},
    {0x100275b3, 0x100, 2395},
    {0x10027834, 0x100, 5923},
    {0x10027835, 0x100, 2855},
    {0x1002791e, 0x100, 19173},
    {0x1002791f, 0x100, 20451},
    {0x10027941, 0x100, 20484},
    {0x10027942, 0x100, 20484},
    {0x1002796e, 0x100, 4886},
    {0x10029400, 0x100, 7042},
    {0x10029401, 0x100, 7068},
    {0x10029403, 0x100, 7019},
    {0x10029405, 0x100, 6997},
    {0x1002940a, 0x100, 742},
    {0x1002940b, 0x100, 725},
    {0x1002940f, 0x100, 691},
    {0x10029440, 0x100, 7679},
    {0x10029441, 0x100, 7698},
    {0x10029442, 0x100, 7619},
    {0x10029443, 0x100, 7638},
    {0x10029444, 0x100, 1451},
    {0x10029446, 0x100, 1379},
    {0x1002944a, 0x100, 3874},
    {0x1002944b, 0x100, 3902},
    {0x1002944c, 0x100, 7600},
    {0x1002944e, 0x100, 7543},
    {0x10029450, 0x100, 1850},
    {0x10029452, 0x100, 1830},
    {0x10029456, 0x100, 1433},
    {0x1002945a, 0x100, 3961},
    {0x10029460, 0x100, 7720},
    {0x10029462, 0x100, 7660},
    {0x1002946a, 0x100, 1031},
    {0x10029480, 0x100, 3785},
    {0x10029488, 0x100, 3818},
    {0x10029489, 0x100, 2753},
    {0x10029490, 0x100, 7524},
    {0x10029491, 0x100, 6451},
    {0x10029495, 0x100, 7475},
    {0x10029498, 0x100, 7505},
    {0x1002949c, 0x100, 1361},
    {0x1002949e, 0x100, 1307},
    {0x1002949f, 0x100, 1217},
    {0x100294a0, 0x100, 3846},
    {0x100294a1, 0x100, 3933},
    {0x100294a3, 0x100, 1013},
    {0x100294b3, 0x100, 7581},
    {0x100294b4, 0x100, 7562},
    {0x100294c1, 0x100, 6851},
    {0x100294c3, 0x100, 6801},
    {0x100294c4, 0x100, 6824},
    {0x100294c5, 0x100, 6779},
    {0x100294c7, 0x100, 6760},
    {0x100294c8, 0x100, 3119},
    {0x100294c9, 0x100, 3091},
    {0x100294cb, 0x100, 6434},
    {0x10029500, 0x100, 7312},
    {0x10029501, 0x100, 7334},
    {0x10029504, 0x100, 3423},
    {0x10029505, 0x100, 7246},
    {0x10029506, 0x100, 3451},
    {0x10029507, 0x100, 7270},
    {0x10029508, 0x100, 3482},
    {0x10029509, 0x100, 3510},
    {0x1002950f, 0x100, 7353},
    {0x10029511, 0x100, 708},
    {0x10029513, 0x100, 7312},
    {0x10029515, 0x100, 7289},
    {0x10029519, 0x100, 1810},
    {0x10029540, 0x100, 7456},
    {0x1002954f, 0x100, 7432},
    {0x10029552, 0x100, 3630},
    {0x10029553, 0x100, 3732},
    {0x10029555, 0x100, 3668},
    {0x10029557, 0x100, 1049},
    {0x1002955f, 0x100, 3602},
    {0x10029580, 0x100, 6877},
    {0x10029581, 0x100, 3150},
    {0x10029583, 0x100, 3209},
    {0x10029586, 0x100, 6971},
    {0x10029587, 0x100, 6900},
    {0x10029588, 0x100, 6949},
    {0x10029589, 0x100, 6877},
    {0x1002958a, 0x100, 6927},
    {0x1002958b, 0x100, 3178},
    {0x1002958c, 0x100, 571},
    {0x1002958d, 0x100, 520},
    {0x10029591, 0x100, 3367},
    {0x10029593, 0x100, 3395},
    {0x10029595, 0x100, 2727},
    {0x10029596, 0x100, 7189},
    {0x10029597, 0x100, 7189},
    {0x10029598, 0x100, 7212},
    {0x10029599, 0x100, 7189},
    {0x100295c0, 0x100, 7170},
    {0x100295c2, 0x100, 3301},
    {0x100295c4, 0x100, 3334},
    {0x100295c5, 0x100, 7128},
    {0x100295c6, 0x100, 7147},
    {0x100295cc, 0x100, 1199},
    {0x100295cd, 0x100, 909},
    {0x100295cf, 0x100, 875},
    {0x10029610, 0x100, 7090},
    {0x10029611, 0x100, 4918},
    {0x10029612, 0x100, 3273},
    {0x10029613, 0x100, 3245},
    {0x10029614, 0x100, 7109},
    {0x10029615, 0x100, 7090},
    {0x10029616, 0x100, 4902},
    {0x10029640, 0x100, 8468},
    {0x10029641, 0x100, 8572},
    {0x10029642, 0x100, 8174},
    {0x10029643, 0x100, 8220},
    {0x10029644, 0x100, 8300},
    {0x10029645, 0x100, 8300},
    {0x10029647, 0x100, 8428},
    {0x10029648, 0x100, 8408},
    {0x10029649, 0x100, 8408},
    {0x1002964a, 0x100, 8448},
    {0x10029710, 0x100, 7375},
    {0x10029712, 0x100, 3569},
    {0x10029713, 0x100, 3541},
    {0x10029714, 0x100, 7413},
    {0x10029715, 0x100, 7394},
    {0x10029802, 0x100, 8116},
    {0x10029803, 0x100, 8116},
    {0x10029804, 0x100, 8078},
    {0x10029805, 0x100, 8078},
    {0x10029806, 0x100, 8135},
    {0x10029807, 0x100, 8097},
    {0x10029808, 0x100, 9061},
    {0x10029809, 0x100, 9042},
    {0x1002980a, 0x100, 8997},
    {0x10029830, 0x0, 10514},
    {0x10029830, 0x100, 10514},
    {0x10029831, 0x0, 10545},
    {0x10029831, 0x100, 10545},
    {0x10029832, 0x0, 10435},
    {0x10029832, 0x100, 10435},
    {0x10029833, 0x0, 10454},
    {0x10029833, 0x100, 10454},
    {0x10029834, 0x0, 10230},
    {0x10029834, 0x100, 10230},
    {0x10029835, 0x0, 10249},
    {0x10029835, 0x100, 10395},
    {0x10029836, 0x0, 10168},
    {0x10029836, 0x100, 10344},
    {0x10029837, 0x0, 10375},
    {0x10029837, 0x100, 10375},
    {0x10029838, 0x0, 10199},
    {0x10029838, 0x100, 10269},
    {0x10029839, 0x0, 10149},
    {0x10029839, 0x100, 10149},
    {0x1002983d, 0x0, 10300},
    {0x1002983d, 0x100, 10319},
    {0x10029850, 0x0, 14049},
    {0x10029850, 0x3, 14049},
    {0x10029850, 0x40, 13944},
    {0x10029850, 0x45, 14049},
    {0x10029850, 0x100, 13967},
    {0x10029851, 0x0, 14096},
    {0x10029851, 0x1, 14550},
    {0x10029851, 0x5, 14187},
    {0x10029851, 0x6, 14550},
    {0x10029851, 0x40, 14096},
    {0x10029851, 0x45, 14187},
    {0x10029851, 0x100, 14119},
    {0x10029852, 0x0, 13944},
    {0x10029852, 0x40, 6411},
    {0x10029852, 0x100, 13944},
    {0x10029853, 0x0, 13944},
    {0x10029853, 0x1, 14145},
    {0x10029853, 0x3, 13944},
    {0x10029853, 0x5, 13892},
    {0x10029853, 0x6, 13892},
    {0x10029853, 0x7, 13892},
    {0x10029853, 0x8, 13892},
    {0x10029853, 0x40, 13944},
    {0x10029853, 0x100, 13944},
    {0x10029854, 0x0, 14049},
    {0x10029854, 0x1, 14072},
    {0x10029854, 0x2, 14049},
    {0x10029854, 0x5, 13944},
    {0x10029854, 0x6, 14096},
    {0x10029854, 0x7, 14049},
    {0x10029854, 0x100, 14072},
    {0x10029855, 0x2, 14574},
    {0x10029855, 0x5, 14096},
    {0x10029855, 0x100, 14574},
    {0x10029856, 0x0, 13944},
    {0x10029856, 0x1, 14025},
    {0x10029856, 0x2, 13944},
    {0x10029856, 0x5, 13892},
    {0x10029856, 0x6, 13944},
    {0x10029856, 0x7, 13892},
    {0x10029856, 0x8, 13892},
    {0x10029856, 0x13, 13892},
    {0x10029856, 0x100, 13916},
    {0x10029857, 0x100, 6370},
    {0x10029874, 0x81, 14574},
    {0x10029874, 0x84, 14940},
    {0x10029874, 0x85, 14574},
    {0x10029874, 0x87, 14187},
    {0x10029874, 0x88, 15292},
    {0x10029874, 0x89, 14623},
    {0x10029874, 0xc4, 14940},
    {0x10029874, 0xc5, 14574},
    {0x10029874, 0xc6, 14574},
    {0x10029874, 0xc7, 14187},
    {0x10029874, 0xc8, 14940},
    {0x10029874, 0xc9, 14940},
    {0x10029874, 0xca, 14187},
    {0x10029874, 0xcb, 14187},
    {0x10029874, 0xcc, 14940},
    {0x10029874, 0xcd, 14940},
    {0x10029874, 0xce, 14187},
    {0x10029874, 0xe1, 14940},
    {0x10029874, 0xe2, 14940},
    {0x10029874, 0xe3, 14940},
    {0x10029874, 0xe4, 14940},
    {0x10029874, 0xe5, 14187},
    {0x10029874, 0xe6, 14187},
    {0x10029874, 0x100, 14521},
    {0x100298e4, 0x80, 14550},
    {0x100298e4, 0x81, 14145},
    {0x100298e4, 0x83, 14025},
    {0x100298e4, 0x84, 14025},
    {0x100298e4, 0x86, 13892},
    {0x100298e4, 0xc0, 14096},
    {0x100298e4, 0xc1, 14187},
    {0x100298e4, 0xc2, 14096},
    {0x100298e4, 0xc4, 14187},
    {0x100298e4, 0xc6, 14187},
    {0x100298e4, 0xc8, 14096},
    {0x100298e4, 0xc9, 14096},
    {0x100298e4, 0xca, 14187},
    {0x100298e4, 0xd0, 13944},
    {0x100298e4, 0xd1, 13944},
    {0x100298e4, 0xd2, 13944},
    {0x100298e4, 0xd4, 13944},
    {0x100298e4, 0xd9, 14187},
    {0x100298e4, 0xda, 14187},
    {0x100298e4, 0xdb, 14049},
    {0x100298e4, 0xe1, 14049},
    {0x100298e4, 0xe2, 14049},
    {0x100298e4, 0xe9, 14096},
    {0x100298e4, 0xea, 14096},
    {0x100298e4, 0xeb, 14096},
    {0x100298e4, 0x100, 13993},
    {0x10029900, 0x100, 9549},
    {0x10029901, 0x100, 9529},
    {0x10029903, 0x100, 9483},
    {0x10029904, 0x100, 9378},
    {0x10029905, 0x100, 943},
    {0x10029906, 0x100, 960},
    {0x10029907, 0x100, 9463},
    {0x10029908, 0x100, 9443},
    {0x10029909, 0x100, 9253},
    {0x1002990a, 0x100, 9253},
    {0x1002990b, 0x100, 11059},
    {0x1002990c, 0x100, 11245},
    {0x1002990d, 0x100, 10803},
    {0x1002990e, 0x100, 10945},
    {0x1002990f, 0x100, 11019},
    {0x10029910, 0x100, 9549},
    {0x10029913, 0x100, 9483},
    {0x10029917, 0x100, 9463},
    {0x10029918, 0x100, 9443},
    {0x10029919, 0x100, 9253},
    {0x1002991e, 0x100, 21156},
    {0x10029920, 0x100, 4773},
    {0x10029922, 0x100, 4773},
    {0x10029923, 0x100, 4813},
    {0x10029924, 0x100, 4791},
    {0x10029990, 0x100, 9306},
    {0x10029991, 0x100, 9326},
    {0x10029992, 0x100, 9133},
    {0x10029993, 0x100, 9233},
    {0x10029994, 0x100, 9113},
    {0x10029995, 0x100, 10585},
    {0x10029996, 0x100, 10605},
    {0x10029997, 0x100, 10474},
    {0x10029998, 0x100, 10494},
    {0x10029999, 0x100, 10733},
    {0x1002999a, 0x100, 10565},
    {0x1002999b, 0x100, 10415},
    {0x1002999c, 0x100, 11039},
    {0x1002999d, 0x100, 10783},
    {0x100299a0, 0x100, 9306},
    {0x100299a2, 0x100, 9133},
    {0x100299a4, 0x100, 9113},
    {0x10de0008, 0x100, 49864},
    {0x10de0009, 0x100, 42373},
    {0x10de0018, 0x100, 49722},
    {0x10de0019, 0x100, 49738},
    {0x10de0020, 0x100, 49756},
    {0x10de0028, 0x100, 49772},
    {0x10de0029, 0x100, 49841},
    {0x10de002c, 0x100, 51350},
    {0x10de002d, 0x100, 49800},
    {0x10de0040, 0x100, 26478},
    {0x10de0041, 0x100, 26330},
    {0x10de0042, 0x100, 26455},
    {0x10de0043, 0x100, 26504},
    {0x10de0044, 0x100, 26527},
    {0x10de0045, 0x100, 26399},
    {0x10de0047, 0x100, 26350},
    {0x10de0048, 0x100, 26527},
    {0x10de004e, 0x100, 43905},
    {0x10de0090, 0x100, 27361},
    {0x10de0091, 0x100, 27361},
    {0x10de0092, 0x100, 27338},
    {0x10de0093, 0x100, 27288},
    {0x10de0095, 0x100, 27385},
    {0x10de0097, 0x100, 32785},
    {0x10de0098, 0x100, 37029},
    {0x10de0099, 0x100, 37052},
    {0x10de009d, 0x100, 43927},
    {0x10de00a0, 0x100, 24059},
    {0x10de00c0, 0x100, 26350},
    {0x10de00c1, 0x100, 26330},
    {0x10de00c2, 0x100, 26455},
    {0x10de00c3, 0x100, 26527},
    {0x10de00c8, 0x100, 36836},
    {0x10de00c9, 0x100, 36859},
    {0x10de00cc, 0x100, 44347},
    {0x10de00cd, 0x100, 43540},
    {0x10de00ce, 0x100, 43182},
    {0x10de00f1, 0x100, 26215},
    {0x10de00f2, 0x100, 26195},
    {0x10de00f3, 0x100, 26022},
    {0x10de00f4, 0x100, 26238},
    {0x10de00f5, 0x100, 27311},
    {0x10de00f6, 0x100, 26373},
    {0x10de00f8, 0x100, 43513},
    {0x10de00f9, 0x100, 26422},
    {0x10de00fa, 0x100, 37501},
    {0x10de00fb, 0x100, 37525},
    {0x10de00fc, 0x100, 43475},
    {0x10de00fe, 0x100, 43160},
    {0x10de00ff, 0x100, 37477},
    {0x10de0100, 0x100, 25516},
    {0x10de0101, 0x100, 25493},
    {0x10de0103, 0x100, 42760},
    {0x10de0110, 0x100, 40805},
    {0x10de0111, 0x100, 40831},
    {0x10de0112, 0x100, 40767},
    {0x10de0113, 0x100, 46842},
    {0x10de0140, 0x100, 26215},
    {0x10de0141, 0x100, 26195},
    {0x10de0142, 0x100, 26238},
    {0x10de0143, 0x100, 26261},
    {0x10de0144, 0x100, 36787},
    {0x10de0145, 0x100, 26284},
    {0x10de0146, 0x100, 37185},
    {0x10de0147, 0x100, 26307},
    {0x10de0148, 0x100, 36787},
    {0x10de0149, 0x100, 36810},
    {0x10de014a, 0x100, 45804},
    {0x10de014d, 0x100, 44064},
    {0x10de014e, 0x100, 44043},
    {0x10de014f, 0x100, 26022},
    {0x10de0150, 0x100, 40743},
    {0x10de0151, 0x100, 40853},
    {0x10de0152, 0x100, 40872},
    {0x10de0153, 0x100, 46867},
    {0x10de0160, 0x100, 26175},
    {0x10de0161, 0x100, 26124},
    {0x10de0162, 0x100, 26090},
    {0x10de0163, 0x100, 26067},
    {0x10de0164, 0x100, 36741},
    {0x10de0165, 0x100, 45646},
    {0x10de0166, 0x100, 36764},
    {0x10de0167, 0x100, 36741},
    {0x10de0168, 0x100, 36764},
    {0x10de0169, 0x100, 26155},
    {0x10de016a, 0x100, 26812},
    {0x10de0170, 0x100, 41332},
    {0x10de0171, 0x100, 41221},
    {0x10de0172, 0x100, 41168},
    {0x10de0173, 0x100, 41274},
    {0x10de0174, 0x100, 41006},
    {0x10de0175, 0x100, 40956},
    {0x10de0176, 0x100, 40979},
    {0x10de0177, 0x100, 41079},
    {0x10de0178, 0x100, 46933},
    {0x10de0179, 0x100, 41029},
    {0x10de017a, 0x100, 45365},
    {0x10de017b, 0x100, 46933},
    {0x10de017c, 0x100, 46909},
    {0x10de0181, 0x100, 41244},
    {0x10de0182, 0x100, 41300},
    {0x10de0183, 0x100, 41191},
    {0x10de0184, 0x100, 41125},
    {0x10de0185, 0x100, 41144},
    {0x10de0186, 0x100, 41056},
    {0x10de0187, 0x100, 41102},
    {0x10de0188, 0x100, 46956},
    {0x10de0189, 0x100, 41378},
    {0x10de018a, 0x100, 45621},
    {0x10de018b, 0x100, 46886},
    {0x10de018d, 0x100, 41056},
    {0x10de0190, 0x100, 28301},
    {0x10de0191, 0x100, 28364},
    {0x10de0192, 0x100, 28277},
    {0x10de0193, 0x100, 28277},
    {0x10de0194, 0x100, 28388},
    {0x10de0197, 0x100, 50300},
    {0x10de019d, 0x100, 44150},
    {0x10de019e, 0x100, 43974},
    {0x10de01a0, 0x100, 40786},
    {0x10de01d0, 0x100, 27073},
    {0x10de01d1, 0x100, 27050},
    {0x10de01d2, 0x100, 27119},
    {0x10de01d3, 0x100, 26944},
    {0x10de01d6, 0x100, 36888},
    {0x10de01d7, 0x100, 45406},
    {0x10de01d8, 0x100, 36911},
    {0x10de01d9, 0x100, 36934},
    {0x10de01da, 0x100, 45383},
    {0x10de01db, 0x100, 45445},
    {0x10de01dc, 0x100, 43614},
    {0x10de01dd, 0x100, 27096},
    {0x10de01de, 0x100, 43571},
    {0x10de01df, 0x100, 26977},
    {0x10de01f0, 0x100, 41355},
    {0x10de0200, 0x100, 40894},
    {0x10de0201, 0x100, 40910},
    {0x10de0202, 0x100, 40933},
    {0x10de0203, 0x100, 43098},
    {0x10de0211, 0x100, 26330},
    {0x10de0212, 0x100, 26455},
    {0x10de0215, 0x100, 26399},
    {0x10de0218, 0x100, 26527},
    {0x10de0221, 0x100, 26022},
    {0x10de0222, 0x100, 26042},
    {0x10de0240, 0x100, 25946},
    {0x10de0241, 0x100, 25966},
    {0x10de0242, 0x100, 25753},
    {0x10de0244, 0x100, 36718},
    {0x10de0245, 0x100, 45583},
    {0x10de0247, 0x100, 36695},
    {0x10de0250, 0x100, 41546},
    {0x10de0251, 0x100, 41522},
    {0x10de0252, 0x100, 41414},
    {0x10de0253, 0x100, 41433},
    {0x10de0258, 0x100, 47048},
    {0x10de0259, 0x100, 47002},
    {0x10de025b, 0x100, 46979},
    {0x10de0280, 0x100, 41570},
    {0x10de0281, 0x100, 41457},
    {0x10de0282, 0x100, 41594},
    {0x10de0286, 0x100, 41488},
    {0x10de0288, 0x100, 47071},
    {0x10de0289, 0x100, 47025},
    {0x10de028c, 0x100, 47094},
    {0x10de0290, 0x100, 27486},
    {0x10de0291, 0x100, 27459},
    {0x10de0292, 0x100, 27409},
    {0x10de0293, 0x100, 27510},
    {0x10de0294, 0x100, 27584},
    {0x10de0295, 0x100, 27534},
    {0x10de0297, 0x100, 37158},
    {0x10de0298, 0x100, 37079},
    {0x10de0299, 0x100, 37105},
    {0x10de029a, 0x100, 43384},
    {0x10de029b, 0x100, 43226},
    {0x10de029c, 0x100, 44085},
    {0x10de029d, 0x100, 43592},
    {0x10de029e, 0x100, 43204},
    {0x10de029f, 0x100, 43949},
    {0x10de02a0, 0x100, 51385},
    {0x10de02e0, 0x100, 27215},
    {0x10de02e1, 0x100, 27165},
    {0x10de02e2, 0x100, 27023},
    {0x10de02e3, 0x100, 27432},
    {0x10de02e4, 0x100, 27557},
    {0x10de02e5, 0x100, 27165},
    {0x10de0300, 0x100, 29877},
    {0x10de0301, 0x100, 30220},
    {0x10de0302, 0x100, 30197},
    {0x10de0308, 0x100, 43362},
    {0x10de0309, 0x100, 43116},
    {0x10de0311, 0x100, 30041},
    {0x10de0312, 0x100, 30018},
    {0x10de0314, 0x100, 30070},
    {0x10de031a, 0x100, 30551},
    {0x10de031b, 0x100, 30576},
    {0x10de031c, 0x100, 44371},
    {0x10de0320, 0x100, 29918},
    {0x10de0321, 0x100, 29941},
    {0x10de0322, 0x100, 29918},
    {0x10de0323, 0x100, 29970},
    {0x10de0324, 0x100, 30463},
    {0x10de0325, 0x100, 30492},
    {0x10de0326, 0x100, 29995},
    {0x10de0327, 0x100, 29895},
    {0x10de0328, 0x100, 30430},
    {0x10de0329, 0x100, 30405},
    {0x10de032c, 0x100, 30517},
    {0x10de032d, 0x100, 30380},
    {0x10de032f, 0x100, 29918},
    {0x10de0330, 0x100, 30272},
    {0x10de0331, 0x100, 30249},
    {0x10de0332, 0x100, 30301},
    {0x10de0333, 0x100, 30351},
    {0x10de0334, 0x100, 30326},
    {0x10de0338, 0x100, 43453},
    {0x10de033f, 0x100, 44258},
    {0x10de0341, 0x100, 30118},
    {0x10de0342, 0x100, 30095},
    {0x10de0343, 0x100, 30147},
    {0x10de0344, 0x100, 30172},
    {0x10de0347, 0x100, 30601},
    {0x10de0348, 0x100, 30601},
    {0x10de034c, 0x100, 44323},
    {0x10de034e, 0x100, 43138},
    {0x10de038b, 0x100, 27265},
    {0x10de0390, 0x100, 27265},
    {0x10de0391, 0x100, 27192},
    {0x10de0392, 0x100, 27142},
    {0x10de0393, 0x100, 27000},
    {0x10de0394, 0x100, 27242},
    {0x10de0395, 0x100, 27000},
    {0x10de0397, 0x100, 37006},
    {0x10de0398, 0x100, 36957},
    {0x10de0399, 0x100, 36980},
    {0x10de039a, 0x100, 45712},
    {0x10de039b, 0x100, 37132},
    {0x10de039c, 0x100, 44107},
    {0x10de039e, 0x100, 44129},
    {0x10de03d0, 0x100, 25989},
    {0x10de03d1, 0x100, 25804},
    {0x10de03d2, 0x100, 25773},
    {0x10de03d5, 0x100, 25835},
    {0x10de03d6, 0x100, 26585},
    {0x10de0400, 0x100, 28135},
    {0x10de0401, 0x100, 28112},
    {0x10de0402, 0x100, 28112},
    {0x10de0403, 0x100, 28089},
    {0x10de0404, 0x100, 27849},
    {0x10de0405, 0x100, 29213},
    {0x10de0406, 0x100, 27786},
    {0x10de0407, 0x100, 28183},
    {0x10de0408, 0x100, 29552},
    {0x10de0409, 0x100, 28207},
    {0x10de040a, 0x100, 43681},
    {0x10de040b, 0x100, 45735},
    {0x10de040c, 0x100, 44193},
    {0x10de040d, 0x100, 43249},
    {0x10de040e, 0x100, 44172},
    {0x10de040f, 0x100, 43272},
    {0x10de0410, 0x100, 31222},
    {0x10de0414, 0x100, 29649},
    {0x10de0418, 0x100, 31244},
    {0x10de0420, 0x100, 27932},
    {0x10de0421, 0x100, 28066},
    {0x10de0422, 0x100, 27849},
    {0x10de0423, 0x100, 27786},
    {0x10de0424, 0x100, 27849},
    {0x10de0425, 0x100, 28159},
    {0x10de0426, 0x100, 28002},
    {0x10de0427, 0x100, 27978},
    {0x10de0428, 0x100, 27955},
    {0x10de0429, 0x100, 45514},
    {0x10de042a, 0x100, 45468},
    {0x10de042b, 0x100, 45491},
    {0x10de042c, 0x100, 28899},
    {0x10de042d, 0x100, 43659},
    {0x10de042e, 0x100, 28791},
    {0x10de042f, 0x100, 45668},
    {0x10de0531, 0x100, 26909},
    {0x10de0533, 0x100, 26550},
    {0x10de053a, 0x100, 26687},
    {0x10de053b, 0x100, 26687},
    {0x10de053e, 0x100, 26585},
    {0x10de05e0, 0x100, 34231},
    {0x10de05e1, 0x100, 34137},
    {0x10de05e2, 0x100, 34067},
    {0x10de05e3, 0x100, 34184},
    {0x10de05e6, 0x100, 34114},
    {0x10de05e7, 0x100, 50200},
    {0x10de05ea, 0x100, 34067},
    {0x10de05eb, 0x100, 34231},
    {0x10de05ed, 0x100, 46366},
    {0x10de05f1, 0x100, 34137},
    {0x10de05f2, 0x100, 34067},
    {0x10de05f8, 0x100, 46393},
    {0x10de05f9, 0x100, 43081},
    {0x10de05fd, 0x100, 44236},
    {0x10de05fe, 0x100, 44021},
    {0x10de05ff, 0x100, 43838},
    {0x10de0600, 0x100, 28336},
    {0x10de0601, 0x100, 29649},
    {0x10de0602, 0x100, 28254},
    {0x10de0603, 0x100, 31060},
    {0x10de0604, 0x100, 29733},
    {0x10de0605, 0x100, 29649},
    {0x10de0606, 0x100, 28231},
    {0x10de0607, 0x100, 32762},
    {0x10de0608, 0x100, 29852},
    {0x10de0609, 0x100, 28414},
    {0x10de060a, 0x100, 34160},
    {0x10de060b, 0x100, 29803},
    {0x10de060c, 0x100, 28439},
    {0x10de060d, 0x100, 28231},
    {0x10de060f, 0x100, 34207},
    {0x10de0610, 0x100, 29283},
    {0x10de0611, 0x100, 28254},
    {0x10de0612, 0x100, 29672},
    {0x10de0613, 0x100, 29708},
    {0x10de0614, 0x100, 29649},
    {0x10de0615, 0x100, 32785},
    {0x10de0617, 0x100, 29852},
    {0x10de0618, 0x100, 34090},
    {0x10de0619, 0x100, 43996},
    {0x10de061a, 0x100, 43726},
    {0x10de061b, 0x100, 46821},
    {0x10de061c, 0x100, 43636},
    {0x10de061d, 0x100, 43430},
    {0x10de061e, 0x100, 43748},
    {0x10de061f, 0x100, 43860},
    {0x10de0620, 0x100, 29649},
    {0x10de0621, 0x100, 31038},
    {0x10de0622, 0x100, 29369},
    {0x10de0623, 0x100, 29260},
    {0x10de0624, 0x100, 29467},
    {0x10de0625, 0x100, 29341},
    {0x10de0626, 0x100, 30900},
    {0x10de0627, 0x100, 30945},
    {0x10de0628, 0x100, 29827},
    {0x10de062a, 0x100, 29624},
    {0x10de062b, 0x100, 29779},
    {0x10de062c, 0x100, 29827},
    {0x10de062d, 0x100, 29369},
    {0x10de062e, 0x100, 29369},
    {0x10de062f, 0x100, 29757},
    {0x10de0630, 0x100, 29369},
    {0x10de0631, 0x100, 32738},
    {0x10de0632, 0x100, 32714},
    {0x10de0633, 0x100, 30967},
    {0x10de0635, 0x100, 29283},
    {0x10de0637, 0x100, 29369},
    {0x10de0638, 0x100, 43317},
    {0x10de063a, 0x100, 43407},
    {0x10de063f, 0x100, 29237},
    {0x10de0640, 0x100, 29167},
    {0x10de0641, 0x100, 28899},
    {0x10de0642, 0x100, 24344},
    {0x10de0643, 0x100, 29167},
    {0x10de0644, 0x100, 29144},
    {0x10de0645, 0x100, 29144},
    {0x10de0646, 0x100, 30821},
    {0x10de0647, 0x100, 29528},
    {0x10de0648, 0x100, 29504},
    {0x10de0649, 0x100, 29528},
    {0x10de064a, 0x100, 29600},
    {0x10de064b, 0x100, 29190},
    {0x10de064c, 0x100, 29576},
    {0x10de064e, 0x100, 29307},
    {0x10de0651, 0x100, 30691},
    {0x10de0652, 0x100, 30922},
    {0x10de0653, 0x100, 30877},
    {0x10de0654, 0x100, 31015},
    {0x10de0655, 0x100, 30843},
    {0x10de0656, 0x100, 30843},
    {0x10de0658, 0x100, 43793},
    {0x10de0659, 0x100, 44215},
    {0x10de065a, 0x100, 43294},
    {0x10de065b, 0x100, 28899},
    {0x10de065c, 0x100, 44279},
    {0x10de065d, 0x100, 29101},
    {0x10de065f, 0x100, 30734},
    {0x10de06c0, 0x100, 34479},
    {0x10de06c4, 0x100, 34409},
    {0x10de06ca, 0x100, 34502},
    {0x10de06cb, 0x100, 34479},
    {0x10de06cd, 0x100, 34432},
    {0x10de06d1, 0x100, 50227},
    {0x10de06d2, 0x100, 50665},
    {0x10de06d8, 0x100, 43043},
    {0x10de06d9, 0x100, 42947},
    {0x10de06da, 0x100, 42966},
    {0x10de06dc, 0x100, 43043},
    {0x10de06dd, 0x100, 42871},
    {0x10de06de, 0x100, 51094},
    {0x10de06df, 0x100, 50684},
    {0x10de06e0, 0x100, 28692},
    {0x10de06e1, 0x100, 28715},
    {0x10de06e2, 0x100, 27829},
    {0x10de06e3, 0x100, 27786},
    {0x10de06e4, 0x100, 27872},
    {0x10de06e5, 0x100, 28814},
    {0x10de06e6, 0x100, 30626},
    {0x10de06e7, 0x100, 28768},
    {0x10de06e8, 0x100, 28547},
    {0x10de06e9, 0x100, 28814},
    {0x10de06ea, 0x100, 45537},
    {0x10de06eb, 0x100, 45560},
    {0x10de06ec, 0x100, 30669},
    {0x10de06ed, 0x100, 29392},
    {0x10de06ee, 0x100, 29425},
    {0x10de06ef, 0x100, 30647},
    {0x10de06f1, 0x100, 30669},
    {0x10de06f8, 0x100, 45758},
    {0x10de06f9, 0x100, 43702},
    {0x10de06fa, 0x100, 45826},
    {0x10de06fb, 0x100, 43771},
    {0x10de06fd, 0x100, 45690},
    {0x10de06ff, 0x100, 42042},
    {0x10de07e0, 0x100, 26875},
    {0x10de07e1, 0x100, 26778},
    {0x10de07e2, 0x100, 26653},
    {0x10de07e3, 0x100, 26619},
    {0x10de07e5, 0x100, 26744},
    {0x10de0840, 0x100, 27682},
    {0x10de0844, 0x100, 28484},
    {0x10de0845, 0x100, 27703},
    {0x10de0846, 0x100, 28527},
    {0x10de0847, 0x100, 28464},
    {0x10de0848, 0x100, 27766},
    {0x10de0849, 0x100, 27662},
    {0x10de084a, 0x100, 51397},
    {0x10de084b, 0x100, 27662},
    {0x10de084c, 0x100, 51462},
    {0x10de084d, 0x100, 51416},
    {0x10de084f, 0x100, 27608},
    {0x10de0860, 0x100, 28612},
    {0x10de0861, 0x100, 28879},
    {0x10de0862, 0x100, 28970},
    {0x10de0863, 0x100, 28922},
    {0x10de0864, 0x100, 28612},
    {0x10de0865, 0x100, 28632},
    {0x10de0866, 0x100, 28970},
    {0x10de0867, 0x100, 28879},
    {0x10de0868, 0x100, 51439},
    {0x10de0869, 0x100, 28879},
    {0x10de086a, 0x100, 28879},
    {0x10de086c, 0x100, 28658},
    {0x10de086d, 0x100, 28527},
    {0x10de086e, 0x100, 28484},
    {0x10de086f, 0x100, 27703},
    {0x10de0870, 0x100, 28922},
    {0x10de0871, 0x100, 28527},
    {0x10de0872, 0x100, 30713},
    {0x10de0873, 0x100, 30713},
    {0x10de0874, 0x100, 42082},
    {0x10de0876, 0x100, 28943},
    {0x10de087a, 0x100, 28879},
    {0x10de087d, 0x100, 42082},
    {0x10de087e, 0x100, 42106},
    {0x10de087f, 0x100, 42106},
    {0x10de08a0, 0x100, 25637},
    {0x10de08a2, 0x100, 25637},
    {0x10de08a3, 0x100, 25637},
    {0x10de08a4, 0x100, 25637},
    {0x10de08a5, 0x100, 25637},
    {0x10de0a20, 0x100, 30967},
    {0x10de0a21, 0x100, 31270},
    {0x10de0a22, 0x100, 25598},
    {0x10de0a23, 0x100, 25474},
    {0x10de0a24, 0x100, 25657},
    {0x10de0a26, 0x100, 25657},
    {0x10de0a27, 0x100, 25657},
    {0x10de0a28, 0x100, 31086},
    {0x10de0a29, 0x100, 31270},
    {0x10de0a2a, 0x100, 31086},
    {0x10de0a2b, 0x100, 31270},
    {0x10de0a2c, 0x100, 42518},
    {0x10de0a2d, 0x100, 31176},
    {0x10de0a30, 0x100, 25696},
    {0x10de0a32, 0x100, 31338},
    {0x10de0a34, 0x100, 31131},
    {0x10de0a35, 0x100, 31199},
    {0x10de0a38, 0x100, 42853},
    {0x10de0a3c, 0x100, 44301},
    {0x10de0a60, 0x100, 30734},
    {0x10de0a62, 0x100, 25455},
    {0x10de0a63, 0x100, 25559},
    {0x10de0a64, 0x100, 42082},
    {0x10de0a65, 0x100, 25474},
    {0x10de0a66, 0x100, 25559},
    {0x10de0a67, 0x100, 25598},
    {0x10de0a68, 0x100, 30669},
    {0x10de0a69, 0x100, 30669},
    {0x10de0a6a, 0x100, 42407},
    {0x10de0a6c, 0x100, 42454},
    {0x10de0a6e, 0x100, 25539},
    {0x10de0a6f, 0x100, 42082},
    {0x10de0a70, 0x100, 25578},
    {0x10de0a71, 0x100, 25539},
    {0x10de0a72, 0x100, 25578},
    {0x10de0a73, 0x100, 25539},
    {0x10de0a74, 0x100, 30754},
    {0x10de0a75, 0x100, 25578},
    {0x10de0a76, 0x100, 42093},
    {0x10de0a78, 0x100, 43814},
    {0x10de0a7a, 0x100, 25617},
    {0x10de0a7b, 0x100, 25696},
    {0x10de0a7c, 0x100, 43883},
    {0x10de0ca0, 0x100, 31222},
    {0x10de0ca2, 0x100, 31154},
    {0x10de0ca3, 0x100, 31109},
    {0x10de0ca4, 0x100, 31316},
    {0x10de0ca5, 0x100, 30967},
    {0x10de0ca7, 0x100, 31222},
    {0x10de0ca8, 0x100, 32832},
    {0x10de0ca9, 0x100, 32808},
    {0x10de0cac, 0x100, 30989},
    {0x10de0caf, 0x100, 31293},
    {0x10de0cb0, 0x100, 32856},
    {0x10de0cb1, 0x100, 32880},
    {0x10de0cbc, 0x100, 43339},
    {0x10de0dc0, 0x100, 31496},
    {0x10de0dc4, 0x100, 32904},
    {0x10de0dc5, 0x100, 32927},
    {0x10de0dc6, 0x100, 32927},
    {0x10de0dcd, 0x100, 31749},
    {0x10de0dce, 0x100, 31749},
    {0x10de0dd1, 0x100, 34385},
    {0x10de0dd2, 0x100, 31518},
    {0x10de0dd3, 0x100, 31473},
    {0x10de0dd6, 0x100, 31726},
    {0x10de0dd8, 0x100, 42794},
    {0x10de0dda, 0x100, 42813},
    {0x10de0de0, 0x100, 31496},
    {0x10de0de1, 0x100, 31451},
    {0x10de0de2, 0x100, 31383},
    {0x10de0de3, 0x100, 32082},
    {0x10de0de4, 0x100, 31541},
    {0x10de0de5, 0x100, 31633},
    {0x10de0de7, 0x100, 31823},
    {0x10de0de8, 0x100, 31893},
    {0x10de0de9, 0x100, 31916},
    {0x10de0dea, 0x100, 25866},
    {0x10de0deb, 0x100, 31749},
    {0x10de0dec, 0x100, 31610},
    {0x10de0ded, 0x100, 31563},
    {0x10de0dee, 0x100, 31360},
    {0x10de0def, 0x100, 42552},
    {0x10de0df0, 0x100, 31428},
    {0x10de0df1, 0x100, 31405},
    {0x10de0df2, 0x100, 31473},
    {0x10de0df3, 0x100, 31405},
    {0x10de0df4, 0x100, 31655},
    {0x10de0df5, 0x100, 31610},
    {0x10de0df6, 0x100, 31726},
    {0x10de0df7, 0x100, 31563},
    {0x10de0df8, 0x100, 43025},
    {0x10de0df9, 0x100, 42986},
    {0x10de0dfa, 0x100, 42774},
    {0x10de0dfc, 0x100, 42535},
    {0x10de0e22, 0x100, 34254},
    {0x10de0e23, 0x100, 34304},
    {0x10de0e24, 0x100, 34277},
    {0x10de0e30, 0x100, 34455},
    {0x10de0e31, 0x100, 34526},
    {0x10de0e3a, 0x100, 42833},
    {0x10de0e3b, 0x100, 42890},
    {0x10de0f00, 0x100, 31983},
    {0x10de0f01, 0x100, 31845},
    {0x10de0f02, 0x100, 32462},
    {0x10de0f03, 0x100, 31823},
    {0x10de0f06, 0x100, 32462},
    {0x10de0fa0, 0x100, 24844},
    {0x10de0fa7, 0x100, 50169},
    {0x10de0fc0, 0x100, 32127},
    {0x10de0fc1, 0x100, 32105},
    {0x10de0fc2, 0x100, 32005},
    {0x10de0fc4, 0x100, 24281},
    {0x10de0fc5, 0x100, 30798},
    {0x10de0fc6, 0x100, 34971},
    {0x10de0fc8, 0x100, 32530},
    {0x10de0fc9, 0x100, 32462},
    {0x10de0fcb, 0x100, 24435},
    {0x10de0fcc, 0x100, 32417},
    {0x10de0fcd, 0x100, 32656},
    {0x10de0fce, 0x100, 32205},
    {0x10de0fcf, 0x100, 24509},
    {0x10de0fd0, 0x100, 42349},
    {0x10de0fd1, 0x100, 32315},
    {0x10de0fd2, 0x100, 32182},
    {0x10de0fd3, 0x100, 32205},
    {0x10de0fd4, 0x100, 35215},
    {0x10de0fd5, 0x100, 32338},
    {0x10de0fd6, 0x100, 42317},
    {0x10de0fd7, 0x100, 24783},
    {0x10de0fd8, 0x100, 32231},
    {0x10de0fd9, 0x100, 32292},
    {0x10de0fda, 0x100, 24722},
    {0x10de0fdb, 0x100, 24763},
    {0x10de0fdc, 0x100, 24822},
    {0x10de0fdd, 0x100, 24800},
    {0x10de0fde, 0x100, 24741},
    {0x10de0fdf, 0x100, 32552},
    {0x10de0fe0, 0x100, 35239},
    {0x10de0fe1, 0x100, 32484},
    {0x10de0fe2, 0x100, 32575},
    {0x10de0fe3, 0x100, 32575},
    {0x10de0fe4, 0x100, 32598},
    {0x10de0fe5, 0x100, 37220},
    {0x10de0fe6, 0x100, 25116},
    {0x10de0fe7, 0x100, 25164},
    {0x10de0fe8, 0x100, 42334},
    {0x10de0fe9, 0x100, 32621},
    {0x10de0fea, 0x100, 32679},
    {0x10de0fec, 0x100, 26835},
    {0x10de0fed, 0x100, 27726},
    {0x10de0fee, 0x100, 27642},
    {0x10de0fef, 0x100, 25352},
    {0x10de0ff0, 0x100, 42361},
    {0x10de0ff1, 0x100, 42391},
    {0x10de0ff2, 0x100, 25101},
    {0x10de0ff3, 0x100, 44724},
    {0x10de0ff5, 0x100, 25139},
    {0x10de0ff6, 0x100, 44455},
    {0x10de0ff7, 0x100, 25186},
    {0x10de0ff8, 0x100, 44804},
    {0x10de0ff9, 0x100, 44516},
    {0x10de0ffa, 0x100, 44885},
    {0x10de0ffb, 0x100, 44537},
    {0x10de0ffc, 0x100, 44434},
    {0x10de0ffd, 0x100, 42503},
    {0x10de0ffe, 0x100, 44496},
    {0x10de0fff, 0x100, 42910},
    {0x10de1001, 0x100, 36640},
    {0x10de1003, 0x100, 36667},
    {0x10de1004, 0x100, 35893},
    {0x10de1005, 0x100, 36557},
    {0x10de1007, 0x100, 35916},
    {0x10de1008, 0x100, 35972},
    {0x10de100a, 0x100, 35946},
    {0x10de100c, 0x100, 36582},
    {0x10de101e, 0x100, 50415},
    {0x10de101f, 0x100, 50398},
    {0x10de1020, 0x100, 50415},
    {0x10de1021, 0x100, 50433},
    {0x10de1022, 0x100, 50452},
    {0x10de1023, 0x100, 50542},
    {0x10de1024, 0x100, 50506},
    {0x10de1026, 0x100, 50488},
    {0x10de1027, 0x100, 50578},
    {0x10de1028, 0x100, 50470},
    {0x10de1029, 0x100, 50560},
    {0x10de102a, 0x100, 50597},
    {0x10de102d, 0x100, 50631},
    {0x10de102e, 0x100, 50524},
    {0x10de102f, 0x100, 51001},
    {0x10de103a, 0x100, 44904},
    {0x10de103c, 0x100, 44865},
    {0x10de103f, 0x100, 50977},
    {0x10de1040, 0x100, 31541},
    {0x10de1042, 0x100, 25715},
    {0x10de1048, 0x100, 25734},
    {0x10de1049, 0x100, 31867},
    {0x10de104a, 0x100, 31823},
    {0x10de104b, 0x100, 31957},
    {0x10de104c, 0x100, 32373},
    {0x10de104d, 0x100, 32395},
    {0x10de1050, 0x100, 31563},
    {0x10de1051, 0x100, 31586},
    {0x10de1052, 0x100, 31563},
    {0x10de1054, 0x100, 25676},
    {0x10de1055, 0x100, 25676},
    {0x10de1056, 0x100, 42486},
    {0x10de1057, 0x100, 45780},
    {0x10de1058, 0x100, 25866},
    {0x10de1059, 0x100, 25866},
    {0x10de105a, 0x100, 25866},
    {0x10de105b, 0x100, 26724},
    {0x10de107c, 0x100, 42471},
    {0x10de107d, 0x100, 42439},
    {0x10de1080, 0x100, 34844},
    {0x10de1081, 0x100, 34767},
    {0x10de1082, 0x100, 34737},
    {0x10de1084, 0x100, 34622},
    {0x10de1086, 0x100, 34790},
    {0x10de1087, 0x100, 34701},
    {0x10de1088, 0x100, 34921},
    {0x10de1089, 0x100, 34867},
    {0x10de108b, 0x100, 34844},
    {0x10de108e, 0x100, 50281},
    {0x10de1091, 0x100, 50724},
    {0x10de1094, 0x100, 50705},
    {0x10de1096, 0x100, 50254},
    {0x10de109a, 0x100, 43005},
    {0x10de109b, 0x100, 43062},
    {0x10de10c0, 0x100, 28738},
    {0x10de10c3, 0x100, 27902},
    {0x10de10c5, 0x100, 25657},
    {0x10de10d8, 0x100, 42424},
    {0x10de1140, 0x100, 25886},
    {0x10de1180, 0x100, 35433},
    {0x10de1182, 0x100, 35706},
    {0x10de1183, 0x100, 35189},
    {0x10de1184, 0x100, 35810},
    {0x10de1185, 0x100, 35132},
    {0x10de1186, 0x100, 35189},
    {0x10de1187, 0x100, 35626},
    {0x10de1188, 0x100, 35505},
    {0x10de1189, 0x100, 35275},
    {0x10de118a, 0x100, 25369},
    {0x10de118b, 0x100, 25224},
    {0x10de118c, 0x100, 25251},
    {0x10de118d, 0x100, 25299},
    {0x10de118e, 0x100, 35649},
    {0x10de118f, 0x100, 50381},
    {0x10de1191, 0x100, 35676},
    {0x10de1193, 0x100, 35732},
    {0x10de1194, 0x100, 50615},
    {0x10de1195, 0x100, 35159},
    {0x10de1198, 0x100, 36134},
    {0x10de1199, 0x100, 36110},
    {0x10de119a, 0x100, 36086},
    {0x10de119d, 0x100, 35857},
    {0x10de119e, 0x100, 36026},
    {0x10de119f, 0x100, 36002},
    {0x10de11a0, 0x100, 35456},
    {0x10de11a1, 0x100, 35322},
    {0x10de11a2, 0x100, 35396},
    {0x10de11a3, 0x100, 35480},
    {0x10de11a4, 0x100, 24612},
    {0x10de11a5, 0x100, 24612},
    {0x10de11a7, 0x100, 35371},
    {0x10de11a8, 0x100, 44824},
    {0x10de11a9, 0x100, 36110},
    {0x10de11aa, 0x100, 24629},
    {0x10de11ac, 0x100, 24596},
    {0x10de11af, 0x100, 25081},
    {0x10de11b0, 0x100, 25321},
    {0x10de11b1, 0x100, 25274},
    {0x10de11b4, 0x100, 44743},
    {0x10de11b6, 0x100, 44641},
    {0x10de11b7, 0x100, 44703},
    {0x10de11b8, 0x100, 44824},
    {0x10de11ba, 0x100, 44763},
    {0x10de11bb, 0x100, 42928},
    {0x10de11bc, 0x100, 44783},
    {0x10de11bd, 0x100, 44682},
    {0x10de11be, 0x100, 44620},
    {0x10de11bf, 0x100, 25209},
    {0x10de11c0, 0x100, 35109},
    {0x10de11c1, 0x100, 24297},
    {0x10de11c2, 0x100, 35047},
    {0x10de11c3, 0x100, 35079},
    {0x10de11c4, 0x100, 34944},
    {0x10de11c5, 0x100, 32530},
    {0x10de11c6, 0x100, 35021},
    {0x10de11c7, 0x100, 35574},
    {0x10de11c8, 0x100, 34994},
    {0x10de11cb, 0x100, 32530},
    {0x10de11d0, 0x100, 24702},
    {0x10de11d1, 0x100, 24682},
    {0x10de11d2, 0x100, 24662},
    {0x10de11d3, 0x100, 24646},
    {0x10de11e0, 0x100, 35833},
    {0x10de11e1, 0x100, 35786},
    {0x10de11e2, 0x100, 35786},
    {0x10de11e3, 0x100, 35762},
    {0x10de11fa, 0x100, 44662},
    {0x10de11fc, 0x100, 44558},
    {0x10de11ff, 0x100, 42361},
    {0x10de1200, 0x100, 34675},
    {0x10de1201, 0x100, 34599},
    {0x10de1202, 0x100, 34737},
    {0x10de1203, 0x100, 34330},
    {0x10de1205, 0x100, 34359},
    {0x10de1206, 0x100, 34576},
    {0x10de1207, 0x100, 32266},
    {0x10de1208, 0x100, 34649},
    {0x10de1210, 0x100, 34820},
    {0x10de1211, 0x100, 34897},
    {0x10de1212, 0x100, 35347},
    {0x10de1213, 0x100, 35298},
    {0x10de1241, 0x100, 31700},
    {0x10de1243, 0x100, 31678},
    {0x10de1244, 0x100, 34550},
    {0x10de1245, 0x100, 32954},
    {0x10de1246, 0x100, 31726},
    {0x10de1247, 0x100, 31772},
    {0x10de1248, 0x100, 31772},
    {0x10de1249, 0x100, 32984},
    {0x10de124b, 0x100, 32127},
    {0x10de124d, 0x100, 31772},
    {0x10de1251, 0x100, 31800},
    {0x10de1280, 0x100, 32060},
    {0x10de1281, 0x100, 32395},
    {0x10de1282, 0x100, 32153},
    {0x10de1283, 0x100, 24313},
    {0x10de1284, 0x100, 32031},
    {0x10de1285, 0x100, 24879},
    {0x10de1286, 0x100, 32417},
    {0x10de1287, 0x100, 32462},
    {0x10de1288, 0x100, 32417},
    {0x10de1289, 0x100, 32395},
    {0x10de128b, 0x100, 32395},
    {0x10de1290, 0x100, 32484},
    {0x10de1291, 0x100, 32507},
    {0x10de1292, 0x100, 32552},
    {0x10de1293, 0x100, 32484},
    {0x10de1294, 0x100, 32552},
    {0x10de1295, 0x100, 26855},
    {0x10de1296, 0x100, 27746},
    {0x10de1298, 0x100, 32439},
    {0x10de1299, 0x100, 28571},
    {0x10de129a, 0x100, 28507},
    {0x10de12ad, 0x100, 24933},
    {0x10de12ae, 0x100, 24914},
    {0x10de12af, 0x100, 24949},
    {0x10de12b0, 0x100, 24896},
    {0x10de12b1, 0x100, 24862},
    {0x10de12b9, 0x100, 44924},
    {0x10de12ba, 0x100, 44845},
    {0x10de130b, 0x100, 42746},
    {0x10de1340, 0x100, 27809},
    {0x10de1341, 0x100, 28026},
    {0x10de1344, 0x100, 28046},
    {0x10de1346, 0x100, 28838},
    {0x10de1347, 0x100, 29013},
    {0x10de1348, 0x100, 29074},
    {0x10de1349, 0x100, 28838},
    {0x10de134b, 0x100, 29033},
    {0x10de134d, 0x100, 29033},
    {0x10de134e, 0x100, 28858},
    {0x10de134f, 0x100, 28591},
    {0x10de137a, 0x100, 44963},
    {0x10de137b, 0x100, 45228},
    {0x10de137d, 0x100, 28993},
    {0x10de1380, 0x100, 35574},
    {0x10de1381, 0x100, 35551},
    {0x10de1382, 0x100, 35528},
    {0x10de1389, 0x100, 25406},
    {0x10de1390, 0x100, 28046},
    {0x10de1391, 0x100, 36062},
    {0x10de1392, 0x100, 36086},
    {0x10de1393, 0x100, 28026},
    {0x10de1398, 0x100, 28046},
    {0x10de1399, 0x100, 29054},
    {0x10de139a, 0x100, 36181},
    {0x10de139b, 0x100, 36317},
    {0x10de139c, 0x100, 29013},
    {0x10de139d, 0x100, 35574},
    {0x10de13ad, 0x100, 24983},
    {0x10de13ae, 0x100, 24966},
    {0x10de13b0, 0x100, 45066},
    {0x10de13b1, 0x100, 44998},
    {0x10de13b2, 0x100, 45319},
    {0x10de13b3, 0x100, 44599},
    {0x10de13b4, 0x100, 45339},
    {0x10de13b6, 0x100, 45019},
    {0x10de13b9, 0x100, 42569},
    {0x10de13ba, 0x100, 44579},
    {0x10de13bb, 0x100, 44944},
    {0x10de13bc, 0x100, 44476},
    {0x10de13bd, 0x100, 50648},
    {0x10de13be, 0x100, 24966},
    {0x10de13bf, 0x100, 24983},
    {0x10de13c0, 0x100, 36412},
    {0x10de13c2, 0x100, 36365},
    {0x10de13c4, 0x100, 24329},
    {0x10de13d7, 0x100, 36533},
    {0x10de13d8, 0x100, 36283},
    {0x10de13d9, 0x100, 36341},
    {0x10de13da, 0x100, 36477},
    {0x10de13e4, 0x100, 41683},
    {0x10de13e7, 0x100, 36435},
    {0x10de13f0, 0x100, 45176},
    {0x10de13f1, 0x100, 45135},
    {0x10de13f2, 0x100, 50792},
    {0x10de13f3, 0x100, 50776},
    {0x10de13f8, 0x100, 45196},
    {0x10de13f9, 0x100, 45155},
    {0x10de13fa, 0x100, 45114},
    {0x10de13fb, 0x100, 45254},
    {0x10de1401, 0x100, 36205},
    {0x10de1402, 0x100, 36158},
    {0x10de1404, 0x100, 36228},
    {0x10de1406, 0x100, 36256},
    {0x10de1407, 0x100, 35600},
    {0x10de1427, 0x100, 36341},
    {0x10de1430, 0x100, 45046},
    {0x10de1431, 0x100, 50743},
    {0x10de1436, 0x100, 45087},
    {0x10de15c2, 0x100, 24127},
    {0x10de15f0, 0x100, 44394},
    {0x10de15f9, 0x100, 50826},
    {0x10de15fa, 0x100, 24358},
    {0x10de15fb, 0x100, 25024},
    {0x10de15fc, 0x100, 50854},
    {0x10de15ff, 0x100, 25002},
    {0x10de1613, 0x100, 25422},
    {0x10de1617, 0x100, 36533},
    {0x10de1618, 0x100, 36388},
    {0x10de1619, 0x100, 36341},
    {0x10de161a, 0x100, 36477},
    {0x10de1667, 0x100, 36341},
    {0x10de1676, 0x100, 45087},
    {0x10de174d, 0x100, 37265},
    {0x10de174e, 0x100, 37244},
    {0x10de1789, 0x100, 25386},
    {0x10de179c, 0x100, 29033},
    {0x10de17c2, 0x100, 36613},
    {0x10de17c8, 0x100, 36507},
    {0x10de17f0, 0x100, 45274},
    {0x10de17f1, 0x100, 45294},
    {0x10de17fd, 0x100, 50759},
    {0x10de1b00, 0x100, 50092},
    {0x10de1b01, 0x100, 33656},
    {0x10de1b02, 0x100, 50114},
    {0x10de1b06, 0x100, 33629},
    {0x10de1b07, 0x100, 42584},
    {0x10de1b30, 0x100, 46327},
    {0x10de1b38, 0x100, 50898},
    {0x10de1b39, 0x100, 50809},
    {0x10de1b80, 0x100, 33574},
    {0x10de1b81, 0x100, 33449},
    {0x10de1b82, 0x100, 33547},
    {0x10de1b83, 0x100, 33282},
    {0x10de1b84, 0x100, 33226},
    {0x10de1b87, 0x100, 42600},
    {0x10de1ba0, 0x100, 33598},
    {0x10de1ba1, 0x100, 33516},
    {0x10de1ba2, 0x100, 33516},
    {0x10de1bad, 0x100, 33473},
    {0x10de1bb0, 0x100, 46189},
    {0x10de1bb1, 0x100, 46089},
    {0x10de1bb3, 0x100, 50882},
    {0x10de1bb4, 0x100, 50915},
    {0x10de1bb5, 0x100, 46255},
    {0x10de1bb6, 0x100, 46209},
    {0x10de1bb7, 0x100, 46109},
    {0x10de1bb8, 0x100, 46016},
    {0x10de1bb9, 0x100, 46136},
    {0x10de1bbb, 0x100, 46043},
    {0x10de1bc7, 0x100, 42616},
    {0x10de1be0, 0x100, 33598},
    {0x10de1be1, 0x100, 33516},
    {0x10de1c02, 0x100, 33226},
    {0x10de1c03, 0x100, 33282},
    {0x10de1c04, 0x100, 33254},
    {0x10de1c06, 0x100, 33310},
    {0x10de1c07, 0x100, 42648},
    {0x10de1c09, 0x100, 42632},
    {0x10de1c20, 0x100, 33345},
    {0x10de1c21, 0x100, 33192},
    {0x10de1c22, 0x100, 33101},
    {0x10de1c23, 0x100, 33411},
    {0x10de1c30, 0x100, 45895},
    {0x10de1c31, 0x100, 45996},
    {0x10de1c35, 0x100, 45942},
    {0x10de1c36, 0x100, 42664},
    {0x10de1c60, 0x100, 33376},
    {0x10de1c61, 0x100, 33192},
    {0x10de1c62, 0x100, 33101},
    {0x10de1c81, 0x100, 33014},
    {0x10de1c82, 0x100, 33132},
    {0x10de1c83, 0x100, 33073},
    {0x10de1c8c, 0x100, 33192},
    {0x10de1c8d, 0x100, 33101},
    {0x10de1c8f, 0x100, 33159},
    {0x10de1c90, 0x100, 37286},
    {0x10de1c91, 0x100, 33038},
    {0x10de1c92, 0x100, 33101},
    {0x10de1c94, 0x100, 37370},
    {0x10de1c96, 0x100, 37370},
    {0x10de1cb1, 0x100, 45848},
    {0x10de1cb2, 0x100, 46282},
    {0x10de1cb3, 0x100, 46070},
    {0x10de1cb6, 0x100, 46347},
    {0x10de1cba, 0x100, 45915},
    {0x10de1cbb, 0x100, 45868},
    {0x10de1cbc, 0x100, 46301},
    {0x10de1cbd, 0x100, 46347},
    {0x10de1ccc, 0x100, 33192},
    {0x10de1ccd, 0x100, 33101},
    {0x10de1cfa, 0x100, 45895},
    {0x10de1cfb, 0x100, 45848},
    {0x10de1d01, 0x100, 30798},
    {0x10de1d02, 0x100, 30775},
    {0x10de1d10, 0x100, 37286},
    {0x10de1d11, 0x100, 37307},
    {0x10de1d12, 0x100, 37286},
    {0x10de1d13, 0x100, 37328},
    {0x10de1d16, 0x100, 37349},
    {0x10de1d33, 0x100, 46163},
    {0x10de1d34, 0x100, 46236},
    {0x10de1d52, 0x100, 37328},
    {0x10de1d56, 0x100, 37349},
    {0x10de1d81, 0x100, 50077},
    {0x10de1d83, 0x100, 24146},
    {0x10de1d84, 0x100, 24165},
    {0x10de1db0, 0x100, 50344},
    {0x10de1db1, 0x100, 51243},
    {0x10de1db2, 0x100, 51159},
    {0x10de1db3, 0x100, 51215},
    {0x10de1db5, 0x100, 51271},
    {0x10de1db7, 0x100, 51187},
    {0x10de1db8, 0x100, 51299},
    {0x10de1dba, 0x100, 44414},
    {0x10de1dbd, 0x100, 50318},
    {0x10de1dc1, 0x100, 24146},
    {0x10de1df0, 0x100, 50931},
    {0x10de1df2, 0x100, 50954},
    {0x10de1df4, 0x100, 24165},
    {0x10de1df5, 0x100, 51243},
    {0x10de1e02, 0x100, 50060},
    {0x10de1e03, 0x100, 38183},
    {0x10de1e04, 0x100, 38156},
    {0x10de1e07, 0x100, 38312},
    {0x10de1e09, 0x100, 24233},
    {0x10de1e2d, 0x100, 38266},
    {0x10de1e2e, 0x100, 38215},
    {0x10de1e30, 0x100, 46679},
    {0x10de1e35, 0x100, 51026},
    {0x10de1e36, 0x100, 46656},
    {0x10de1e37, 0x100, 51043},
    {0x10de1e38, 0x100, 51137},
    {0x10de1e78, 0x100, 46679},
    {0x10de1e81, 0x100, 38081},
    {0x10de1e82, 0x100, 37995},
    {0x10de1e84, 0x100, 37920},
    {0x10de1e87, 0x100, 38050},
    {0x10de1e89, 0x100, 37573},
    {0x10de1e90, 0x100, 38019},
    {0x10de1e91, 0x100, 37950},
    {0x10de1e93, 0x100, 38111},
    {0x10de1eae, 0x100, 34024},
    {0x10de1eb0, 0x100, 46557},
    {0x10de1eb1, 0x100, 46496},
    {0x10de1eb4, 0x100, 49972},
    {0x10de1eb5, 0x100, 46580},
    {0x10de1eb6, 0x100, 46519},
    {0x10de1eb8, 0x100, 51121},
    {0x10de1eba, 0x100, 42709},
    {0x10de1ec2, 0x100, 37920},
    {0x10de1ec7, 0x100, 37920},
    {0x10de1ed0, 0x100, 38019},
    {0x10de1ed1, 0x100, 37950},
    {0x10de1ed3, 0x100, 38111},
    {0x10de1ef5, 0x100, 46618},
    {0x10de1f02, 0x100, 37748},
    {0x10de1f03, 0x100, 37597},
    {0x10de1f06, 0x100, 37718},
    {0x10de1f07, 0x100, 37889},
    {0x10de1f08, 0x100, 37687},
    {0x10de1f09, 0x100, 33933},
    {0x10de1f0a, 0x100, 33712},
    {0x10de1f0b, 0x100, 24217},
    {0x10de1f10, 0x100, 37772},
    {0x10de1f11, 0x100, 37656},
    {0x10de1f12, 0x100, 37626},
    {0x10de1f14, 0x100, 37842},
    {0x10de1f15, 0x100, 37656},
    {0x10de1f36, 0x100, 46420},
    {0x10de1f42, 0x100, 37718},
    {0x10de1f47, 0x100, 37718},
    {0x10de1f50, 0x100, 37803},
    {0x10de1f51, 0x100, 37656},
    {0x10de1f54, 0x100, 37772},
    {0x10de1f55, 0x100, 37656},
    {0x10de1f76, 0x100, 46458},
    {0x10de1f82, 0x100, 33712},
    {0x10de1f83, 0x100, 33688},
    {0x10de1f91, 0x100, 33767},
    {0x10de1f92, 0x100, 33736},
    {0x10de1f94, 0x100, 33736},
    {0x10de1f95, 0x100, 33875},
    {0x10de1f96, 0x100, 33767},
    {0x10de1f97, 0x100, 37391},
    {0x10de1f98, 0x100, 37391},
    {0x10de1f99, 0x100, 33767},
    {0x10de1f9c, 0x100, 37391},
    {0x10de1f9d, 0x100, 33767},
    {0x10de1f9f, 0x100, 37412},
    {0x10de1fa0, 0x100, 37412},
    {0x10de1fb0, 0x100, 46707},
    {0x10de1fb1, 0x100, 50006},
    {0x10de1fb2, 0x100, 46769},
    {0x10de1fb6, 0x100, 50018},
    {0x10de1fb7, 0x100, 49983},
    {0x10de1fb8, 0x100, 46734},
    {0x10de1fb9, 0x100, 46707},
    {0x10de1fba, 0x100, 50041},
    {0x10de1fbb, 0x100, 46795},
    {0x10de1fbc, 0x100, 49924},
    {0x10de1fd9, 0x100, 33806},
    {0x10de1fdd, 0x100, 33806},
    {0x10de1ff0, 0x100, 49907},
    {0x10de1ff2, 0x100, 49948},
    {0x10de1ff9, 0x100, 46707},
    {0x10de2082, 0x100, 24184},
    {0x10de20b0, 0x100, 23774},
    {0x10de20b2, 0x100, 23796},
    {0x10de20b3, 0x100, 23862},
    {0x10de20b6, 0x100, 42729},
    {0x10de20b8, 0x100, 23883},
    {0x10de20b9, 0x100, 23936},
    {0x10de20bb, 0x100, 24393},
    {0x10de20bd, 0x100, 23959},
    {0x10de20be, 0x100, 25045},
    {0x10de20bf, 0x100, 25063},
    {0x10de20c0, 0x100, 42144},
    {0x10de20c2, 0x100, 24184},
    {0x10de20f0, 0x100, 23818},
    {0x10de20f2, 0x100, 23840},
    {0x10de20f3, 0x100, 23981},
    {0x10de20fd, 0x100, 24024},
    {0x10de20fe, 0x100, 42067},
    {0x10de2182, 0x100, 33963},
    {0x10de2184, 0x100, 33909},
    {0x10de2186, 0x100, 42690},
    {0x10de2187, 0x100, 33845},
    {0x10de2188, 0x100, 33712},
    {0x10de2189, 0x100, 24201},
    {0x10de2191, 0x100, 33990},
    {0x10de2192, 0x100, 33875},
    {0x10de21c4, 0x100, 33933},
    {0x10de21d1, 0x100, 33990},
    {0x10de2203, 0x100, 39666},
    {0x10de2204, 0x100, 39599},
    {0x10de2205, 0x100, 39495},
    {0x10de2206, 0x100, 39273},
    {0x10de2207, 0x100, 39246},
    {0x10de2208, 0x100, 39468},
    {0x10de220a, 0x100, 39352},
    {0x10de220d, 0x100, 24265},
    {0x10de2216, 0x100, 39381},
    {0x10de222b, 0x100, 39623},
    {0x10de222f, 0x100, 39297},
    {0x10de2230, 0x100, 48504},
    {0x10de2231, 0x100, 48418},
    {0x10de2232, 0x100, 48287},
    {0x10de2233, 0x100, 48459},
    {0x10de2235, 0x100, 23948},
    {0x10de2236, 0x100, 23763},
    {0x10de2237, 0x100, 23896},
    {0x10de2238, 0x100, 23908},
    {0x10de230c, 0x100, 41906},
    {0x10de230e, 0x100, 41906},
    {0x10de2313, 0x100, 41740},
    {0x10de2321, 0x100, 41860},
    {0x10de2324, 0x100, 41973},
    {0x10de2328, 0x100, 41961},
    {0x10de2329, 0x100, 41878},
    {0x10de232c, 0x100, 41889},
    {0x10de2330, 0x100, 41794},
    {0x10de2335, 0x100, 41939},
    {0x10de2336, 0x100, 41711},
    {0x10de2337, 0x100, 41772},
    {0x10de2338, 0x100, 41838},
    {0x10de2339, 0x100, 41816},
    {0x10de233a, 0x100, 41985},
    {0x10de233b, 0x100, 41923},
    {0x10de233d, 0x100, 41723},
    {0x10de2342, 0x100, 24545},
    {0x10de2345, 0x100, 24525},
    {0x10de2348, 0x100, 24572},
    {0x10de237e, 0x100, 41756},
    {0x10de237f, 0x100, 49889},
    {0x10de2414, 0x100, 38967},
    {0x10de2420, 0x100, 39565},
    {0x10de2438, 0x100, 48476},
    {0x10de2460, 0x100, 39527},
    {0x10de2480, 0x100, 49672},
    {0x10de2482, 0x100, 39246},
    {0x10de2484, 0x100, 39070},
    {0x10de2486, 0x100, 38967},
    {0x10de2487, 0x100, 38723},
    {0x10de2488, 0x100, 39168},
    {0x10de2489, 0x100, 39028},
    {0x10de248a, 0x100, 24249},
    {0x10de248c, 0x100, 39246},
    {0x10de248d, 0x100, 39070},
    {0x10de248e, 0x100, 38967},
    {0x10de249c, 0x100, 39420},
    {0x10de249d, 0x100, 39207},
    {0x10de24a0, 0x100, 41645},
    {0x10de24ac, 0x100, 39693},
    {0x10de24ad, 0x100, 38811},
    {0x10de24af, 0x100, 39094},
    {0x10de24b0, 0x100, 48228},
    {0x10de24b1, 0x100, 48269},
    {0x10de24b6, 0x100, 48435},
    {0x10de24b7, 0x100, 48245},
    {0x10de24b8, 0x100, 48167},
    {0x10de24b9, 0x100, 48106},
    {0x10de24ba, 0x100, 48334},
    {0x10de24bb, 0x100, 48139},
    {0x10de24bf, 0x100, 39094},
    {0x10de24c0, 0x100, 42120},
    {0x10de24c7, 0x100, 38783},
    {0x10de24c8, 0x100, 39137},
    {0x10de24c9, 0x100, 38994},
    {0x10de24dc, 0x100, 39420},
    {0x10de24dd, 0x100, 39207},
    {0x10de24e0, 0x100, 41645},
    {0x10de24fa, 0x100, 48304},
    {0x10de2501, 0x100, 38723},
    {0x10de2503, 0x100, 38723},
    {0x10de2504, 0x100, 38889},
    {0x10de2507, 0x100, 41621},
    {0x10de2508, 0x100, 38619},
    {0x10de2509, 0x100, 38747},
    {0x10de2520, 0x100, 38928},
    {0x10de2521, 0x100, 38854},
    {0x10de2523, 0x100, 38681},
    {0x10de252f, 0x100, 38811},
    {0x10de2531, 0x100, 47981},
    {0x10de2544, 0x100, 38723},
    {0x10de2560, 0x100, 38928},
    {0x10de2561, 0x100, 38854},
    {0x10de2563, 0x100, 38681},
    {0x10de2571, 0x100, 47998},
    {0x10de2582, 0x100, 38480},
    {0x10de2583, 0x100, 38346},
    {0x10de2584, 0x100, 38413},
    {0x10de25a0, 0x100, 38647},
    {0x10de25a2, 0x100, 38588},
    {0x10de25a5, 0x100, 38588},
    {0x10de25a6, 0x100, 37433},
    {0x10de25a7, 0x100, 37433},
    {0x10de25a9, 0x100, 37549},
    {0x10de25aa, 0x100, 37454},
    {0x10de25ab, 0x100, 38374},
    {0x10de25ac, 0x100, 38441},
    {0x10de25ad, 0x100, 37549},
    {0x10de25af, 0x100, 38545},
    {0x10de25b0, 0x100, 47874},
    {0x10de25b2, 0x100, 48212},
    {0x10de25b5, 0x100, 48191},
    {0x10de25b6, 0x100, 23920},
    {0x10de25b8, 0x100, 48082},
    {0x10de25b9, 0x100, 47953},
    {0x10de25ba, 0x100, 48020},
    {0x10de25bb, 0x100, 48391},
    {0x10de25bc, 0x100, 47891},
    {0x10de25bd, 0x100, 48391},
    {0x10de25e0, 0x100, 38647},
    {0x10de25e2, 0x100, 38588},
    {0x10de25e5, 0x100, 38588},
    {0x10de25ec, 0x100, 38441},
    {0x10de25ed, 0x100, 37549},
    {0x10de25f9, 0x100, 47923},
    {0x10de25fa, 0x100, 48052},
    {0x10de25fb, 0x100, 48362},
    {0x10de2681, 0x100, 49651},
    {0x10de2682, 0x100, 40228},
    {0x10de2684, 0x100, 40143},
    {0x10de2685, 0x100, 40167},
    {0x10de2687, 0x100, 40050},
    {0x10de2689, 0x100, 40017},
    {0x10de26af, 0x100, 42677},
    {0x10de26b1, 0x100, 47826},
    {0x10de26b2, 0x100, 47678},
    {0x10de26b3, 0x100, 47795},
    {0x10de26b5, 0x100, 42267},
    {0x10de26b7, 0x100, 42235},
    {0x10de26b8, 0x100, 42293},
    {0x10de26b9, 0x100, 42305},
    {0x10de26ba, 0x100, 42235},
    {0x10de26bb, 0x100, 42246},
    {0x10de26f5, 0x100, 42278},
    {0x10de2702, 0x100, 40113},
    {0x10de2703, 0x100, 40113},
    {0x10de2704, 0x100, 40050},
    {0x10de2705, 0x100, 40017},
    {0x10de2709, 0x100, 39897},
    {0x10de2717, 0x100, 40193},
    {0x10de2730, 0x100, 47753},
    {0x10de2757, 0x100, 40193},
    {0x10de2770, 0x100, 47709},
    {0x10de2782, 0x100, 39990},
    {0x10de2783, 0x100, 39960},
    {0x10de2785, 0x100, 24003},
    {0x10de2786, 0x100, 39897},
    {0x10de2788, 0x100, 39838},
    {0x10de27a0, 0x100, 40074},
    {0x10de27b0, 0x100, 47571},
    {0x10de27b1, 0x100, 47606},
    {0x10de27b2, 0x100, 47454},
    {0x10de27b6, 0x100, 42225},
    {0x10de27b7, 0x100, 42214},
    {0x10de27b8, 0x100, 42257},
    {0x10de27ba, 0x100, 47529},
    {0x10de27bb, 0x100, 47412},
    {0x10de27e0, 0x100, 40074},
    {0x10de27fa, 0x100, 47485},
    {0x10de27fb, 0x100, 47368},
    {0x10de2803, 0x100, 39838},
    {0x10de2805, 0x100, 39865},
    {0x10de2808, 0x100, 39775},
    {0x10de2820, 0x100, 39921},
    {0x10de2822, 0x100, 38508},
    {0x10de2838, 0x100, 47326},
    {0x10de2860, 0x100, 39921},
    {0x10de2878, 0x100, 47282},
    {0x10de2882, 0x100, 39775},
    {0x10de28a0, 0x100, 39799},
    {0x10de28a1, 0x100, 39736},
    {0x10de28a3, 0x100, 38508},
    {0x10de28b0, 0x100, 47157},
    {0x10de28b8, 0x100, 47240},
    {0x10de28b9, 0x100, 47115},
    {0x10de28ba, 0x100, 47637},
    {0x10de28bb, 0x100, 47637},
    {0x10de28e0, 0x100, 39799},
    {0x10de28e1, 0x100, 39736},
    {0x10de28e3, 0x100, 38508},
    {0x10de28f8, 0x100, 47196},
    {0x10de2900, 0x100, 49672},
    {0x10de2901, 0x100, 24095},
    {0x10de2909, 0x100, 42003},
    {0x10de290a, 0x100, 24095},
    {0x10de2920, 0x100, 50130},
    {0x10de2940, 0x100, 49697},
    {0x10de2941, 0x100, 42025},
    {0x10de2980, 0x100, 49672},
    {0x10de29bb, 0x100, 24416},
    {0x10de29bc, 0x100, 24083},
    {0x10de29c0, 0x100, 49697},
    {0x10de2b00, 0x100, 42191},
    {0x10de2b85, 0x100, 40625},
    {0x10de2b87, 0x100, 40649},
    {0x10de2b8c, 0x100, 40675},
    {0x10de2bb1, 0x100, 49391},
    {0x10de2bb2, 0x100, 49498},
    {0x10de2bb3, 0x100, 49085},
    {0x10de2bb4, 0x100, 49290},
    {0x10de2bb5, 0x100, 49346},
    {0x10de2bb9, 0x100, 47857},
    {0x10de2bbc, 0x100, 49441},
    {0x10de2bbd, 0x100, 49240},
    {0x10de2c02, 0x100, 40562},
    {0x10de2c05, 0x100, 40501},
    {0x10de2c09, 0x100, 40408},
    {0x10de2c18, 0x100, 40704},
    {0x10de2c19, 0x100, 40586},
    {0x10de2c31, 0x100, 48917},
    {0x10de2c33, 0x100, 48875},
    {0x10de2c34, 0x100, 48750},
    {0x10de2c38, 0x100, 49188},
    {0x10de2c39, 0x100, 48823},
    {0x10de2c3a, 0x100, 48947},
    {0x10de2c58, 0x100, 40704},
    {0x10de2c59, 0x100, 40586},
    {0x10de2c77, 0x100, 49145},
    {0x10de2c79, 0x100, 48780},
    {0x10de2d04, 0x100, 40381},
    {0x10de2d05, 0x100, 40318},
    {0x10de2d18, 0x100, 40432},
    {0x10de2d19, 0x100, 40342},
    {0x10de2d30, 0x100, 48573},
    {0x10de2d39, 0x100, 48646},
    {0x10de2d58, 0x100, 40432},
    {0x10de2d59, 0x100, 40342},
    {0x10de2d79, 0x100, 48603},
    {0x10de2d83, 0x100, 40255},
    {0x10de2d98, 0x100, 40279},
    {0x10de2db8, 0x100, 48521},
    {0x10de2db9, 0x100, 49034},
    {0x10de2dd8, 0x100, 40279},
    {0x10de2df9, 0x100, 48992},
    {0x10de2e02, 0x100, 42165},
    {0x10de2e03, 0x100, 49600},
    {0x10de2e06, 0x100, 49549},
    {0x10de2e12, 0x100, 24449},
    {0x10de2e13, 0x100, 49600},
    {0x10de2e2a, 0x100, 42165},
    {0x10de2f02, 0x100, 40471},
    {0x10de2f04, 0x100, 40408},
    {0x10de2f06, 0x100, 40318},
    {0x10de2f18, 0x100, 40528},
    {0x10de2f38, 0x100, 48698},
    {0x10de2f58, 0x100, 40528},
    {0x10de3000, 0x100, 49672},
    {0x10de3040, 0x100, 49697},
    {0x10de3041, 0x100, 51327},
    {0x10de3080, 0x100, 49672},
    {0x10de30c0, 0x100, 49697},
    {0x10de3180, 0x100, 49672},
    {0x10de3182, 0x100, 24107},
    {0x10de31a1, 0x100, 24474},
    {0x10de31c0, 0x100, 49697},
    {0x10de31c2, 0x100, 24461},
    {0x10de31c3, 0x100, 24492},
    {0x10de3400, 0x100, 50148},
    {0x12341111, 0x100, 51490},
    {0x15ad0405, 0x100, 51533},
    {0x1af41050, 0x100, 51548},
    {0x1b360100, 0x100, 51508},
    {0x80860042, 0x100, 22152},
    {0x80860046, 0x100, 22152},
    {0x80860102, 0x100, 22170},
    {0x80860106, 0x100, 22170},
    {0x8086010a, 0x100, 22170},
    {0x80860112, 0x100, 22216},
    {0x80860116, 0x100, 22216},
    {0x80860122, 0x100, 22216},
    {0x80860126, 0x100, 22216},
    {0x80860152, 0x100, 22193},
    {0x80860155, 0x100, 22152},
    {0x80860156, 0x100, 22193},
    {0x80860157, 0x100, 22152},
    {0x8086015a, 0x100, 22152},
    {0x80860162, 0x100, 22239},
    {0x80860166, 0x100, 22239},
    {0x8086016a, 0x100, 22710},
    {0x80860402, 0x100, 22152},
    {0x80860406, 0x100, 22152},
    {0x8086040a, 0x100, 22152},
    {0x8086040b, 0x100, 22152},
    {0x8086040e, 0x100, 22152},
    {0x80860412, 0x100, 22308},
    {0x80860416, 0x100, 22308},
    {0x8086041a, 0x100, 22734},
    {0x8086041b, 0x100, 22152},
    {0x8086041e, 0x100, 22285},
    {0x80860422, 0x100, 22152},
    {0x80860426, 0x100, 22152},
    {0x8086042a, 0x100, 22152},
    {0x8086042b, 0x100, 22152},
    {0x8086042e, 0x100, 22152},
    {0x80860a02, 0x100, 22152},
    {0x80860a06, 0x100, 22152},
    {0x80860a0a, 0x100, 22152},
    {0x80860a0b, 0x100, 22152},
    {0x80860a0e, 0x100, 22152},
    {0x80860a12, 0x100, 22152},
    {0x80860a16, 0x100, 22285},
    {0x80860a1a, 0x100, 22152},
    {0x80860a1b, 0x100, 22152},
    {0x80860a1e, 0x100, 22262},
    {0x80860a22, 0x100, 22152},
    {0x80860a26, 0x100, 22353},
    {0x80860a2a, 0x100, 22152},
    {0x80860a2b, 0x100, 22152},
    {0x80860a2e, 0x100, 22889},
    {0x80860a84, 0x100, 22152},
    {0x80860c02, 0x100, 22152},
    {0x80860c06, 0x100, 22152},
    {0x80860c0a, 0x100, 22152},
    {0x80860c0b, 0x100, 22152},
    {0x80860c0e, 0x100, 22152},
    {0x80860c12, 0x100, 22152},
    {0x80860c16, 0x100, 22152},
    {0x80860c1a, 0x100, 22152},
    {0x80860c1b, 0x100, 22152},
    {0x80860c1e, 0x100, 22152},
    {0x80860c22, 0x100, 22152},
    {0x80860c26, 0x100, 22152},
    {0x80860c2a, 0x100, 22152},
    {0x80860c2b, 0x100, 22152},
    {0x80860c2e, 0x100, 22152},
    {0x80860d02, 0x100, 22152},
    {0x80860d06, 0x100, 22152},
    {0x80860d0a, 0x100, 22152},
    {0x80860d0b, 0x100, 22152},
    {0x80860d0e, 0x100, 22152},
    {0x80860d12, 0x100, 22308},
    {0x80860d16, 0x100, 22152},
    {0x80860d1a, 0x100, 22152},
    {0x80860d1b, 0x100, 22152},
    {0x80860d1e, 0x100, 22152},
    {0x80860d22, 0x100, 23211},
    {0x80860d26, 0x100, 23297},
    {0x80860d2a, 0x100, 22152},
    {0x80860d2b, 0x100, 22152},
    {0x80860d2e, 0x100, 22152},
    {0x80860f31, 0x100, 22152},
    {0x80860f32, 0x100, 22152},
    {0x80860f33, 0x100, 22152},
    {0x80861602, 0x100, 22152},
    {0x80861606, 0x100, 22152},
    {0x8086160a, 0x100, 22152},
    {0x8086160b, 0x100, 22152},
    {0x8086160d, 0x100, 22152},
    {0x8086160e, 0x100, 22152},
    {0x80861612, 0x100, 22554},
    {0x80861616, 0x100, 22531},
    {0x8086161a, 0x100, 22787},
    {0x8086161b, 0x100, 22152},
    {0x8086161d, 0x100, 22152},
    {0x8086161e, 0x100, 22486},
    {0x80861622, 0x100, 23268},
    {0x80861626, 0x100, 22577},
    {0x8086162a, 0x100, 23356},
    {0x8086162b, 0x100, 22986},
    {0x8086162d, 0x100, 22152},
    {0x8086162e, 0x100, 22152},
    {0x80861902, 0x100, 22398},
    {0x80861906, 0x100, 22398},
    {0x8086190a, 0x100, 22152},
    {0x8086190b, 0x100, 22398},
    {0x8086190e, 0x100, 22152},
    {0x80861912, 0x100, 22464},
    {0x80861913, 0x100, 22152},
    {0x80861915, 0x100, 22152},
    {0x80861916, 0x100, 22442},
    {0x80861917, 0x100, 22152},
    {0x8086191a, 0x100, 22152},
    {0x8086191b, 0x100, 22464},
    {0x8086191d, 0x100, 22764},
    {0x8086191e, 0x100, 22420},
    {0x80861921, 0x100, 22442},
    {0x80861923, 0x100, 22509},
    {0x80861926, 0x100, 22914},
    {0x80861927, 0x100, 22938},
    {0x8086192a, 0x100, 22152},
    {0x8086192b, 0x100, 22962},
    {0x8086192d, 0x100, 23011},
    {0x80861932, 0x100, 23240},
    {0x8086193a, 0x100, 23327},
    {0x8086193b, 0x100, 23240},
    {0x8086193d, 0x100, 23327},
    {0x80861a84, 0x100, 22152},
    {0x80861a85, 0x100, 22152},
    {0x808622b0, 0x100, 22152},
    {0x808622b1, 0x100, 22834},
    {0x808622b2, 0x100, 22152},
    {0x808622b3, 0x100, 22152},
    {0x80862972, 0x100, 21198},
    {0x80862982, 0x100, 21210},
    {0x80862992, 0x100, 21250},
    {0x808629a2, 0x100, 21210},
    {0x80862a02, 0x100, 21221},
    {0x80862a12, 0x100, 21233},
    {0x80862a42, 0x100, 23436},
    {0x80862e02, 0x100, 22856},
    {0x80862e12, 0x100, 23476},
    {0x80862e22, 0x100, 22123},
    {0x80862e32, 0x100, 22113},
    {0x80862e42, 0x100, 22009},
    {0x80862e92, 0x100, 22009},
    {0x80863184, 0x100, 23532},
    {0x80863185, 0x100, 23509},
    {0x80863e90, 0x100, 23555},
    {0x80863e91, 0x100, 23647},
    {0x80863e92, 0x100, 23647},
    {0x80863e93, 0x100, 23555},
    {0x80863e94, 0x100, 23739},
    {0x80863e96, 0x100, 23739},
    {0x80863e98, 0x100, 23647},
    {0x80863e99, 0x100, 23555},
    {0x80863e9a, 0x100, 23739},
    {0x80863e9b, 0x100, 23647},
    {0x80863e9c, 0x100, 23555},
    {0x80863ea0, 0x100, 23624},
    {0x80863ea1, 0x100, 23555},
    {0x80863ea2, 0x100, 23490},
    {0x80863ea3, 0x100, 23490},
    {0x80863ea4, 0x100, 23490},
    {0x80863ea5, 0x100, 23182},
    {0x80863ea6, 0x100, 23107},
    {0x80863ea7, 0x100, 22152},
    {0x80863ea8, 0x100, 23182},
    {0x80863ea9, 0x100, 23624},
    {0x80864541, 0x100, 23490},
    {0x80864551, 0x100, 23490},
    {0x80864555, 0x100, 23490},
    {0x80864557, 0x100, 23490},
    {0x80864570, 0x100, 23490},
    {0x80864571, 0x100, 23490},
    {0x80864626, 0x100, 22137},
    {0x80864628, 0x100, 22137},
    {0x8086462a, 0x100, 22137},
    {0x80864680, 0x100, 23716},
    {0x80864682, 0x100, 23693},
    {0x80864688, 0x100, 23490},
    {0x8086468a, 0x100, 23490},
    {0x8086468b, 0x100, 23490},
    {0x80864690, 0x100, 23716},
    {0x80864692, 0x100, 23693},
    {0x80864693, 0x100, 23670},
    {0x808646a0, 0x100, 22137},
    {0x808646a1, 0x100, 22137},
    {0x808646a2, 0x100, 22137},
    {0x808646a3, 0x100, 22137},
    {0x808646a6, 0x100, 23386},
    {0x808646a8, 0x100, 23386},
    {0x808646aa, 0x100, 23386},
    {0x808646b0, 0x100, 22137},
    {0x808646b1, 0x100, 22137},
    {0x808646b2, 0x100, 22137},
    {0x808646b3, 0x100, 22137},
    {0x808646c0, 0x100, 22137},
    {0x808646c1, 0x100, 22137},
    {0x808646c2, 0x100, 22137},
    {0x808646c3, 0x100, 22137},
    {0x808646d0, 0x100, 22137},
    {0x808646d1, 0x100, 22137},
    {0x808646d2, 0x100, 22137},
    {0x808646d3, 0x100, 22137},
    {0x808646d4, 0x100, 22137},
    {0x80864905, 0x100, 23409},
    {0x80864906, 0x100, 22137},
    {0x80864907, 0x100, 22137},
    {0x80864908, 0x100, 23386},
    {0x80864909, 0x100, 22137},
    {0x80864c8a, 0x100, 22137},
    {0x80864c8b, 0x100, 22137},
    {0x80864c8c, 0x100, 22137},
    {0x80864c90, 0x100, 22137},
    {0x80864c9a, 0x100, 22137},
    {0x80864e51, 0x100, 23490},
    {0x80864e55, 0x100, 23490},
    {0x80864e57, 0x100, 23490},
    {0x80864e61, 0x100, 23490},
    {0x80864e71, 0x100, 23490},
    {0x80865690, 0x100, 21681},
    {0x80865691, 0x100, 21583},
    {0x80865692, 0x100, 21484},
    {0x80865693, 0x100, 21385},
    {0x80865694, 0x100, 21335},
    {0x80865695, 0x100, 22137},
    {0x80865696, 0x100, 21509},
    {0x80865697, 0x100, 21459},
    {0x808656a0, 0x100, 21657},
    {0x808656a1, 0x100, 21608},
    {0x808656a2, 0x100, 21534},
    {0x808656a3, 0x100, 22137},
    {0x808656a4, 0x100, 22137},
    {0x808656a5, 0x100, 21410},
    {0x808656a6, 0x100, 21261},
    {0x808656b0, 0x100, 21803},
    {0x808656b1, 0x100, 21831},
    {0x808656b2, 0x100, 21889},
    {0x808656b3, 0x100, 21862},
    {0x808656ba, 0x100, 21434},
    {0x808656bb, 0x100, 21285},
    {0x808656bc, 0x100, 21360},
    {0x808656bd, 0x100, 21310},
    {0x808656be, 0x100, 21632},
    {0x808656bf, 0x100, 21558},
    {0x808656c0, 0x100, 22050},
    {0x808656c1, 0x100, 22019},
    {0x808656c2, 0x100, 22081},
    {0x80865902, 0x100, 22600},
    {0x80865906, 0x100, 22600},
    {0x80865908, 0x100, 22152},
    {0x8086590a, 0x100, 22152},
    {0x8086590b, 0x100, 22600},
    {0x8086590e, 0x100, 22152},
    {0x80865912, 0x100, 22666},
    {0x80865913, 0x100, 22152},
    {0x80865915, 0x100, 22152},
    {0x80865916, 0x100, 22644},
    {0x80865917, 0x100, 23624},
    {0x8086591a, 0x100, 22811},
    {0x8086591b, 0x100, 22666},
    {0x8086591c, 0x100, 23578},
    {0x8086591d, 0x100, 22811},
    {0x8086591e, 0x100, 22622},
    {0x80865921, 0x100, 22644},
    {0x80865923, 0x100, 22688},
    {0x80865926, 0x100, 23061},
    {0x80865927, 0x100, 23136},
    {0x8086593b, 0x100, 22152},
    {0x80865a84, 0x100, 22376},
    {0x80865a85, 0x100, 22331},
    {0x80866420, 0x100, 22137},
    {0x808664a0, 0x100, 22137},
    {0x808664b0, 0x100, 22137},
    {0x80867d40, 0x100, 22137},
    {0x80867d41, 0x100, 22137},
    {0x80867d45, 0x100, 22137},
    {0x80867d51, 0x100, 22137},
    {0x80867d55, 0x100, 21784},
    {0x80867d60, 0x100, 22137},
    {0x80867d67, 0x100, 22137},
    {0x80867dd1, 0x100, 22137},
    {0x80867dd5, 0x100, 22137},
    {0x808687c0, 0x100, 23601},
    {0x808687ca, 0x100, 23490},
    {0x80868a50, 0x100, 22152},
    {0x80868a51, 0x100, 23036},
    {0x80868a52, 0x100, 23036},
    {0x80868a53, 0x100, 23036},
    {0x80868a54, 0x100, 23036},
    {0x80868a56, 0x100, 23490},
    {0x80868a57, 0x100, 22152},
    {0x80868a58, 0x100, 23490},
    {0x80868a59, 0x100, 22152},
    {0x80868a5a, 0x100, 23036},
    {0x80868a5b, 0x100, 22152},
    {0x80868a5c, 0x100, 23036},
    {0x80868a5d, 0x100, 22152},
    {0x80868a71, 0x100, 22152},
    {0x80869a40, 0x100, 23386},
    {0x80869a49, 0x100, 23386},
    {0x80869a59, 0x100, 22137},
    {0x80869a60, 0x100, 23490},
    {0x80869a68, 0x100, 23490},
    {0x80869a70, 0x100, 23490},
    {0x80869a78, 0x100, 23490},
    {0x80869ac0, 0x100, 23490},
    {0x80869ac9, 0x100, 23490},
    {0x80869ad9, 0x100, 23490},
    {0x80869af8, 0x100, 23490},
    {0x80869b21, 0x100, 23490},
    {0x80869b41, 0x100, 23490},
    {0x80869ba0, 0x100, 23490},
    {0x80869ba2, 0x100, 23490},
    {0x80869ba4, 0x100, 23490},
    {0x80869ba5, 0x100, 23555},
    {0x80869ba8, 0x100, 23555},
    {0x80869baa, 0x100, 23490},
    {0x80869bab, 0x100, 23490},
    {0x80869bac, 0x100, 23490},
    {0x80869bc0, 0x100, 23490},
    {0x80869bc2, 0x100, 23490},
    {0x80869bc4, 0x100, 23490},
    {0x80869bc5, 0x100, 23647},
    {0x80869bc6, 0x100, 23739},
    {0x80869bc8, 0x100, 23647},
    {0x80869bca, 0x100, 23490},
    {0x80869bcb, 0x100, 23490},
    {0x80869bcc, 0x100, 23490},
    {0x80869be6, 0x100, 23739},
    {0x80869bf6, 0x100, 23739},
    {0x8086a720, 0x100, 22137},
    {0x8086a721, 0x100, 22137},
    {0x8086a780, 0x100, 22137},
    {0x8086a781, 0x100, 22137},
    {0x8086a782, 0x100, 22137},
    {0x8086a783, 0x100, 22137},
    {0x8086a788, 0x100, 22137},
    {0x8086a789, 0x100, 22137},
    {0x8086a78a, 0x100, 22137},
    {0x8086a78b, 0x100, 22137},
    {0x8086a7a0, 0x100, 23386},
    {0x8086a7a1, 0x100, 23386},
    {0x8086a7a8, 0x100, 22137},
    {0x8086a7a9, 0x100, 22137},
    {0x8086a7aa, 0x100, 22137},
    {0x8086a7ab, 0x100, 22137},
    {0x8086a7ac, 0x100, 22137},
    {0x8086a7ad, 0x100, 22137},
    {0x8086b080, 0x100, 21721},
    {0x8086b081, 0x100, 21706},
    {0x8086b082, 0x100, 21721},
    {0x8086b083, 0x100, 21706},
    {0x8086b084, 0x100, 21936},
    {0x8086b085, 0x100, 21917},
    {0x8086b086, 0x100, 21936},
    {0x8086b087, 0x100, 21917},
    {0x8086b08f, 0x100, 22137},
    {0x8086b090, 0x100, 22137},
    {0x8086b0a0, 0x100, 22137},
    {0x8086b0b0, 0x100, 22137},
    {0x8086b640, 0x100, 22137},
    {0x8086d740, 0x100, 22137},
    {0x8086d741, 0x100, 22137},
    {0x8086d742, 0x100, 22137},
    {0x8086d743, 0x100, 22137},
    {0x8086d745, 0x100, 22137},
    {0x8086e202, 0x100, 22137},
    {0x8086e209, 0x100, 22137},
    {0x8086e20b, 0x100, 21760},
    {0x8086e20c, 0x100, 21736},
    {0x8086e20d, 0x100, 22137},
    {0x8086e210, 0x100, 22137},
    {0x8086e211, 0x100, 21982},
    {0x8086e212, 0x100, 21955},
    {0x8086e215, 0x100, 22137},
    {0x8086e216, 0x100, 22137},
    {0x8086e220, 0x100, 22137},
    {0x8086e221, 0x100, 22137},
    {0x8086e222, 0x100, 22137},
    {0x8086e223, 0x100, 22137},
    {0x8086fd80, 0x100, 22137},
    {0x8086fd81, 0x100, 22137},
};
#endif
