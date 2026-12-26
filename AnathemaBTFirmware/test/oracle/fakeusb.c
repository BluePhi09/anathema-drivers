/* SPDX-License-Identifier: BSD-2-Clause */
/* FreeBSD's iwmbtfw, rtlbtfw or ath3kfw, unchanged, on our model. SCENARIO="key=value ..." says which chip; one line of result. */
#include "../model.h"
#include "libusb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct model m;
static libusb_device *devs[2] = { (libusb_device *)&m, 0 };

static void done(void)
{
	fprintf(stderr, "RESULT %s %016llx %u resets=%u %s\n", m.running ? "running" : "not-running", (unsigned long long)m.trace, m.traced,
	    m.resets, m.violation[0] ? m.violation : "ok");
}

static void line(const char *s) { fprintf(stderr, "T %s\n", s); }

int libusb_init(libusb_context **c)
{
	char *s = strdup(getenv("SCENARIO")), *save = 0;
	*c = (libusb_context *)&m;
	model_init(&m);
	for (char *w = strtok_r(s, " ", &save); w; w = strtok_r(0, " ", &save)) {
		char *v = strchr(w, '=');
		if (!v)
			continue;
		*v++ = 0;
		if (!strcmp(w, "file2")) {
			FILE *f = fopen(v, "rb");
			static uint8_t b[1 << 16];
			m.fw2_len = f ? fread(b, 1, sizeof b, f) : 0;
			m.fw2 = b;
		} else if (!strcmp(w, "file")) {
			FILE *f = fopen(v, "rb");
			static uint8_t b[4 << 20];
			m.fw_len = f ? fread(b, 1, sizeof b, f) : 0;
			m.fw = b;
		} else if (!model_set(&m, w, v))
			abort();
	}
	if (getenv("TRACE"))
		m.log = line;
	atexit(done);
	return 0;
}
void libusb_set_debug(libusb_context *c, int l) { (void)c; (void)l; }
void libusb_exit(libusb_context *c) { (void)c; }
ssize_t libusb_get_device_list(libusb_context *c, libusb_device ***l) { (void)c; *l = devs; return 1; }
void libusb_free_device_list(libusb_device **l, int u) { (void)l; (void)u; }
uint8_t libusb_get_bus_number(libusb_device *d) { (void)d; return 1; }
uint8_t libusb_get_device_address(libusb_device *d) { (void)d; return 2; }
int libusb_get_device_descriptor(libusb_device *d, struct libusb_device_descriptor *o)
{
	(void)d;
	*o = (struct libusb_device_descriptor){ m.vid, m.pid, 0xe0, 1, 1, m.running ? 2 : 1 };
	return 0;
}
int libusb_get_active_config_descriptor(libusb_device *d, struct libusb_config_descriptor **o)
{
	static const struct libusb_interface_descriptor id = { 0, 0xe0, 1, 1 };
	static const struct libusb_interface i = { &id, 1 };
	static struct libusb_config_descriptor c = { 1, &i };
	(void)d;
	*o = &c;
	return 0;
}
void libusb_free_config_descriptor(struct libusb_config_descriptor *c) { (void)c; }
libusb_device *libusb_ref_device(libusb_device *d) { return d; }
void libusb_unref_device(libusb_device *d) { (void)d; }
int libusb_open(libusb_device *d, libusb_device_handle **h) { *h = (libusb_device_handle *)d; return 0; }
void libusb_close(libusb_device_handle *h) { (void)h; }
int libusb_kernel_driver_active(libusb_device_handle *h, int i) { (void)h; (void)i; return 0; }
int libusb_reset_device(libusb_device_handle *h) { (void)h; model_usb_reset(&m); return 0; }
const char *libusb_strerror(int e) { return e == LIBUSB_ERROR_TIMEOUT ? "timeout" : "error"; }
const char *libusb_error_name(int e) { return libusb_strerror(e); }
static int result(int n, int *t)
{
	if (t)
		*t = n < 0 ? 0 : n;
	return n == M_TIMEOUT ? LIBUSB_ERROR_TIMEOUT : n;
}
int libusb_control_transfer(libusb_device_handle *h, uint8_t rt, uint8_t r, uint16_t v, uint16_t i, unsigned char *d, uint16_t n, unsigned ms)
{
	(void)h; (void)ms;
	if (m.kind == M_QCA)
		return result(model_setup(&m, rt, r, v, i, d, n), 0);
	if (rt != 0x20 || r || v || i)
		abort();
	return result(model_control(&m, d, n), 0);
}
int libusb_interrupt_transfer(libusb_device_handle *h, unsigned char e, unsigned char *d, int n, int *t, unsigned ms)
{
	(void)h;
	if (e != 0x81)
		abort();
	int r = result(model_event(&m, d, (uint32_t)n, ms), t);
	return r < 0 ? r : 0;
}
int libusb_bulk_transfer(libusb_device_handle *h, unsigned char e, unsigned char *d, int n, int *t, unsigned ms)
{
	(void)h;
	int r = result(e == 0x02 ? model_bulk_out(&m, d, (uint32_t)n) : e == 0x82 ? model_bulk_in(&m, d, (uint32_t)n, ms) : (abort(), 0), t);
	return r < 0 ? r : 0;
}
