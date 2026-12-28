// edp_aux.h against a model of the DCN 3.5 AUX engine (five channels, one with an eDP panel behind it) and of the panel's DPCD.
#include "../edp_aux.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>

struct Chan {
    uint32_t arb = 0, ctl = 0, status = 0, intctl = 0, sw_ctl = 0;
    uint8_t tx[32] = {}, rx[32] = {};
    uint32_t tx_idx = 0, rx_idx = 0, rw = 0;
    bool present = false;
    std::map<uint32_t, uint8_t> dpcd;
    bool dmcu_owns = false;
    int transactions = 0;
};
struct Model {
    Chan ch[AUX_INSTANCES];
    uint32_t base = 0x2000;
    std::vector<uint32_t> log;          // DPCD writes as address<<8|byte
    int bad_sequence = 0;

    static uint32_t rd(void *c, uint32_t dword) { return ((Model *)c)->read(dword); }
    static void wr(void *c, uint32_t dword, uint32_t v) { ((Model *)c)->write(dword, v); }
    static void dl(void *, unsigned) {}
    AuxIo io() { return AuxIo{this, rd, wr, dl, base}; }
    bool locate(uint32_t dword, int *inst, uint32_t *reg) {
        if (dword < base + AUX_REG_CONTROL) return false;
        uint32_t off = dword - base - AUX_REG_CONTROL;
        *inst = (int)(off / AUX_STRIDE); *reg = AUX_REG_CONTROL + off % AUX_STRIDE;
        return *inst < (int)AUX_INSTANCES;
    }
    uint32_t read(uint32_t dword) {
        int i; uint32_t r;
        if (!locate(dword, &i, &r)) { bad_sequence++; return 0; }
        Chan &c = ch[i];
        switch (r) {
        case AUX_REG_ARB_CONTROL: return c.arb;
        case AUX_REG_SW_STATUS: return c.status;
        case AUX_REG_SW_CONTROL: return c.sw_ctl;
        case AUX_REG_SW_DATA: { uint32_t v = (uint32_t)c.rx[c.rx_idx & 31] << AUX_DATA_SHIFT | c.rw; c.rx_idx++; return v; }
        default: return 0;
        }
    }
    void write(uint32_t dword, uint32_t v) {
        int i; uint32_t r;
        if (!locate(dword, &i, &r)) { bad_sequence++; return; }
        Chan &c = ch[i];
        switch (r) {
        case AUX_REG_ARB_CONTROL:
            c.arb = v & (AUX_ARB_USE_REQ | AUX_ARB_DONE_USING);
            if (v & AUX_ARB_USE_REQ) c.arb |= c.dmcu_owns ? 2u << 2 : AUX_ARB_STATUS_SW;
            break;
        case AUX_REG_INTERRUPT_CONTROL: if (v & AUX_INT_SW_DONE_ACK) c.status &= ~AUX_STATUS_DONE; break;
        case AUX_REG_SW_CONTROL:
            c.sw_ctl = v & ~AUX_SW_GO;
            if (v & AUX_SW_GO) go(c);
            break;
        case AUX_REG_SW_DATA:
            if (v & AUX_DATA_NO_AUTOINC) { c.tx_idx = (v >> AUX_DATA_INDEX_SHIFT) & 0x1f; c.rx_idx = c.tx_idx; c.rw = v & 1; }
            if (!(v & AUX_DATA_RW)) c.tx[c.tx_idx++ & 31] = (uint8_t)(v >> AUX_DATA_SHIFT);
            break;
        }
    }
    void go(Chan &c) {
        c.transactions++;
        if (!(c.arb & AUX_ARB_STATUS_SW)) { bad_sequence++; }            // GO without the registers
        if (!c.present) { c.status = AUX_STATUS_DONE | 0x80; return; }  // RX timeout: nobody there
        uint32_t wrb = (c.sw_ctl >> AUX_SW_WR_BYTES_SHIFT) & 0x1f;
        uint32_t action = c.tx[0] & 0xf0, addr = (uint32_t)(c.tx[0] & 0xf) << 16 | c.tx[1] << 8 | c.tx[2], len = c.tx[3] + 1u;
        bool write = action == AUX_ACTION_WRITE;
        if ((!write && action != AUX_ACTION_READ) || wrb != 4 + (write ? len : 0)) { bad_sequence++; c.status = AUX_STATUS_DONE | (1u << 20); return; }
        bool ok = true;
        for (uint32_t k = 0; k < len; k++) if (!c.dpcd.count(addr + k)) ok = false;
        memset(c.rx, 0, sizeof(c.rx));
        if (!ok) { c.rx[0] = 0x10; c.status = AUX_STATUS_DONE | (1u << AUX_STATUS_REPLY_SHIFT); return; }       // NACK
        if (write) for (uint32_t k = 0; k < len; k++) { c.dpcd[addr + k] = c.tx[4 + k]; log.push_back((addr + k) << 8 | c.tx[4 + k]); }
        else for (uint32_t k = 0; k < len; k++) c.rx[1 + k] = c.dpcd[addr + k];
        c.status = AUX_STATUS_DONE | ((write ? 1u : 1u + len) << AUX_STATUS_REPLY_SHIFT);
    }
    void panel(int inst, uint8_t adj_cap, uint8_t control = 0, uint8_t mode = 0) {
        Chan &c = ch[inst];
        c.present = true;
        for (uint32_t a = 0; a < 0x20; a++) c.dpcd[a] = 0;
        c.dpcd[0] = 0x14;
        for (uint32_t a = 0x700; a < 0x730; a++) c.dpcd[a] = 0;
        c.dpcd[0x700] = 3; c.dpcd[0x701] = 0xf0; c.dpcd[0x702] = adj_cap;
        c.dpcd[0x720] = control; c.dpcd[0x721] = mode;
    }
};

