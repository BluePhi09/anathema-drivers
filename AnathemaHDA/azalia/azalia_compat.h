// What OpenBSD's azalia(4) codec code takes from its kernel and from audio(4), for a macOS kext. Ours, not OpenBSD's:
// the names and values are audio(4)'s interface, with only the members azalia uses.
#pragma once
#include <sys/types.h>
#include <sys/cdefs.h>
#include <sys/errno.h>
#include <string.h>
#include <stdbool.h>
#include <IOKit/IOLib.h>

#ifndef __packed
#define __packed __attribute__((packed))
#endif

#ifdef __cplusplus
extern "C" {
#endif
struct azalia_t;		// the controller: our AnathemaHDADevice

void *az_alloc(size_t size);	// zeroed; never NULL for 0 bytes
void az_free(void *p);
#ifdef __cplusplus
}
#endif

#ifndef __cplusplus
#define mallocarray(n, size, type, flags)	az_alloc((size_t)(n) * (size))
#define free(p, type, size)			az_free(p)
#define printf(fmt, ...)			IOLog(fmt, ##__VA_ARGS__)
#define DELAY(us)				IODelay(us)
#define nitems(a)				(sizeof(a) / sizeof((a)[0]))
#endif

// pcireg.h, pcidevs.h: a codec's subsystem ID as azalia has it, product in the high half and vendor in the low one
#define PCI_VENDOR(id)		((id) & 0xffff)
#define PCI_VENDOR_DELL		0x1028
#define PCI_VENDOR_HP		0x103c

// audio(4)
#define AUMODE_PLAY	0x01
#define AUMODE_RECORD	0x02
#define AUDIO_MIN_GAIN	0
#define AUDIO_MAX_GAIN	255
#define AUDIO_ENCODING_SLINEAR_LE	6
#define AUDIO_ENCODING_ULINEAR_LE	8

#define MAX_AUDIO_DEV_LEN	16
#define AUDIO_MIXER_CLASS	0
#define AUDIO_MIXER_ENUM	1
#define AUDIO_MIXER_SET		2
#define AUDIO_MIXER_VALUE	3
#define AUDIO_MIXER_LAST	(-1)

typedef struct { char name[MAX_AUDIO_DEV_LEN]; int msg_id; } audio_mixer_name_t;

typedef struct mixer_devinfo {
	int index;
	audio_mixer_name_t label;
	int type, mixer_class, next, prev;
	union {
		struct { int num_mem; struct { audio_mixer_name_t label; int ord; } member[32]; } e;
		struct { int num_mem; struct { audio_mixer_name_t label; int mask; } member[32]; } s;
		struct { audio_mixer_name_t units; int num_channels, delta; } v;
	} un;
} mixer_devinfo_t;

typedef struct { int num_channels; u_char level[8]; } mixer_level_t;

typedef struct mixer_ctrl {
	int dev, type;
	union { int ord; int mask; mixer_level_t value; } un;
} mixer_ctrl_t;

struct audio_format {
	int32_t mode;
	u_int encoding, precision, channels, frequency_type;
	u_int frequency[16];
};

#define AudioNspeaker		"spkr"
#define AudioNheadphone		"hp"
#define AudioNoutput		"output"
#define AudioNinput		"input"
#define AudioNmaster		"master"
#define AudioNvolume		"volume"
#define AudioNmicrophone	"mic"
#define AudioNline		"line"
#define AudioNcd		"cd"
#define AudioNaux		"aux"
#define AudioNmute		"mute"
#define AudioNmode		"mode"
#define AudioNoff		"off"
#define AudioNon		"on"
#define AudioCinputs		"inputs"
#define AudioCoutputs		"outputs"
#define AudioCrecord		"record"
