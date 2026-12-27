# Builds NVIDIA's resource manager (src/nvidia of open-gpu-kernel-modules) as one Mach-O object for a macOS kext.
# Every source is compiled to LLVM bitcode for x86_64-apple-macos, linked into one module, internalized except for
# the symbols NVIDIA's own exports list keeps, dead-stripped, and compiled to nv-kernel.o.
# usage: make -f nvrm.mk NV=<open-gpu-kernel-modules> OUT=<dir> [-j N]
NV  ?= $(error set NV)
OUT ?= $(error set OUT)
CLANG ?= clang
HERE := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
SRC := $(NV)/src/nvidia
include $(SRC)/srcs.mk
include $(SRC)/src/libraries/libspdm/nvidia/openspdm.mk
C := $(NV)/src/common
MBEDTLS_VERSION ?= 3.6.2

# The RM is freestanding and includes no system headers. It is built as a generic Unix kernel module, not as
# NVIDIA's old Mac OS X code paths: __APPLE__/__MACH__ are removed and __unix__ given, so cpuopsys.h picks NV_UNIX,
# and NV_BSD selects the non-Linux paths (no cgroups, no TDISP) the FreeBSD build of the same RM uses.
TARGET := -target x86_64-apple-macos11 -U__APPLE__ -U__MACH__ -D__unix__ -D__unix -DNV_BSD
RMINC := kernel/inc interface arch/nvalloc/common/inc arch/nvalloc/common/inc/gsp arch/nvalloc/common/inc/deprecated \
  arch/nvalloc/unix/include inc inc/os generated src/mm/uvm/interface inc/libraries src/libraries inc/kernel
CMINC := sdk/nvidia/inc sdk/nvidia/inc/hw shared/inc inc uproc/os/libos-v2.0.0/include uproc/os/common/include \
  inc/swref inc/swref/published nvswitch/kernel/inc nvswitch/interface nvswitch/common/inc inc/displayport \
  nvlink/interface nvlink/inband/interface mbedtls/$(MBEDTLS_VERSION)/include mbedtls/$(MBEDTLS_VERSION)/nvidia
CFLAGS := $(TARGET) -include $(C)/sdk/nvidia/inc/cpuopsys.h $(addprefix -I$(SRC)/,$(RMINC)) $(addprefix -I$(C)/,$(CMINC)) \
  -D"MBEDTLS_USER_CONFIG_FILE=<nvrm_mbedtls_config.h>" \
  -Werror-implicit-function-declaration -Wno-everything -fno-common -ffreestanding -fno-builtin -fno-stack-protector \
  -mkernel -msoft-float -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mno-3dnow -fno-pic -fno-jump-tables \
  -D_LANGUAGE_C -D__NO_CTYPE -DNVRM -DLOCK_VAL_ENABLED=0 -DPORT_ATOMIC_64_BIT_SUPPORTED=1 -DPORT_IS_KERNEL_BUILD=1 \
  -DPORT_IS_CHECKED_BUILD=0 -DPORT_MODULE_atomic=1 -DPORT_MODULE_core=1 -DPORT_MODULE_cpu=1 -DPORT_MODULE_crypto=1 \
  -DPORT_MODULE_debug=1 -DPORT_MODULE_memory=1 -DPORT_MODULE_safe=1 -DPORT_MODULE_string=1 -DPORT_MODULE_sync=1 \
  -DPORT_MODULE_thread=1 -DPORT_MODULE_time=1 -DPORT_MODULE_util=1 -DPORT_MODULE_example=0 -DPORT_MODULE_mmio=0 \
  -DRS_STANDALONE=0 -DRS_STANDALONE_TEST=0 -DRS_COMPATABILITY_MODE=1 -DRS_PROVIDES_API_STATE=0 \
  -DNV_CONTAINERS_NO_TEMPLATES -DINCLUDE_NVLINK_LIB -DINCLUDE_NVSWITCH_LIB -DNV_PRINTF_STRINGS_ALLOWED=1 \
  -DNV_ASSERT_FAILED_USES_STRINGS=1 -DPORT_ASSERT_FAILED_USES_STRINGS=1 \
  -O2 -g0 -ffile-prefix-map=$(NV)=nv -emit-llvm
SPDM := $(addprefix -I$(SRC)/,$(LIBSPDM_INCLUDES)) $(addprefix -D,$(LIBSPDM_DEFINES))