int main() {
    // the registers: one channel's block, five of them at the stride dcn_3_5_0_offset.h gives
    assert(aux_reg(1, AUX_REG_CONTROL) == 0x1f6c && aux_reg(2, AUX_REG_CONTROL) == 0x1f88 && aux_reg(4, AUX_REG_CONTROL) == 0x1fc0);

    // the panel is behind channel 2; channels with nothing answer with an RX timeout
    {
        Model m; m.panel(2, 0x06);
        AuxIo io = m.io();
        EdpPanel p;
        assert(edp_find_panel(&io, &p) == AUX_OK && p.inst == 2);
        assert(p.dpcd_rev == 0x14 && p.edp_rev == 3 && p.adj_cap == 0x06 && p.caps.aux_set && p.caps.two_bytes && p.caps.max == 0xffff);
        assert(m.ch[0].transactions >= 1 && m.ch[0].present == false);
        assert(m.bad_sequence == 0);
        // the registers are given back: not in use, done
        assert(!(m.ch[2].arb & AUX_ARB_USE_REQ) && (m.ch[2].arb & AUX_ARB_DONE_USING));
    }
    // first level: mode, MSB, LSB, enable; then only the level; then off
    {
        Model m; m.panel(0, 0x06);
        AuxIo io = m.io();
        EdpPanel p;
        assert(edp_find_panel(&io, &p) == AUX_OK && p.inst == 0);
        int v = edp_set_level(&io, &p, 1024, 1024, 0);
        assert(v == 0xffff);
        assert(m.log.size() == 4);
        assert(m.log[0] == (0x721u << 8 | 0x06) && m.log[1] == (0x722u << 8 | 0xff) && m.log[2] == (0x723u << 8 | 0xff) && m.log[3] == (0x720u << 8 | 0x01));
        assert(m.ch[0].dpcd[0x720] == 1 && m.ch[0].dpcd[0x721] == 0x06);
        m.log.clear();
        v = edp_set_level(&io, &p, 512, 1024, 0);
        assert(v > 0 && v < 0xffff && m.log.size() == 2 && (m.log[0] >> 8) == 0x722 && (m.log[1] >> 8) == 0x723);
        assert(((m.ch[0].dpcd[0x722] << 8) | m.ch[0].dpcd[0x723]) == v);
        // the curve: half the slider is well under half the light
        assert(v < 0x8000);
        m.log.clear();
        assert(edp_set_level(&io, &p, 0, 1024, 0) == 0 && m.log.size() == 1 && m.log[0] == (0x720u << 8 | 0));
        // lit again after off: the whole plan
        m.log.clear();
        assert(edp_set_level(&io, &p, 1024, 1024, 0) == 0xffff && m.log.size() == 4);
        assert(m.bad_sequence == 0);
    }
    // a panel that is already on in DPCD mode (what a boot may leave): only levels
    {
        Model m; m.panel(1, 0x06, 1, 0x06);
        AuxIo io = m.io();
        EdpPanel p;
        assert(edp_find_panel(&io, &p) == AUX_OK && (p.control & 1) && p.mode == 0x06);
        assert(edp_set_level(&io, &p, 1024, 1024, 0) == 0xffff && m.log.size() == 2);
    }
    // one-byte panels, and PWM-pin panels (not handled: refused, nothing written)
    {
        Model m; m.panel(0, 0x02);
        AuxIo io = m.io();
        EdpPanel p;
        assert(edp_find_panel(&io, &p) == AUX_OK && !p.caps.two_bytes && p.caps.max == 0xff);
        assert(edp_set_level(&io, &p, 1024, 1024, 0) == 0xff && m.log.size() == 3);       // mode, level, enable
        Model m2; m2.panel(0, 0x01);
        AuxIo io2 = m2.io();
        EdpPanel q;
        assert(edp_find_panel(&io2, &q) == AUX_OK && !q.caps.aux_set);
        assert(edp_set_level(&io2, &q, 100, 1024, 0) == AUX_ERR_ARG && m2.log.empty());
    }
    // no panel at all; a channel the display firmware (DMCU) holds is left alone
    {
        Model m;
        AuxIo io = m.io();
        EdpPanel p;
        assert(edp_find_panel(&io, &p) != AUX_OK && p.inst == -1);
        Model d; d.panel(0, 0x06); d.ch[0].dmcu_owns = true;
        AuxIo iod = d.io();
        uint8_t b[1];
        assert(aux_dpcd_read(&iod, 0, 0, b, 1) == AUX_ERR_BUSY && d.ch[0].transactions == 0);
        assert(!(d.ch[0].arb & AUX_ARB_USE_REQ));
    }
    // transfers longer than 16 bytes are split; a NACK (an address the sink does not have) is reported
    {
        Model m; m.panel(3, 0x06);
        for (uint32_t a = 0x100; a < 0x140; a++) m.ch[3].dpcd[a] = (uint8_t)(a * 7);
        AuxIo io = m.io();
        uint8_t buf[40];
        assert(aux_dpcd_read(&io, 3, 0x100, buf, 40) == 40);
        for (int i = 0; i < 40; i++) assert(buf[i] == (uint8_t)((0x100 + i) * 7));
        uint8_t w[20];
        for (int i = 0; i < 20; i++) w[i] = (uint8_t)i;
        assert(aux_dpcd_write(&io, 3, 0x110, w, 20) == 20 && m.ch[3].dpcd[0x110 + 19] == 19);
        assert(aux_dpcd_read(&io, 3, 0x900, buf, 1) == AUX_ERR_NACK);
        assert(aux_transfer(&io, 5, 0, 0, buf, 1) == AUX_ERR_ARG && aux_transfer(&io, 0, 0, 0, buf, 17) == AUX_ERR_ARG);
        assert(m.bad_sequence == 0);
    }
    puts("edp_aux: ok");
    return 0;
}