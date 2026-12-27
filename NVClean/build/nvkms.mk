# Builds NVIDIA's modesetting core (src/nvidia-modeset of open-gpu-kernel-modules) as one Mach-O object, the same
# way nvrm.mk builds the resource manager: bitcode, one module, internalized except for NVIDIA's exports, dead-stripped.
# The C++ DisplayPort library is compiled as C++. The 3D shaders headSurface uses are embedded xz-compressed, as
# NVIDIA's Makefile does.
# usage: make -f nvkms.mk NV=<open-gpu-kernel-modules> OUT=<dir> [-j N]
NV  ?= $(error set NV)
OUT ?= $(error set OUT)
CLANG ?= clang
SRC := $(NV)/src/nvidia-modeset
HERE := $(abspath $(dir $(firstword $(MAKEFILE_LIST))))
include $(SRC)/srcs.mk
C := $(NV)/src/common
VER := 620.70.06

TARGET := -target x86_64-apple-macos11 -U__APPLE__ -U__MACH__ -D__unix__ -D__unix -DNV_BSD
CMINC := sdk/nvidia/inc sdk/nvidia/inc/hw shared/inc inc softfloat/nvidia softfloat/source/include \
  softfloat/source/8086-SSE unix/common/utils/interface unix/common/inc modeset displayport/inc \
  displayport/inc/dptestutil inc/displayport unix/nvidia-3d/interface unix/nvidia-push/interface \
  unix/nvidia-3d/include unix/nvidia-push/include unix/xzminidec/interface unix/nvidia-headsurface
KMSINC := os-interface/include kapi/interface ../nvidia/arch/nvalloc/unix/include interface include kapi/include \
  generated src/shaders
CFLAGS := $(TARGET) -include $(C)/sdk/nvidia/inc/cpuopsys.h $(addprefix -I$(C)/,$(CMINC)) $(addprefix -I$(SRC)/,$(KMSINC)) \
  -DNDEBUG -D_LANGUAGE_C -D__NO_CTYPE -DNV_CPU_INTRINSICS_KERNEL -DNVHDMIPKT_RM_CALLS_INTERNAL=0 -DNVHDMIPKT_NVKMS \
  -DSOFTFLOAT_ROUND_ODD -DSOFTFLOAT_FAST_DIV32TO16 -DSOFTFLOAT_FAST_DIV64TO32 -DNVT_USE_NVKMS -DNV_SMG_IN_NVKMS \
  -DNV_PUSH_IN_KERNEL -DNV_XZ_CUSTOM_MEM_HOOKS -DNV_XZ_USE_NVTYPES -DXZ_DEC_SINGLE \
  -Wno-everything -fno-common -fomit-frame-pointer -fno-strict-aliasing -ffreestanding -fno-builtin -fno-stack-protector \
  -mkernel -msoft-float -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mno-3dnow -fno-pic -fno-jump-tables \
  -O2 -g0 -ffile-prefix-map=$(NV)=nv -emit-llvm

SHADERS := turing ampere hopper blackwell gb20x
# the three files that touch the display channels' registers, through src/nvos/card.c; in a folder of their own, as in nvrm.mk
PIO := src/nvkms-dma.c src/nvkms-evo3.c src/nvkms-evo4.c
$(if $(filter-out $(SRCS),$(PIO)),$(error not in NVIDIA's list of sources: $(filter-out $(SRCS),$(PIO))))
BCS := $(patsubst %,$(OUT)/bc/%.bc,$(filter-out $(PIO),$(SRCS)) $(SRCS_CXX)) $(patsubst %,$(OUT)/front/%.bc,$(PIO)) $(OUT)/bc/nvid.c.bc
all: $(OUT)/nv-modeset-kernel.o $(OUT)/shaders.o $(OUT)/kapi_mem.o
# ours, with the core's headers; an object of its own, so the core stays as it was
$(OUT)/kapi_mem.o: $(HERE)/../src/rm/kapi_mem.c
	@mkdir -p $(OUT)
	$(CLANG) $(filter-out -emit-llvm,$(CFLAGS)) -std=gnu11 -c $< -o $@
$(OUT)/bc/%.c.bc: $(SRC)/%.c
	@mkdir -p $(dir $@)
	@cd $(SRC) && $(CLANG) $(CFLAGS) -std=gnu11 -c $< -o $@ 2>$@.err || { cat $@.err; false; }
$(OUT)/front/%.c.bc: $(SRC)/%.c $(HERE)/nvkms.mk $(HERE)/../src/rm/kms_pio.h $(HERE)/../src/rm/card_rm.h
	@mkdir -p $(dir $@)
	@cd $(SRC) && $(CLANG) $(CFLAGS) -include $(HERE)/../src/rm/kms_pio.h -std=gnu11 -c $< -o $@ 2>$@.err || { cat $@.err; false; }
$(OUT)/bc/%.cpp.bc: $(SRC)/%.cpp
	@mkdir -p $(dir $@)
	@cd $(SRC) && $(CLANG)++ $(CFLAGS) -std=gnu++11 -fno-operator-names -fno-rtti -fno-exceptions -fcheck-new -c $< -o $@ 2>$@.err || { cat $@.err; false; }

# NVIDIA's ID string (its GENERATE_NVIDSTRING, without host, user or date).
$(OUT)/nvid.c:
	@mkdir -p $(OUT)
	echo 'const char NV_KMS_ID[] = "nvidia id: NVIDIA UNIX Open Kernel Mode Setting Driver for x86_64  $(VER)  Release Build";' > $@
	echo 'const char *const pNV_KMS_ID = NV_KMS_ID + 11;' >> $@
$(OUT)/bc/nvid.c.bc: $(OUT)/nvid.c
	@mkdir -p $(dir $@)
	$(CLANG) $(TARGET) -O2 -emit-llvm -c $< -o $@

# The shaders, xz-compressed and embedded under the names NVIDIA's ELF objcopy step gives them (shaders.o).
$(OUT)/%_shaders.xz: $(SRC)/src/shaders/g_%_shaders
	@mkdir -p $(OUT)
	xz -ce -C none < $< > $@
$(OUT)/shaders.s: $(patsubst %,$(OUT)/%_shaders.xz,$(SHADERS))
	printf '.section __TEXT,__const\n' > $@
	for s in $(SHADERS); do printf '.globl __binary_%s_shaders_xz_start\n__binary_%s_shaders_xz_start:\n.incbin "%s"\n.globl __binary_%s_shaders_xz_end\n__binary_%s_shaders_xz_end:\n' \
	  $$s $$s $(OUT)/$${s}_shaders.xz $$s $$s >> $@; done
$(OUT)/shaders.o: $(OUT)/shaders.s
	$(CLANG) -target x86_64-apple-macos11 -c $< -o $@

$(OUT)/exports.txt: $(SRC)/exports_link_command.txt
	@mkdir -p $(OUT)
	tr ' ' '\n' < $< | sed -n 's/^--undefined=//p' > $@
$(OUT)/nv-modeset-kernel.o: $(BCS) $(OUT)/exports.txt
	llvm-link -o $(OUT)/kms.bc $(BCS)
	opt -passes='internalize,globaldce,default<O2>' -internalize-public-api-file=$(OUT)/exports.txt $(OUT)/kms.bc -o $(OUT)/kms-opt.bc
	llc -O2 -filetype=obj -relocation-model=static -code-model=kernel $(OUT)/kms-opt.bc -o $@
	@echo "built $@"