# NVIDIA's files stay as they are. Its register access and its "GPU lost" are compiled under other names: regs_rm.c has functions with the old ones, which call these.
# Two more get a header in front. All four have a folder of their own, so that an older build's objects in OUT are never taken for them.
UNIXSRC := arch/nvalloc/unix/src
CHANNELS := src/kernel/gpu/mem_mgr/channel_utils
COPIES := src/kernel/gpu/mem_mgr/mem_utils
OTHERS := $(UNIXSRC)/os.c $(UNIXSRC)/osinit.c $(CHANNELS).c $(COPIES).c
$(if $(filter-out $(SRCS),$(OTHERS)),$(error not in NVIDIA's list of sources: $(filter-out $(SRCS),$(OTHERS))))
FRONT_$(UNIXSRC)/os := $(foreach f,osDevReadReg008 osDevReadReg016 osDevReadReg032 osDevWriteReg008 osDevWriteReg016 osDevWriteReg032,-D$(f)=nvc_rm_$(f))
FRONT_$(UNIXSRC)/osinit := -DosHandleGpuLost=nvc_rm_osHandleGpuLost
FRONT_$(CHANNELS) := -include $(HERE)/../src/rm/sema_rm.h
FRONT_$(COPIES) := -include $(HERE)/../src/rm/vidcopy_rm.h

BCS := $(patsubst %,$(OUT)/bc/%.bc,$(filter-out $(OTHERS),$(SRCS)) $(SRCS_CXX)) $(patsubst %,$(OUT)/front/%.bc,$(OTHERS)) \
  $(OUT)/bc/nvclean/accel_rm.c.bc $(OUT)/bc/nvclean/regs_rm.c.bc
all: $(OUT)/nv-kernel.o
$(OUT)/bc/nvclean/regs_rm.c.bc: $(HERE)/../src/rm/card_rm.h
$(OUT)/bc/%.c.bc: $(SRC)/%.c
	@mkdir -p $(dir $@)
	@cd $(SRC) && $(CLANG) $(CFLAGS) -std=gnu11 $(if $(filter $*.c,$(LIBSPDM_SOURCES)),$(SPDM)) -c $< -o $@ 2>$@.err || { cat $@.err; false; }
$(OUT)/front/%.c.bc: $(SRC)/%.c $(HERE)/nvrm.mk $(HERE)/../src/rm/card_rm.h $(HERE)/../src/rm/sema_rm.h $(HERE)/../src/rm/vidcopy_rm.h
	@mkdir -p $(dir $@)
	@cd $(SRC) && $(CLANG) $(CFLAGS) $(FRONT_$*) -std=gnu11 -c $< -o $@ 2>$@.err || { cat $@.err; false; }
$(OUT)/bc/%.cpp.bc: $(SRC)/%.cpp
	@mkdir -p $(dir $@)
	@cd $(SRC) && $(CLANG)++ $(CFLAGS) -std=gnu++11 -fno-rtti -fno-exceptions -c $< -o $@ 2>$@.err || { cat $@.err; false; }

# NVClean's own code that has to live inside RM (src/rm): user-privilege RM API calls for the GPU user client
$(OUT)/bc/nvclean/%.c.bc: $(HERE)/../src/rm/%.c
	@mkdir -p $(dir $@)
	@cd $(SRC) && $(CLANG) $(CFLAGS) -std=gnu11 -ffile-prefix-map=$(HERE)/..=nvclean -c $< -o $@ 2>$@.err || { cat $@.err; false; }

# NVIDIA's exports_link_command.txt lists the symbols nv-kernel.o must keep (--undefined=NAME).
$(OUT)/exports.txt: $(SRC)/exports_link_command.txt $(HERE)/nvrm.mk
	@mkdir -p $(OUT)
	sed -n 's/^--undefined=//p' $< > $@
	printf '%s\n' nvc_rm_user_op nvc_rm_chan_state >> $@
$(OUT)/nv-kernel.o: $(BCS) $(OUT)/exports.txt
	llvm-link -o $(OUT)/rm.bc $(BCS)
	opt -passes='internalize,globaldce,default<O2>' -internalize-public-api-file=$(OUT)/exports.txt $(OUT)/rm.bc -o $(OUT)/rm-opt.bc
	llc -O2 -filetype=obj -relocation-model=static -code-model=kernel $(OUT)/rm-opt.bc -o $@
	@echo "built $@"
