// What goes between the firmware's answers and the policies of laptop_policy.h, for AnathemaBattery and AnathemaLid.
// `H` is what the glue needs of the machine: the driver itself, or the pretended laptop of test_glue.cpp.
#pragma once
#include "acpi_power.h"
#include "laptop_policy.h"

// ---- the charge of every battery, for the others: many laptops empty one after the other
struct Charges {
    enum { kSlots = 8, kStale = 120 };          // seconds a battery that stopped answering counts with its last charge
    struct { bool present; int percent; uint64_t at; } slot[kSlots] = {};
    // there, but not read yet: it may be full
    void appears(int i, uint64_t seconds) { if (i < kSlots && !slot[i].present) slot[i] = {true, 100, seconds}; }
    void read(int i, int percent, uint64_t seconds) { if (i < kSlots) slot[i] = {true, percent, seconds}; }
    void gone(int i) { if (i < kSlots) slot[i].present = false; }
    int other(int than, uint64_t seconds) const {
        int most = -1;
        for (int i = 0; i < kSlots; i++)
            if (i != than && slot[i].present && seconds - slot[i].at <= kStale && slot[i].percent > most) most = slot[i].percent;
        return most;
    }
};

// H: bool value(const char *method, uint64_t *); size_t package(const char *method, uint64_t *, size_t);
//    bool adapter(uint64_t *online) (false: none, or no answer); uint64_t seconds();
//    void publish(const BatteryInfo &, const BatteryState &, bool online); void removed(bool online);
//    void bootArg(const char *name, uint32_t *) (left alone if not given); void notice(bool up) (AnathemaBatteryEmpty, which shuts the PC down); void pace(unsigned ms) (0: as usual)
//    void charger(bool in) (to the root domain, which takes the PC to be on the adapter until it hears otherwise)
struct BatteryGlue {
    enum { kMute = 3, kPaceLow = 10000, kPaceEmpty = 2000 };
    EmptyPolicy policy;
    BatteryInfo info = {};
    bool haveInfo = false, newInfo = false, installed = false, up = false;
    bool mayShutDown = true;
    int slot = 0, mute = 0;             // readings missed in a row
    int lastFlow = 0;                   // charging, discharging or neither, and on the adapter, at the last poll
    int chargerIn = -1;                 // as last told

    template <class H> void begin(H &h, int number) {
        uint32_t may = 1;
        h.bootArg("anbat_empty", &may);         // =0 for a gauge that says 0 % for ever: never shut down
        mayShutDown = may != 0;
        slot = number;
    }
    template <class H> void notice(H &h, bool now) {
        now = now && mayShutDown;
        if (now != up) h.notice(up = now);
    }
    template <class H> void charger(H &h, bool in) { if (chargerIn != in) { chargerIn = in; h.charger(in); } }
    // Nothing is known of the battery any more: whoever connects the charger now would not be seen.
    template <class H> void lost(H &h) { policy.unknown(); notice(h, false); h.pace(0); }
    template <class H> void missed(H &h) {
        uint64_t online = 0;
        if (++mute >= kMute || (h.adapter(&online) && online)) lost(h);
    }
    template <class H> bool readInfo(H &h) {
        uint64_t n[24];
        BatteryInfo fresh = {};
        size_t c = h.package("_BIX", n, 24);
        bool ok = c && battery_info(n, c, 1, &fresh);
        if (!ok) { c = h.package("_BIF", n, 24); ok = c && battery_info(n, c, 0, &fresh); }
        if (!ok) return haveInfo;
        // one bad answer does not replace a measured full charge
        if (haveInfo && fresh.guessed && !info.guessed && fresh.design_mah == info.design_mah) return true;
        info = fresh;
        return haveInfo = true;
    }
    template <class H> void poll(H &h, Charges &all) {
        uint64_t status = 0, online = 0, n[4];
        if (h.value("_STA", &status) && !(status & 0x10)) {       // slot empty
            if (installed) {
                bool know = h.adapter(&online);
                h.removed(!know || online);
                charger(h, !know || online);
            }
            installed = haveInfo = false;
            mute = lastFlow = 0;
            all.gone(slot);
            lost(h);
            return;
        }
        all.appears(slot, h.seconds());
        if (!haveInfo || newInfo || (policy.low && !up)) {      // also before it is called empty: the percentage hangs on it
            newInfo = false;
            if (!readInfo(h)) { missed(h); return; }
        }
        bool knowAC = h.adapter(&online);
        BatteryState s;
        size_t c = h.package("_BST", n, 4);
        if (!battery_state(n, c, &info, (int)online, &s)) { missed(h); return; }
        mute = 0;
        if (!knowAC) online = !s.discharging;
        // The firmware measures a new full charge when the battery stops charging, and says so with an event (0x81) that
        // may never arrive: look again after every change.
        int flow = 1 + s.charging + 2 * s.discharging + 4 * (online != 0);
        if (lastFlow && flow != lastFlow) newInfo = true;
        lastFlow = flow;
        h.publish(info, s, online != 0);
        charger(h, online != 0);
        installed = true;
        all.read(slot, (int)s.percent, h.seconds());
        notice(h, policy.step(s.discharging, online != 0, s.critical, (int)s.percent, s.voltage_known ? s.voltage_mv : 0,
                              all.other(slot, h.seconds()), h.seconds()));
        h.pace(up ? kPaceEmpty : s.discharging && s.percent <= 10 ? kPaceLow : 0);
    }
    // Asleep nobody looks, and the charger may come: a notice from before must not shut the PC down when it wakes.
    template <class H> void sleeps(H &h) { lost(h); mute = 0; newInfo = true; }
};

