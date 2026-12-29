# Builds src/nvos (the OS layer under NVIDIA's resource manager and modesetting core) and NVIDIA's XZ decoder for
# the firmware, with NVIDIA's headers, as plain Mach-O objects.
# usage: make -f nvos.mk NV=<open-gpu-kernel-modules> OUT=<dir> [-j N]
NV  ?= $(error set NV)
OUT ?= $(error set OUT)
CLANG ?= clang
HERE := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
SRC := $(HERE)/../src/nvos
R := $(NV)/src/nvidia
K := $(NV)/src/nvidia-modeset
C := $(NV)/src/common

TARGET := -target x86_64-apple-macos11 -U__APPLE__ -U__MACH__ -D__unix__ -D__unix -DNV_BSD
INC := -I$(SRC) -I$(SRC)/xz -I$(R)/arch/nvalloc/unix/include -I$(R)/arch/nvalloc/common/inc -I$(R)/interface \
  -I$(R)/inc/kernel -I$(R)/inc -I$(R)/inc/libraries -I$(R)/src/libraries -I$(R)/inc/os -I$(R)/generated \
  -I$(R)/kernel/inc -I$(R)/arch/nvalloc/common/inc/gsp -I$(R)/arch/nvalloc/common/inc/deprecated -I$(C)/sdk/nvidia/inc -I$(C)/sdk/nvidia/inc/hw -I$(C)/inc -I$(C)/shared/inc \
  -I$(K)/os-interface/include -I$(K)/kapi/interface -I$(K)/interface -I$(C)/unix/common/inc \
  -I$(C)/unix/xzminidec/interface -I$(C)/unix/xzminidec/src -I$(C)/modeset
CFLAGS := $(TARGET) -include $(C)/sdk/nvidia/inc/cpuopsys.h $(INC) -std=gnu11 -O2 -g0 \
  -ffreestanding -fno-builtin -fno-common -fno-stack-protector -mkernel -msoft-float -mno-red-zone -mno-mmx -mno-sse \
  -mno-sse2 -fno-pic -fno-jump-tables -D_LANGUAGE_C -D__NO_CTYPE -DNVRM -DLOCK_VAL_ENABLED=0 -DPORT_ATOMIC_64_BIT_SUPPORTED=1 \
  -DPORT_IS_KERNEL_BUILD=1 -DPORT_IS_CHECKED_BUILD=0 -DPORT_MODULE_atomic=1 -DPORT_MODULE_core=1 -DPORT_MODULE_cpu=1 \
  -DPORT_MODULE_crypto=1 -DPORT_MODULE_debug=1 -DPORT_MODULE_memory=1 -DPORT_MODULE_safe=1 -DPORT_MODULE_string=1 \
  -DPORT_MODULE_sync=1 -DPORT_MODULE_thread=1 -DPORT_MODULE_time=1 -DPORT_MODULE_util=1 -DPORT_MODULE_example=0 \
  -DPORT_MODULE_mmio=0 -DRS_STANDALONE=0 -DRS_STANDALONE_TEST=0 -DRS_COMPATABILITY_MODE=1 -DRS_PROVIDES_API_STATE=0 \
  -DNV_CONTAINERS_NO_TEMPLATES -DNV_XZ_CUSTOM_MEM_HOOKS -DXZ_DEC_SINGLE \
  -Wall -Wno-unused-parameter -Wno-unused-function -Wno-missing-braces -Werror=implicit-function-declaration \
  -Werror=incompatible-pointer-types -Werror=int-conversion -Wframe-larger-than=1536 -Werror=frame-larger-than= -ffile-prefix-map=$(NV)=nv -ffile-prefix-map=$(HERE)/..=nvclean
# a monitor that is not there, for a card without one (src/nvos/testmon.h): never in what is shipped
ifeq ($(NVC_TEST_MONITOR),1)
CFLAGS += -DNVC_TEST_MONITOR
endif

# accel.c on this machine over a model of RM's mapping rules: the same headers and defines, without the kernel's flags
HOSTFLAGS := $(filter-out -target x86_64-apple-macos11 -mkernel -msoft-float -mno-% -fno-pic -O2,$(CFLAGS)) -U__linux__ -O1 \
  -Wno-incompatible-pointer-types    # uint64_t is long here, long long there
$(OUT)/accelcheck: $(HERE)/../tools/accelcheck.c $(HERE)/../tools/rmmodel.h $(HERE)/../tools/gpumodel.h $(HERE)/../tools/agpu-shader.h $(SRC)/accel.c $(SRC)/family.c $(SRC)/../rm/chanstate.h $(SRC)/nvos.h $(SRC)/regs.h $(SRC)/../mk.h $(SRC)/../accel.h
	@mkdir -p $(OUT)
	@$(CLANG) $(HOSTFLAGS) $< -o $@

