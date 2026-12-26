/* SPDX-License-Identifier: BSD-2-Clause */
/* A USB Bluetooth controller without its firmware, for QEMU: ../model.c behind a device of class e0/01/01.
 *   -device usb-btfw,set="kind=8260;vid=0x8087;pid=0x0029;...",file=PATH,log=PATH   (Qualcomm: and file2=PATH, the settings)
 * `set` is what test/scenarios.py says of a chip, `file` the firmware it must get, byte for byte (without: any). Everything
 * worth knowing goes to `log`: resets, the end of the download, sleep, violations. With cut=on the PC's sleep takes its power, and
 * with it the firmware. Once its firmware runs it knows no command but the
 * few the model has. Qualcomm's leaves the bus and comes back when it is told to; the release number says what it is by then. trace=on logs commands and events. Put into hw/usb beside model.c and model.h (as btfw-model.*), built in with CONFIG_USB. */
#include "qemu/osdep.h"
#include "qemu/cutils.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "system/runstate.h"
#include "hw/usb/usb.h"
#include "hw/core/qdev-properties.h"
#include "desc.h"
#include "qom/object.h"
#pragma GCC diagnostic ignored "-Wmissing-prototypes"
#include "btfw-model.c"

#define TYPE_USB_BTFW "usb-btfw"
OBJECT_DECLARE_SIMPLE_TYPE(BTFW, USB_BTFW)

struct BTFW {
    USBDevice dev;
    USBDesc desc;
    USBDescDevice full, high;
    struct model m;
    char *set, *file, *file2, *log;
    FILE *out;
    char *bytes, *bytes2;
    QEMUTimer *timer, *back;
    bool was_running, said, cut, composite, trace, held;
    Notifier suspend;
    uint64_t accept;
    unsigned commands, pieces, last_reset;
};

static const USBDescStrings strings = { [1] = "Anathema", [2] = "Bluetooth controller (simulated)" };

#define EP(a, t, m, i) { .bEndpointAddress = a, .bmAttributes = t, .wMaxPacketSize = m, .bInterval = i }
#define IFACES(bulk, intr) (USBDescIface[]) { \
    { .bInterfaceNumber = 0, .bNumEndpoints = 3, .bInterfaceClass = 0xe0, .bInterfaceSubClass = 1, .bInterfaceProtocol = 1, \
      .eps = (USBDescEndpoint[]) { EP(0x81, USB_ENDPOINT_XFER_INT, 64, intr), EP(0x02, USB_ENDPOINT_XFER_BULK, bulk, 0), \
                                   EP(0x82, USB_ENDPOINT_XFER_BULK, bulk, 0) } }, \
    { .bInterfaceNumber = 1, .bNumEndpoints = 2, .bInterfaceClass = 0xe0, .bInterfaceSubClass = 1, .bInterfaceProtocol = 1, \
      .eps = (USBDescEndpoint[]) { EP(0x03, USB_ENDPOINT_XFER_ISOC, 0, intr), EP(0x83, USB_ENDPOINT_XFER_ISOC, 0, intr) } } }
static const USBDescConfig config_full = { .bNumInterfaces = 2, .bConfigurationValue = 1, .bmAttributes = USB_CFG_ATT_ONE | USB_CFG_ATT_SELFPOWER | USB_CFG_ATT_WAKEUP,
    .bMaxPower = 50, .nif = 2, .ifs = IFACES(64, 1) };
static const USBDescConfig config_high = { .bNumInterfaces = 2, .bConfigurationValue = 1, .bmAttributes = USB_CFG_ATT_ONE | USB_CFG_ATT_SELFPOWER | USB_CFG_ATT_WAKEUP,
    .bMaxPower = 50, .nif = 2, .ifs = IFACES(512, 4) };

static void G_GNUC_PRINTF(2, 3) say(BTFW *s, const char *fmt, ...)
{
    va_list a;
    if (!s->out) {
        return;
    }
    fprintf(s->out, "%" PRId64 " ", qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL));
    va_start(a, fmt);
    vfprintf(s->out, fmt, a);
    va_end(a);
    fputc('\n', s->out);
    fflush(s->out);
}

/* with trace=on: every command and event, the pieces of a file only counted */
static void bytes(BTFW *s, const char *what, const uint8_t *b, int n)
{
    g_autoptr(GString) t = g_string_new(NULL);
    if (!s->trace) {
        return;
    }
    for (int i = 0; i < MIN(n, 16); i++) {
        g_string_append_printf(t, " %02x", b[i]);
    }
    say(s, "%s, %d bytes, %u pieces so far:%s", what, n, s->pieces, t->str);
}

/* the model has no clock: it lives in ours, and waits for nothing */
static void now(BTFW *s)
{
    s->m.now = 1000 + qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);
}

static void after(BTFW *s)
{
    if (s->m.violation[0] && !s->said) {
        s->said = true;
        say(s, "VIOLATION %s", s->m.violation);
    }
    if (s->m.running != s->was_running) {
        s->was_running = s->m.running;
        say(s, "%s after %u commands and %u pieces, %zu bytes", s->m.running ? "RUNNING" : "in its ROM", s->commands, s->pieces, s->m.got);
    }
    if (s->m.away && !timer_pending(s->back)) {
        timer_mod(s->back, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 20);
    }
    if (s->m.nev || s->m.nin) {
        timer_mod(s->timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 1);
    }
}

