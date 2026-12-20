// radeon_bl.h against the AUX engine and panel model of ../../AnathemaPlatform/test_edp_aux.cpp
#define main edp_aux_main
#include "../../AnathemaPlatform/test_edp_aux.cpp"
#undef main
#include "../radeon_bl.h"

static void quiet(const char *, ...) {}

int main() {
    uint32_t v = 7;
    assert(rbl_parse("probe", &v) == RBL_PROBE && rbl_parse("follow", &v) == RBL_FOLLOW && v == 7);
    assert(rbl_parse("0", &v) == RBL_SET && v == 0);
    assert(rbl_parse("1024", &v) == RBL_SET && v == 1024);
    assert(rbl_parse("1025", &v) == RBL_NONE && rbl_parse("", &v) == RBL_NONE && rbl_parse("12x", &v) == RBL_NONE);
    assert(rbl_parse("999999999999", &v) == RBL_NONE && rbl_parse("-1", &v) == RBL_NONE);

    Model m;
    m.panel(2, EDP_BL_CAP_AUX_SET | EDP_BL_CAP_2_BYTES, EDP_BL_ENABLE, EDP_BL_MODE_DPCD | EDP_BL_AUX_ENABLE);
    for (uint32_t a = 0x320; a < 0x330; a++) m.ch[2].dpcd[a] = 0;
    AuxIo io = m.io();
    EdpPanel p;
    assert(rbl_probe(&io, &p, quiet) == 0 && p.inst == 2 && m.log.empty() && !m.bad_sequence);   // probe writes nothing
    int full = rbl_set(&io, &p, 1024), low = rbl_set(&io, &p, 0);
    assert(full == 0xffff && low > 0 && low < 0x200);                 // position 0 stays lit
    assert((m.ch[2].dpcd[0x722] << 8 | m.ch[2].dpcd[0x723]) == low && (m.ch[2].dpcd[0x720] & EDP_BL_ENABLE));

    Model none;
    AuxIo io2 = none.io();
    assert(rbl_probe(&io2, &p, quiet) < 0 && p.inst < 0 && rbl_set(&io2, &p, 500) == AUX_ERR_ARG && none.log.empty());
    puts("test_radeon_bl ok");
}
