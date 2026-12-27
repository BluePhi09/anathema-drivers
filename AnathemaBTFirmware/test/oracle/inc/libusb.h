/* SPDX-License-Identifier: BSD-2-Clause */
/* the few names of libusb's public interface that FreeBSD's three programs use; fakeusb.c answers for a model */
#pragma once
#include <stdint.h>
#include <sys/types.h>
typedef struct libusb_context libusb_context;
typedef struct libusb_device libusb_device;
typedef struct libusb_device_handle libusb_device_handle;
struct libusb_device_descriptor { uint16_t idVendor, idProduct; uint8_t bDeviceClass, bDeviceSubClass, bDeviceProtocol; uint16_t bcdDevice; };
struct libusb_interface_descriptor { uint8_t bInterfaceNumber, bInterfaceClass, bInterfaceSubClass, bInterfaceProtocol; };
struct libusb_interface { const struct libusb_interface_descriptor *altsetting; int num_altsetting; };
struct libusb_config_descriptor { uint8_t bNumInterfaces; const struct libusb_interface *interface; };
#define LIBUSB_REQUEST_TYPE_CLASS 0x20
#define LIBUSB_REQUEST_TYPE_VENDOR 0x40
#define LIBUSB_ENDPOINT_IN 0x80
#define LIBUSB_ENDPOINT_OUT 0
#define LIBUSB_RECIPIENT_DEVICE 0
#define LIBUSB_ERROR_TIMEOUT (-7)
#define LIBUSB_CLASS_PER_INTERFACE 0
#define LIBUSB_CLASS_WIRELESS 0xe0
int libusb_init(libusb_context **);
void libusb_set_debug(libusb_context *, int);
void libusb_exit(libusb_context *);
ssize_t libusb_get_device_list(libusb_context *, libusb_device ***);
void libusb_free_device_list(libusb_device **, int);
uint8_t libusb_get_bus_number(libusb_device *);
uint8_t libusb_get_device_address(libusb_device *);
int libusb_get_device_descriptor(libusb_device *, struct libusb_device_descriptor *);
int libusb_get_active_config_descriptor(libusb_device *, struct libusb_config_descriptor **);
void libusb_free_config_descriptor(struct libusb_config_descriptor *);
libusb_device *libusb_ref_device(libusb_device *);
void libusb_unref_device(libusb_device *);
int libusb_open(libusb_device *, libusb_device_handle **);
void libusb_close(libusb_device_handle *);
int libusb_kernel_driver_active(libusb_device_handle *, int);
int libusb_reset_device(libusb_device_handle *);
const char *libusb_strerror(int);
const char *libusb_error_name(int);
int libusb_control_transfer(libusb_device_handle *, uint8_t, uint8_t, uint16_t, uint16_t, unsigned char *, uint16_t, unsigned);
int libusb_interrupt_transfer(libusb_device_handle *, unsigned char, unsigned char *, int, int *, unsigned);
int libusb_bulk_transfer(libusb_device_handle *, unsigned char, unsigned char *, int, int *, unsigned);