static void tick(void *opaque)
{
    BTFW *s = opaque;
    if (s->dev.attached) {
        usb_wakeup(usb_ep_get(&s->dev, USB_TOKEN_IN, 1), 0);
        usb_wakeup(usb_ep_get(&s->dev, USB_TOKEN_IN, 2), 0);
        usb_wakeup(usb_ep_get(&s->dev, USB_TOKEN_OUT, 2), 0);
    }
}

/* Qualcomm: off the bus, and on it again as what it is now */
static void comes_back(void *opaque)
{
    BTFW *s = opaque;
    if (s->dev.attached) {
        say(s, "leaves the bus");
        usb_device_detach(&s->dev);
        timer_mod(s->back, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 300);
        return;
    }
    s->m.away = false;
    s->desc.id.bcdDevice = s->m.running ? 2 : 1;
    say(s, "is back, release %u", s->desc.id.bcdDevice);
    usb_device_attach(&s->dev, &error_abort);
}

static void asleep(Notifier *n, void *opaque)
{
    BTFW *s = container_of(n, BTFW, suspend);
    say(s, "the pc sleeps (%s)%s", s->m.running ? "runs" : "in its ROM", s->cut ? ", no power" : "");
    if (s->cut) {
        model_power_off(&s->m);
        s->desc.id.bcdDevice = 1;
        after(s);
    }
}

static void btfw_reset(USBDevice *dev)
{
    BTFW *s = USB_BTFW(dev);
    model_usb_reset(&s->m);
    if (s->last_reset == s->commands && s->m.resets > 1) {
        return;     /* macOS resets the port hundreds of times in one go here */
    }
    s->last_reset = s->commands;
    say(s, "usb reset %u (%s, %u commands so far)", s->m.resets, s->m.running ? "runs" : "in its ROM", s->commands);
}

static void btfw_control(USBDevice *dev, USBPacket *p, int request, int value, int index, int length, uint8_t *data)
{
    BTFW *s = USB_BTFW(dev);
    if (usb_desc_handle_control(dev, p, request, value, index, length, data) >= 0) {
        return;
    }
    if ((s->m.kind == M_MTK || s->m.kind == M_QCA) && (request >> 8 & 0x60) == 0x40) {
        now(s);
        if (s->trace && (request >> 8 & 0x1f)) {
            say(s, "register request %04x %04x %04x", request, value, index);
        }
        int n = model_setup(&s->m, request >> 8, request, value, index, data, length);
        if (n < 0) {
            p->status = n == M_TIMEOUT ? USB_RET_NAK : USB_RET_STALL;
        } else if (request & 0x8000) {
            p->actual_length = n;       /* the other way QEMU has set it: 0 there means that nothing arrived */
        }
        after(s);
        return;
    }
    if (request != 0x2000 || value || index) {
        say(s, "control %04x %04x %04x refused", request, value, index);
        p->status = USB_RET_STALL;
        return;
    }
    now(s);
    s->commands++;
    bytes(s, "command", data, length);
    uint16_t op = length >= 3 ? lduw_le_p(data) : 0;
    if (s->m.kind == M_MTK && op != 0xfc6f && op != 0x0c03) {
        status(&s->m, op, op != 0x0c03);
    } else if (s->m.kind != M_MTK && s->m.kind != M_QCA && s->m.running && op != 0xfc05 && op != 0x1001 && op != 0x0c03) {
        say(s, "command %04x, answered: unknown", op);
        status(&s->m, op, 1);
    } else if (model_control(&s->m, data, length) < 0) {
        p->status = USB_RET_STALL;
    }
    after(s);
}

static void btfw_data(USBDevice *dev, USBPacket *p)
{
    BTFW *s = USB_BTFW(dev);
    g_autofree uint8_t *b = g_malloc(MAX(p->iov.size, 1));
    int n;
    now(s);
    if (p->pid == USB_TOKEN_OUT && p->ep->nr == 2) {
        if (s->m.kind == M_QCA && s->m.delay && !s->held) {        /* there is no answer that could be late: the piece is */
            s->accept = s->m.now + s->m.delay;
            s->held = true;
        } else {
            s->held = s->held && s->m.now < s->accept;
        }
        if (s->held) {
            p->status = USB_RET_NAK;
            timer_mod(s->timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + s->accept - s->m.now);
            return;
        }
        usb_packet_copy(p, b, p->iov.size);
        s->pieces++;
        n = s->m.running ? 0 : model_bulk_out(&s->m, b, p->iov.size);
        if (n < 0) {
            p->status = n == M_TIMEOUT && s->m.kind == M_QCA ? USB_RET_NAK : USB_RET_STALL;
        }
        after(s);
        return;
    }
    if (p->pid != USB_TOKEN_IN || p->ep->nr > 2) {
        p->status = p->ep->nr == 3 ? USB_RET_SUCCESS : USB_RET_STALL;
        return;
    }
    n = p->ep->nr == 1 ? model_event(&s->m, b, p->iov.size, 0) : model_bulk_in(&s->m, b, p->iov.size, 0);
    if (n > 0) {
        bytes(s, p->ep->nr == 1 ? "event" : "event on bulk", b, n);
    }
    if (n < 0) {
        p->status = n == M_TIMEOUT ? USB_RET_NAK : USB_RET_STALL;
    } else {
        usb_packet_copy(p, b, n);
    }
    after(s);
}

