// colour.h: the colour tables macOS hands this framebuffer (setGammaTable), on their way to the card (nvos/olut.h). macOS uses them only while it
// draws without Metal: the pipe's pictures have their colours already. Which table counts, and that none leaves the screen black: shared/colour_table.h.
#pragma once
#include "../../../shared/colour_table.h"

class CardColours {
    mk_mutex *lock;
    AnaColourRules<AnaRamp> *rules;
    bool off;                       // macOS has switched the display's power off
    bool shown;                     // the card was told of a table, so it must be told of a plain one too
    bool left;                      // the pictures come through the pipe: they have their colours already
    volatile bool over;
    volatile UInt32 watches;        // a thread waits for a black table's time to be up
    unsigned said, most;            // lines in the log
    int head;

    static uint64_t nowUS() { return mk_now_ns() / 1000; }
    void put(const char *why)       // with the lock
    {
        const AnaRamp &t = rules->next;
        const bool on = t.active && !left;
        if (!on && !shown) return;
        const int rc = nvc_head_colours(head, on ? t.v[0] : nullptr);
        if (rc >= 0) shown = on;
        if (said < most) {
            said++;
            uint32_t is[2] = {};
            if (!rc) nvc_head_table(head, is);
            char took[64];
            if (rc) snprintf(took, sizeof(took), "%s", rc > 0 ? "kept for the next mode set" : "the card did not take it");
            else if (is[0]) snprintf(took, sizeof(took), "request taken, table %08x in place %u", is[1], is[0]);
            else snprintf(took, sizeof(took), "request taken, no table");
            mk_log("colours: screen %d: %s: %s, black %04x %04x %04x, white %04x %04x %04x: %s", head, why, on ? "a table" : "plain", t.v[0][0], t.v[1][0], t.v[2][0],
                   t.v[0][1023], t.v[1][1023], t.v[2][1023], took);
        }
    }
    static void watch(void *p)
    {
        CardColours *c = (CardColours *)p;
        for (bool more = true; more && !c->over;) {
            IOSleep(500);
            mk_mutex_lock(c->lock);
            if (!c->over && c->rules->tooDark(nowUS())) c->put("black for too long, the one before it");
            more = c->rules->lit && c->rules->next.black();
            if (!more || c->over) c->watches = 0;       // with the lock: a black one that comes now starts another watch
            mk_mutex_unlock(c->lock);
        }
        c->fb->release();
    }
    void guard()                    // with the lock
    {
        if (watches || over || !rules->lit || !rules->next.black()) return;
        watches = 1;
        fb->retain();
        if (mk_thread_start(watch, this)) { watches = 0; fb->release(); rules->next = rules->stood; put("no thread to watch a black one, the one before it"); }
    }

public:
    OSObject *fb;
    bool init(OSObject *o, int n)
    {
        fb = o;
        head = n;
        most = mk_boot_arg("nvc_crc", 0) ? 1000 : 40;
        lock = mk_mutex_alloc();
        rules = (AnaColourRules<AnaRamp> *)IOMallocZero(sizeof(*rules));
        if (rules) rules->init();
        return lock && rules;
    }
    bool table(uint32_t channels, uint32_t count, uint32_t width, const void *data)
    {
        if (!lock || !rules || over) return false;
        mk_mutex_lock(lock);
        left = false;
        const bool ok = rules->set(channels, count, width, data, current_task() == kernel_task, nowUS());
        if (ok) { put("macOS"); guard(); }
        else if (said < most) { said++; mk_log("colours: screen %d: a table of %u x %u, %u bits refused", head, channels, count, width); }
        mk_mutex_unlock(lock);
        return ok;
    }
    // WindowServer drew by itself and now shows pictures through the pipe: with a table over them the colours would change twice.
    void leave()
    {
        if (!lock || !rules || over) return;
        mk_mutex_lock(lock);
        left = true;
        put("the desktop is drawn on the card");
        mk_mutex_unlock(lock);
    }
    void power(uintptr_t state)     // 0: off, 1: the display sleeps, 2: on
    {
        if (!lock || !rules || over) return;
        mk_mutex_lock(lock);
        if (state && off) rules->awake();
        off = !state;
        if (state) {
            if (rules->setLit(state >= 2, nowUS())) put("the display is on again");
            guard();
        }
        mk_mutex_unlock(lock);
    }
    void stop()
    {
        over = true;
        if (!lock || !rules) return;
        mk_mutex_lock(lock);        // whoever is at it is through
        if (shown) nvc_head_colours(head, nullptr);
        shown = false;
        mk_mutex_unlock(lock);
    }
    void destroy()
    {
        if (rules) IOFree(rules, sizeof(*rules));
        rules = nullptr;
        mk_mutex_free(lock);
        lock = nullptr;
    }
};
