/*
 * registry.c: RM registry defaults, as NVIDIA's Linux layer sets them.
 *
 * NV_DEFINE_REGISTRY_KEY_TABLE makes nv-reg.h define every NVreg_* variable with NVIDIA's default and the nv_parms
 * table RM walks. On Linux these are module parameters; here the boot argument
 *     nvc_reg=Key=Value;Key=Value
 * plays the part of NVreg_RegistryDwords (same syntax, parsed by RM's rm_parse_option_string).
 *
 * SPDX-License-Identifier: MIT
 */
#define NV_DEFINE_REGISTRY_KEY_TABLE
#include "nvos.h"
#include "nv-reg.h"

static char reg_dwords[512];
/* No RM watchdog channel: its USERD is written through BAR1, which goes back to physical mode for the boot screen after
 * nvc_gsponly's checks or a failed display start. nvc_reg can turn it on (RmRcWatchdog=1). */
static char default_dwords[] = "RmRcWatchdog=0";

NV_STATUS NV_API_CALL os_registry_init(void)
{
    nv_parm_t *entry;
    unsigned i;

    mk_log("registry: %s (default)", default_dwords);
    rm_parse_option_string(NULL, default_dwords);
    if (mk_boot_arg_str("nvc_reg", reg_dwords, sizeof(reg_dwords)) && reg_dwords[0]) {
        mk_log("registry: %s", reg_dwords);
        rm_parse_option_string(NULL, reg_dwords);
    }
    if (nvc_pm_on()) {      /* RM saves all of the video memory in use, not only what is its own; os_supports_kernel_suspend_notifiers has no say then */
        NVreg_PreserveVideoMemoryAllocations = NV_REG_PRESERVE_VIDEO_MEMORY_ALLOCATIONS_ENABLED;
        mk_log("registry: PreserveVideoMemoryAllocations=1 (nvc_sleep=2)");
    }
    for (i = 0; (entry = &nv_parms[i])->name != NULL; i++)
        rm_write_registry_dword(NULL, NULL, entry->name, *entry->data);
    return NV_OK;
}