static void btfw_realize(USBDevice *dev, Error **errp)
{
    BTFW *s = USB_BTFW(dev);
    g_auto(GStrv) all = g_strsplit(s->set ?: "", ";", -1);
    model_init(&s->m);
    for (char **kv = all; *kv; kv++) {
        char *v = strchr(*kv, '=');
        if (!**kv) {
            continue;
        }
        if (v) {
            *v++ = 0;
        }
        if (!v || !model_set(&s->m, *kv, v)) {
            error_setg(errp, "usb-btfw: what is '%s'?", *kv);
            return;
        }
    }
    if (s->file) {
        GError *e = NULL;
        if (!g_file_get_contents(s->file, &s->bytes, &s->m.fw_len, &e)) {
            error_setg(errp, "usb-btfw: %s", e->message);
            g_error_free(e);
            return;
        }
        s->m.fw = (const uint8_t *)s->bytes;
    }
    if (s->file2) {
        GError *e = NULL;
        if (!g_file_get_contents(s->file2, &s->bytes2, &s->m.fw2_len, &e)) {
            error_setg(errp, "usb-btfw: %s", e->message);
            g_error_free(e);
            return;
        }
        s->m.fw2 = (const uint8_t *)s->bytes2;
    }
    if (s->log && !(s->out = fopen(s->log, "a"))) {
        error_setg_file_open(errp, errno, s->log);
        return;
    }
    s->was_running = s->m.running;
    s->full = (USBDescDevice) { .bcdUSB = 0x0110, .bDeviceClass = 0xe0, .bDeviceSubClass = 1, .bDeviceProtocol = 1,
                                .bMaxPacketSize0 = 64, .bNumConfigurations = 1, .confs = &config_full };
    if (s->composite) {
        s->full.bDeviceClass = 0xef;
        s->full.bDeviceSubClass = 2;
    }
    s->high = s->full;
    s->high.bcdUSB = 0x0200;
    s->high.confs = &config_high;
    s->desc = (USBDesc) { .id = { .idVendor = s->m.vid, .idProduct = s->m.pid, .bcdDevice = s->m.kind == M_QCA && s->m.running ? 2 : 1, .iManufacturer = 1, .iProduct = 2 },
                          .full = &s->full, .high = &s->high, .str = strings };
    dev->usb_desc = &s->desc;
    usb_desc_init(dev);
    s->timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, tick, s);
    s->back = timer_new_ms(QEMU_CLOCK_VIRTUAL, comes_back, s);
    s->suspend.notify = asleep;
    qemu_register_suspend_notifier(&s->suspend);
    say(s, "here: %04x:%04x %s", s->m.vid, s->m.pid, s->set);
}

static void btfw_unrealize(USBDevice *dev)
{
    BTFW *s = USB_BTFW(dev);
    say(s, "unplugged: %s, %u commands, %u pieces, %zu bytes", s->m.running ? "runs" : "in its ROM", s->commands, s->pieces, s->m.got);
    timer_free(s->timer);
    timer_free(s->back);
    notifier_remove(&s->suspend);
    if (s->out) {
        fclose(s->out);
    }
    g_free(s->bytes);
    g_free(s->bytes2);
}

static const Property props[] = {
    DEFINE_PROP_STRING("set", BTFW, set),
    DEFINE_PROP_STRING("file", BTFW, file),
    DEFINE_PROP_STRING("file2", BTFW, file2),
    DEFINE_PROP_STRING("log", BTFW, log),
    DEFINE_PROP_BOOL("cut", BTFW, cut, false),
    DEFINE_PROP_BOOL("composite", BTFW, composite, false),
    DEFINE_PROP_BOOL("trace", BTFW, trace, false),
};

static void btfw_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    USBDeviceClass *uc = USB_DEVICE_CLASS(klass);
    uc->realize = btfw_realize;
    uc->unrealize = btfw_unrealize;
    uc->handle_attach = usb_desc_attach;
    uc->handle_reset = btfw_reset;
    uc->handle_control = btfw_control;
    uc->handle_data = btfw_data;
    uc->product_desc = "Bluetooth controller without its firmware";
    dc->desc = "Intel, Realtek, MediaTek or Qualcomm Bluetooth controller waiting for its firmware";
    set_bit(DEVICE_CATEGORY_MISC, dc->categories);
    device_class_set_props(dc, props);
}

static const TypeInfo info = { .name = TYPE_USB_BTFW, .parent = TYPE_USB_DEVICE, .instance_size = sizeof(BTFW), .class_init = btfw_class_init };
static void reg(void) { type_register_static(&info); }
type_init(reg)
