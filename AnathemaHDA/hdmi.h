/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2006 Stephane E. Potvin <sepotvin@videotron.ca>
 * Copyright (c) 2006 Ariff Abdullah <ariff@FreeBSD.org>
 * Copyright (c) 2008-2012 Alexander Motin <mav@FreeBSD.org>
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

// The codec side of sound over HDMI and DisplayPort: pins, the screen's description (ELD), the way to a pin, and the
// audio infoframe. Which verbs in which order is from FreeBSD's sys/dev/sound/pci/hda/hdaa.c (hdaa_eld_handler,
// hdaa_eld_dump, hdaa_audio_setup_stream; notice above), the order of switching on and off and the power states from
// Intel's public Programmer's Reference Manual for Skylake, volume 12. Rewritten for one stereo stream per screen.
//
// Whether a pin has a screen, and what that screen can do, comes from the graphics chip: its driver fills the ELD and
// says so in the display engine's own registers, and the codec shows it to us. Without that a pin stays "not valid".
#pragma once
#include <IOKit/IOLib.h>

#define ANA_HDMI_PINS	8

struct AnaHDMIScreen {
	char name[17];
	bool dp;
	bool b24;	// takes 24 bits, not only 16
};

struct AnaHDMIPin {
	UInt8 nid;
	UInt8 cons[8];	// converters it can take, none: the one at its own place
	UInt8 ncons;
	UInt8 conv;	// the one it has, 0: none
	bool dp;
	bool amp;
	bool event;	// has reported something
	UInt32 config;
};

class AnaHDMICodec {
public:
	typedef bool (*Verb)(void *to, UInt32 verb, UInt32 *resp);

	bool open(UInt8 address, Verb verb, void *to);	// false: no pin for a screen
	bool wake();					// after its power was gone
	bool there() const { return npins > 0; }
	int look(int pin, AnaHDMIScreen *s);		// 1: a screen that takes sound, 0: none, -1: ask again soon
	bool take(int pin);				// a converter for it
	void leave(int pin) { pins[pin].conv = 0; }
	bool start(int pin, const AnaHDMIScreen *s, UInt16 format, UInt8 tag);
	void stop(int pin);
	void unsolicited(UInt32 response);

	UInt8 address = 0;
	bool alive = false;	// answers; a verb it leaves unanswered ends that until the next wake
	UInt32 vid = 0;
	int npins = 0;
	AnaHDMIPin pins[ANA_HDMI_PINS] = {};

private:
	bool cmd(UInt8 nid, UInt32 id, UInt32 param, UInt32 *resp = nullptr);
	UInt32 param(UInt8 nid, UInt32 which);
	bool powerUp(UInt8 nid);
	bool showAll();
	void listen();
	bool widgets();
	void infoframe(const AnaHDMIPin &p, const AnaHDMIScreen *s);

	Verb verb = nullptr;
	void *to = nullptr;
	UInt8 afg = 0;
	UInt8 convs[ANA_HDMI_PINS] = {};
	UInt32 convPCM[ANA_HDMI_PINS] = {};
	int nconvs = 0;
	UInt8 firstPin = 0;	// also one that leads nowhere
};