// ---- lid. A closed one turns the screen off at once, everywhere, and the root domain is told of it, which puts the PC to
// sleep if it can: not on a PC without S3, nor with a display driver that refuses it, and those stay dark.
enum RootWord { kRootNotTold, kRootOpen, kRootOpened, kRootClosed };    // kRootOpened: by somebody, just now

// Does a display's EDID prove that it isn't a laptop's own panel? It does with HDMI's block in it, or with a size no laptop has.
// Everything else proves nothing: no EDID, a broken one, no size (projectors), a small screen that may be a portable one.
enum { kLargerThanLaptops = 50 };       // cm across, 19.7 inches
static inline bool edid_external(const uint8_t *e, size_t length) {
    static const uint8_t head[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    auto whole = [](const uint8_t *block) { uint8_t sum = 0; for (int i = 0; i < 128; i++) sum += block[i]; return sum == 0; };
    if (!e || length < 128 || memcmp(e, head, sizeof head) || !whole(e)) return false;
    unsigned w = e[21], h = e[22];      // one of them 0: not a size but a shape
    if (w && h && w * w + h * h >= kLargerThanLaptops * kLargerThanLaptops) return true;
    for (const uint8_t *x = e + 128; x + 128 <= e + length; x += 128) {
        if (x[0] != 2 || x[2] > 127 || !whole(x)) continue;         // CTA-861: data blocks from byte 4 to x[2]
        for (unsigned i = 4, n; i < x[2]; i += n + 1) {
            n = x[i] & 31;
            if (x[i] >> 5 == 3 && n >= 3 && i + n < x[2] && x[i + 1] == 0x03 && x[i + 2] == 0x0c && x[i + 3] == 0x00) return true;
        }
    }
    return false;
}

// Is a screen in use that a closed lid doesn't hide? Only a proven one counts: taken for external, the laptop's own panel would
// stay lit and unlocked under the lid, while an external one that goes dark comes back with a key. The graphics chip proves
// nothing: a panel may hang on either chip of a laptop with two, and an external screen on the panel's.
// builtIn: its driver says so, but AnathemaFB says it of every screen on the panel's chip. A single one of those, or the
// firmware's screen, may be shown on the panel as well.
// unplug: its driver has just seen the monitor in its socket: kReportsUnplugKey on the framebuffer is the time of that look, in
// seconds of uptime. A word that stayed (Yes) would outlive a driver that stopped looking. Without it the screen stays "in use" for
// ever, and a laptop taken off its monitor with the lid closed would run on, unlocked, without any screen.
#define kReportsUnplugKey "AnathemaReportsUnplug"
enum { kLookedWithin = 8 };         // AnathemaFB looks every 2 s
static inline bool monitor_seen(uint64_t looked, uint64_t seconds) { return looked && seconds - looked <= kLookedWithin; }
struct Screen { bool builtIn, firmware, external, unplug; };
static inline bool other_screen(const Screen *s, int count) {
    for (int i = 0; i < count; i++)
        if (s[i].external && s[i].unplug && !s[i].firmware && (count > 1 || !s[i].builtIn)) return true;
    return false;
}

// H: bool lid(uint64_t *open); uint64_t seconds(); unsigned long screenPower() (IODisplayWrangler's state, 0 without one);
//    bool external(); bool batteryEmpty(); void bootArg(const char *name, uint32_t *); void darken(bool dark); void root(RootWord, bool closed)
struct LidGlue {
    LidPolicy policy;
    bool maySleep = true;
    bool awoke = false, seenOpen = false;
    int told = -1;

    template <class H> void begin(H &h) {
        uint32_t may = 1;
        h.bootArg("anlid_sleep", &may);         // =0: the root domain never hears of a closed lid
        maySleep = may != 0;
    }
    template <class H> void poll(H &h) {
        uint64_t open = 1;
        if (!h.lid(&open)) { if (policy.closed != 1) return; open = 0; }       // no answer: a closed one stays closed
        bool closed = open == 0, look = closed;       // little to look up while it is open, 1 s after 1 s
        int before = policy.closed;
        if (awoke) policy.woke(h.seconds());
        LidAction what = policy.step(closed, (look || policy.settling(h.seconds())) && h.screenPower() > 1, look && h.external(), h.seconds());
        if (!closed) seenOpen = true;
        if (what == kLidDark) h.darken(true);       // before the root domain hears of it: falling asleep takes most of a minute
        // Not before it was seen open: a switch that always says closed would put the PC to sleep after every start. And not
        // with an empty battery: it is about to shut down, and asleep it would lose what is not saved.
        bool tell = maySleep && (!closed || (seenOpen && (told == kRootClosed || !h.batteryEmpty())));
        RootWord word = !tell ? kRootNotTold : closed ? kRootClosed : before == 1 ? kRootOpened : kRootOpen;
        int state = closed ? tell ? kRootClosed : kRootNotTold : kRootOpen;
        if (state != told || (awoke && tell)) h.root(word, closed);
        told = state;
        awoke = false;
        if (what == kLidLight) h.darken(false);
    }
    void woke() { awoke = true; }       // the lid may have moved, and the root domain wants to hear of it after every wake
};
