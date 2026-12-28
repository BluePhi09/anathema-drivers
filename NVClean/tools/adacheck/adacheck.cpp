// adacheck.cpp: see run.sh. NVIDIA's own nv-firmware.h gives the chip families and the files.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "nvtypes.h"
#define NV_FIRMWARE_FOR_NAME(name) name
#include "nv-firmware.h"
extern "C" {
#include "mk.h"
#include "nvos/regs.h"
}
#include "kext/accelstate.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "adacheck: FAILED %s (line %d)\n", #c, __LINE__); fails++; } } while (0)

#define NV_API_CALL

// ---- stand-ins for the kext (family.c is compiled by itself, as C)
static NvU32 boot42;
static uint64_t untested;
extern "C" {
uint64_t mk_boot_arg(const char *name, uint64_t def) { return !strcmp(name, "nvc_untested") ? untested : def; }
void *mk_map_phys(uint64_t, uint64_t, int) { return &boot42; }
void mk_unmap(void *) {}
void mk_log(const char *, ...) {}
void mk_trace(const char *, ...) {}
void mk_trace_error(const char *, ...) {}
void mk_trace_pin(const char *, ...) {}
}

struct nvc_dev { nvc_gpu_desc desc; };
static nvc_dev dev, *nvc_the_dev = &dev;
struct nv_state_t;
static int given;
static int nvc_fw_get(nv_firmware_type_t, nv_firmware_chip_family_t, const void **data, NvU32 *size) { *data = &given; *size = 4; return 1; }
#include "firmware.inc"

static bool gives(int family, nv_firmware_chip_family_t rm)
{
    const void *data = nullptr;
    NvU32 size = 0;
    dev.desc.family = family;
    return nv_get_firmware(nullptr, NV_FIRMWARE_TYPE_GSP, rm, &data, &size) == &given;
}

// one start of the machine: is the card started, and does the desktop get it?
struct Start { bool card, desktop; };
static Start start(AccelRecord &r, bool died)
{
    nvc_gpu_desc d = {};
    d.device = 0x2684; boot42 = 0x192000a1;
    if (!nvc_gpu_family(&d) || accelCardAtStart(r, true, false, died) == kCardLeave) return { false, false };
    return { true, nvc_desktop_by_default(d.family) && accelAtStart(r, true, false) };
}

int main()
{
    // RM asks for the firmware of the chip it sees: only that of the family the card was taken as
    static const struct { int family; nv_firmware_chip_family_t rm; } right[] = {
        { NVC_FAMILY_TURING, NV_FIRMWARE_CHIP_FAMILY_TU10X }, { NVC_FAMILY_TURING, NV_FIRMWARE_CHIP_FAMILY_TU11X },
        { NVC_FAMILY_GA10X_AD10X, NV_FIRMWARE_CHIP_FAMILY_GA10X }, { NVC_FAMILY_AD10X, NV_FIRMWARE_CHIP_FAMILY_AD10X },
        { NVC_FAMILY_GB20X, NV_FIRMWARE_CHIP_FAMILY_GB20X } };
    for (int f = NVC_FAMILY_NONE; f <= NVC_FAMILY_AD10X; f++)
        for (int rm = 0; rm < NV_FIRMWARE_CHIP_FAMILY_END; rm++) {
            bool want = false;
            for (auto &w : right) want |= w.family == f && w.rm == rm;
            CHECK(gives(f, (nv_firmware_chip_family_t)rm) == want);
        }
    // Ada's is in the file that Ampere and Blackwell use, which the installer fetches already
    CHECK(!strcmp(nv_firmware_for_chip_family(NV_FIRMWARE_TYPE_GSP, NV_FIRMWARE_CHIP_FAMILY_AD10X), "gsp_ga10x"));
    CHECK(!strcmp(nv_firmware_for_chip_family(NV_FIRMWARE_TYPE_UCODES, NV_FIRMWARE_CHIP_FAMILY_AD10X), "ucodes_ga10x"));

    AccelRecord r;
    Start s;
    // as it comes: not touched at all, the desktop is the software one
    s = start(r, false); CHECK(!s.card && !s.desktop && r.state == kAccelNew);
    untested = 1;
    // the machine stops while the card draws: the next start's desktop is the software one, then one more try, then software for good
    s = start(r, false); CHECK(s.card && s.desktop);
    s = start(r, false); CHECK(s.card && !s.desktop && r.state == kAccelRest);
    s = start(r, false); CHECK(s.card && s.desktop);
    for (int i = 0; i < 4; i++) { s = start(r, false); CHECK(!s.desktop && r.state == kAccelOff); }
    // the card never finishes starting: the machine stops in it, twice; after that it is not even started
    r = {};
    s = start(r, false); CHECK(s.card);
    s = start(r, true); CHECK(s.card && !s.desktop);
    for (int i = 0; i < 4; i++) { s = start(r, i == 0); CHECK(!s.card && !s.desktop); }
    // the same by the time limit: no hang, the boot screen goes on; the second time ends it
    r = {};
    s = start(r, false); CHECK(s.card); accelFailed(r); accelCardOver(r, true);
    CHECK(accelCardAtStart(r, true, false, false) == kCardShort); accelCardOver(r, true);
    s = start(r, false); CHECK(!s.card && !s.desktop);
    // without the argument again: left alone, whatever was before
    untested = 0; r = {};
    s = start(r, false); CHECK(!s.card);
    if (fails) return 1;
    printf("adacheck: the firmware each family is given, and a card that fails its start: ok\n");
    return 0;
}