# kms.c with monitors that come and go at bad moments
$(OUT)/plugsim: $(HERE)/../tools/plugsim.c $(HERE)/../tools/plugsim-mk.h $(SRC)/kms.c $(SRC)/plug.h $(SRC)/olut.h $(SRC)/mocklut.h $(SRC)/nvos.h $(SRC)/../mk.h $(SRC)/../modes.h
	@mkdir -p $(OUT)
	@$(CLANG) $(HOSTFLAGS) -UNVC_TEST_MONITOR -g -fsanitize=address $< -o $@ -lpthread

# another monitor than the one before, over the same made-up core
$(OUT)/swapsim: $(HERE)/../tools/swapsim.c $(HERE)/../tools/plugsim.c $(HERE)/../tools/plugsim-mk.h $(SRC)/kms.c $(SRC)/plug.h $(SRC)/olut.h $(SRC)/mocklut.h $(SRC)/nvos.h $(SRC)/../mk.h $(SRC)/../modes.h
	@mkdir -p $(OUT)
	@$(CLANG) $(HOSTFLAGS) -UNVC_TEST_MONITOR -g -fsanitize=address $< -o $@ -lpthread

# several monitors on one card, over the same made-up core
$(OUT)/headsim: $(HERE)/../tools/headsim.c $(HERE)/../tools/plugsim.c $(HERE)/../tools/plugsim-mk.h $(SRC)/kms.c $(SRC)/plug.h $(SRC)/heads.h $(SRC)/olut.h $(SRC)/mocklut.h $(SRC)/nvos.h $(SRC)/../mk.h $(SRC)/../modes.h
	@mkdir -p $(OUT)
	@$(CLANG) $(HOSTFLAGS) -UNVC_TEST_MONITOR -g -fsanitize=address $< -o $@ -lpthread

# the driver's own GPU test over the same model
$(OUT)/gputestcheck: $(HERE)/../tools/gputestcheck.c $(HERE)/../tools/rmmodel.h $(HERE)/../tools/gpumodel.h $(SRC)/gputest.c $(SRC)/accel.c $(SRC)/family.c $(SRC)/../mk.h $(SRC)/../accel.h $(HERE)/../tools/agpu-shader.h
	@mkdir -p $(OUT)
	@$(CLANG) $(HOSTFLAGS) -g $< -o $@ -lpthread

# the same model for the test of the whole user client (tools/clientcheck/run.sh)
$(OUT)/rm.o: $(HERE)/../tools/clientcheck/rm.c $(HERE)/../tools/rmmodel.h $(HERE)/../tools/gpumodel.h $(HERE)/../tools/agpu-shader.h $(SRC)/accel.c $(SRC)/family.c $(SRC)/../rm/chanstate.h $(SRC)/nvos.h $(SRC)/regs.h $(SRC)/../mk.h $(SRC)/../accel.h
	@mkdir -p $(OUT)
	@$(CLANG) $(HOSTFLAGS) -O2 -g -c $< -o $@

OURS := os nv registry firmware gpu kms stubs check family mock accel gputest perf card pm
XZ := xz_crc32 xz_dec_stream xz_dec_lzma2
OBJS := $(patsubst %,$(OUT)/%.o,$(OURS)) $(patsubst %,$(OUT)/xz_%.o,$(XZ))
all: $(OBJS)
.DEFAULT_GOAL := all
$(OUT)/card.o: $(SRC)/doubt.h
$(OUT)/pm.o: $(SRC)/pmseq.h $(SRC)/tmpfile.h
$(OUT)/kms.o $(OUT)/plugsim $(OUT)/headsim: $(SRC)/restkms.h $(SRC)/tmpfile.h
$(OBJS): $(SRC)/cardgate.h
$(OUT)/%.o: $(SRC)/%.c $(SRC)/nvos.h $(SRC)/regs.h $(SRC)/../mk.h $(SRC)/../accel.h $(SRC)/../uapi/AnathemaGPU.h $(HERE)/../tools/agpu-shader.h
	@mkdir -p $(OUT)
	@echo CC $(notdir $<); $(CLANG) $(CFLAGS) -c $< -o $@
$(OUT)/xz_%.o: $(C)/unix/xzminidec/src/%.c
	@mkdir -p $(OUT)
	@echo CC $(notdir $<); $(CLANG) $(CFLAGS) -Wno-everything -c $< -o $@
