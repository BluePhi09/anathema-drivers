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

#include "hdmi.h"
#include "azalia/azalia.h"

#define LOG(fmt, ...) IOLog("AnathemaHDA: " fmt "\n", ##__VA_ARGS__)

// what azalia.h lacks: the verbs and bits for HDMI and DisplayPort (FreeBSD's hda_reg.h has them)
enum : UInt32 {
	kGetDIPSize = 0xf2e, kELDSize = 0x08, kGetELD = 0xf2f, kELDByteValid = 0x80000000,
	kSetChannelCount = 0x72d, kSetDIPIndex = 0x730, kSetDIPData = 0x731, kSetDIPTransmit = 0x732, kSetSlot = 0x734,
	kDIPOff = 0x00, kDIPBestEffort = 0xc0,
	kSenseELDValid = 0x40000000, kPinCapDP = 0x01000000, kPinEncodedType = 0x03,
	kRate48 = 0x40, kBits16 = 0x20000, kBits24 = 0x80000,
	kGetVendor = 0xf81, kSetVendor = 0x781, kAllPins = 0x01	// Intel's vendor widget 08
};
static const UInt8 kTag = 0x20;		// unsolicited responses: this and the pin's place
static const int kInfoframeRoom = 32;

bool AnaHDMICodec::cmd(UInt8 nid, UInt32 id, UInt32 p, UInt32 *resp)
{
	UInt32 r = 0;

	if (!alive)
		return false;
	if (!verb(to, ((UInt32)address << 28) | ((UInt32)nid << 20) | (id << 8) | p, &r)) {
		LOG("HDMI codec %u does not answer verb %03x%02x to %02x: left alone from now on", address, id, p, nid);
		alive = false;
		return false;
	}
	if (resp)
		*resp = r;
	return true;
}

UInt32 AnaHDMICodec::param(UInt8 nid, UInt32 which)
{
	UInt32 r = 0;
	cmd(nid, CORB_GET_PARAMETER, which, &r);
	return r;
}

// widgets of a display codec come out of a reset in D3
bool AnaHDMICodec::powerUp(UInt8 nid)
{
	UInt32 v = 0;

	if (!cmd(nid, CORB_SET_POWER_STATE, CORB_PS_D0))
		return false;
	for (int i = 0; i < 20; i++) {
		if (!cmd(nid, CORB_GET_POWER_STATE, 0, &v))
			return false;
		if (!(v >> 4 & 0xf))
			return true;
		IODelay(500);
	}
	LOG("HDMI codec %u: %02x stays in D%u", address, nid, v >> 4 & 0xf);
	return true;
}

// Skylake shows only the first pin and converter until this is set; a firmware may have done it or not (PRM vol. 12)
bool AnaHDMICodec::showAll()
{
	UInt32 v = 0;

	if (vid == 0x80862809 && powerUp(afg) && cmd(8, kGetVendor, 0, &v) && !(v & kAllPins))
		cmd(8, kSetVendor, (v & 0xff) | kAllPins);
	return alive;
}

// what a reset takes away again
void AnaHDMICodec::listen()
{
	powerUp(afg);
	for (int i = 0; i < npins; i++) {
		powerUp(pins[i].nid);
		cmd(pins[i].nid, CORB_SET_UNSOLICITED_RESPONSE, CORB_UNSOL_ENABLE | (kTag + i));
		pins[i].event = true;
	}
}

bool AnaHDMICodec::widgets()
{
	UInt32 sub = param(afg, COP_SUBORDINATE_NODE_COUNT), groupPCM = param(afg, COP_PCM);
	int first = COP_START_NID(sub), end = first + COP_NSUBNODES(sub);

	npins = nconvs = firstPin = 0;
	for (int n = first; n < end && n < 0x80 && alive; n++) {
		UInt32 w = param(n, COP_AUDIO_WIDGET_CAP);
		if (!(w & COP_AWCAP_DIGITAL))
			continue;
		if (COP_AWCAP_TYPE(w) == COP_AWTYPE_AUDIO_OUTPUT && nconvs < ANA_HDMI_PINS) {
			convPCM[nconvs] = w & COP_AWCAP_FORMATOV ? param(n, COP_PCM) : groupPCM;
			convs[nconvs++] = n;
		}
		if (COP_AWCAP_TYPE(w) != COP_AWTYPE_PIN_COMPLEX || npins >= ANA_HDMI_PINS)
			continue;
		if (!firstPin)
			firstPin = n;
		UInt32 cap = param(n, COP_PINCAP), config = 0;
		if (!(cap & COP_PINCAP_OUTPUT) || !(cap & (COP_PINCAP_HDMI | kPinCapDP)) ||
		    !cmd(n, CORB_GET_CONFIGURATION_DEFAULT, 0, &config) || CORB_CD_PORT(config) == CORB_CD_NONE)
			continue;
		AnaHDMIPin &p = pins[npins];
		p = {};
		p.nid = n;
		p.dp = cap & kPinCapDP;
		p.amp = w & COP_AWCAP_OUTAMP;
		p.config = config;
		if (w & COP_AWCAP_CONNLIST) {
			UInt32 len = param(n, COP_CONNECTION_LIST_LENGTH), v = 0;
			if (!(len & COP_CLL_LONG))
				for (UInt32 i = 0; i < COP_CLL_LENGTH(len) && i < sizeof(p.cons); i++) {
					if (!(i & 3))
						cmd(n, CORB_GET_CONNECTION_LIST_ENTRY, i, &v);
					p.cons[p.ncons++] = v >> 8 * (i & 3) & 0x7f;
				}
		}
		npins++;
	}
	return alive && npins && nconvs;
}

bool AnaHDMICodec::open(UInt8 a, Verb v, void *t)
{
	address = a;
	verb = v;
	to = t;
	alive = true;
	npins = 0;
	vid = param(CORB_NID_ROOT, COP_VENDOR_ID);
	UInt32 sub = param(CORB_NID_ROOT, COP_SUBORDINATE_NODE_COUNT);
	afg = 0;
	for (UInt32 n = COP_START_NID(sub); n < COP_START_NID(sub) + COP_NSUBNODES(sub) && alive && !afg; n++)
		if (COP_FTYPE(param(n, COP_FUNCTION_GROUP_TYPE)) == COP_FTYPE_AUDIO)
			afg = n;
	if (!afg || !showAll() || !widgets()) {
		npins = 0;
		return false;
	}
	LOG("codec %u (%08x) has %d HDMI or DisplayPort pins, %d converters", address, vid, npins, nconvs);
	listen();
	return alive;
}

bool AnaHDMICodec::wake()
{
	UInt32 v = 0;

	alive = true;
	if (!cmd(CORB_NID_ROOT, CORB_GET_PARAMETER, COP_VENDOR_ID, &v) || v != vid || !showAll()) {
		alive = false;
		return false;
	}
	listen();
	return alive;
}

void AnaHDMICodec::unsolicited(UInt32 response)
{
	UInt32 i = RIRB_UNSOL_TAG(response) - kTag;

	if (i < (UInt32)npins)
		pins[i].event = true;
}

// the bytes of an ELD that we use: [0] version in 7:3, [2] length of the rest in words, [4] length of the name in 4:0,
// [5] number of audio descriptors in 7:4 and the kind of connection in 3:2, [20] the name, then 3 bytes per descriptor
int AnaHDMICodec::look(int i, AnaHDMIScreen *s)
{
	AnaHDMIPin &p = pins[i];
	UInt8 eld[256];
	UInt32 v = 0;

	bzero(s, sizeof(*s));
	if (!cmd(p.nid, CORB_GET_PIN_SENSE, 0, &v) || (v & (CORB_PS_PRESENCE | kSenseELDValid)) != (CORB_PS_PRESENCE | kSenseELDValid))
		return 0;
	if (!cmd(p.nid, kGetDIPSize, kELDSize, &v))
		return 0;
	UInt32 len = v & 0xff;
	if (len < 20)
		return -1;
	for (UInt32 k = 0; k < len; k++) {
		if (!cmd(p.nid, kGetELD, k, &v))
			return 0;
		if (!(v & kELDByteValid))	// it is being written
			return -1;
		eld[k] = (UInt8)v;
	}
	UInt32 used = 4 + eld[2] * 4u, nlen = eld[4] & 0x1f, count = eld[5] >> 4, at = 20 + nlen;
	if (!(eld[0] >> 3) || used < 20 || nlen > 16 || at + 3 * count > IOMin(used, len))
		return -1;
	s->dp = (eld[5] >> 2 & 3) == 1;
	bool pcm = !count;	// a screen with nothing but the basic audio every one with sound has
	for (UInt32 k = 0; k < count; k++) {
		const UInt8 *d = eld + at + 3 * k;
		if ((d[0] >> 3 & 0xf) != 1 || !(d[1] & 0x04))	// uncompressed, 48 kHz
			continue;
		pcm = true;
		s->b24 |= !!(d[2] & 0x04);
	}
	UInt32 n = 0;
	for (UInt32 k = 0; k < nlen; k++)
		if (eld[20 + k] >= 0x20 && eld[20 + k] < 0x7f && (n || eld[20 + k] != ' '))
			s->name[n++] = eld[20 + k];
	while (n && s->name[n - 1] == ' ')
		s->name[--n] = 0;
	if (!n)
		strlcpy(s->name, s->dp ? "DisplayPort" : "HDMI", sizeof(s->name));
	return pcm;
}

bool AnaHDMICodec::take(int i)
{
	AnaHDMIPin &p = pins[i];

	p.conv = 0;
	for (int k = 0; k < (p.ncons ? p.ncons : nconvs) && !p.conv; k++) {
		UInt8 c = p.ncons ? p.cons[k] : convs[k];
		if (!p.ncons && k != p.nid - firstPin)	// no list: Intel's, one converter for each pin
			continue;
		int at = -1;
		for (int j = 0; j < nconvs; j++)
			if (convs[j] == c)
				at = j;
		if (at < 0 || !(convPCM[at] & kRate48) || !(convPCM[at] & kBits16))
			continue;
		for (int o = 0; o < npins; o++)
			if (pins[o].conv == c)
				at = -1;
		if (at >= 0)
			p.conv = c;
	}
	return p.conv;
}

// CEA-861's audio infoframe for two channels, or DisplayPort's packet of the same content
void AnaHDMICodec::infoframe(const AnaHDMIPin &p, const AnaHDMIScreen *s)
{
	UInt8 f[8] = { 0x84, 0x01, 0x0a, 0, 2 - 1 };
	int n = 8;

	if (s->dp) {
		f[1] = 0x1b;
		f[2] = 0x44;
		f[3] = 2 - 1;
		f[4] = 0;
		n = 7;
	} else {
		f[3] = (UInt8)-(f[0] + f[1] + f[2] + f[4]);
	}
	cmd(p.nid, kSetDIPIndex, 0);
	cmd(p.nid, kSetDIPTransmit, kDIPOff);
	cmd(p.nid, kSetDIPIndex, 0);
	for (int i = 0; i < kInfoframeRoom; i++)
		cmd(p.nid, kSetDIPData, i < n ? f[i] : 0);
	cmd(p.nid, kSetDIPIndex, 0);
	cmd(p.nid, kSetDIPTransmit, kDIPBestEffort);
}

// everything but the controller's own stream, which runs last
bool AnaHDMICodec::start(int i, const AnaHDMIScreen *s, UInt16 format, UInt8 tag)
{
	const AnaHDMIPin &p = pins[i];
	UInt32 v = 0;

	if (!p.conv || !powerUp(afg) || !powerUp(p.conv) || !powerUp(p.nid))
		return false;
	stop(i);	// it may be playing: nothing below may change under a stream
	for (int k = 0; k < p.ncons && p.ncons > 1; k++)
		if (p.cons[k] == p.conv)
			cmd(p.nid, CORB_SET_CONNECTION_SELECT_CONTROL, k);
	if (p.amp)
		cmd(p.nid, CORB_SET_AMPLIFIER_GAIN_MUTE, CORB_AGM_OUTPUT | CORB_AGM_LEFT | CORB_AGM_RIGHT);
	cmd(p.nid, CORB_GET_PIN_WIDGET_CONTROL, 0, &v);
	cmd(p.nid, CORB_SET_PIN_WIDGET_CONTROL, ((v & 0xff) | CORB_PWC_OUTPUT) & ~kPinEncodedType);
	cmd(p.conv, CORB_SET_CONVERTER_FORMAT, format);
	cmd(p.conv, CORB_SET_CONVERTER_STREAM_CHANNEL, (UInt32)tag << 4);
	cmd(p.conv, kSetChannelCount, 2 - 1);
	for (UInt32 k = 0; k < 8; k++)	// the packet's places: channels 0 and 1, the others empty
		cmd(p.nid, kSetSlot, (k < 2 ? k : 0xf) << 4 | k);
	infoframe(p, s);
	return cmd(p.conv, CORB_SET_DIGITAL_CONTROL_L, CORB_DCC_DIGEN);
}

void AnaHDMICodec::stop(int i)
{
	const AnaHDMIPin &p = pins[i];

	if (!p.conv)
		return;
	cmd(p.conv, CORB_SET_CONVERTER_STREAM_CHANNEL, 0);
	cmd(p.nid, kSetDIPIndex, 0);
	cmd(p.nid, kSetDIPTransmit, kDIPOff);
	cmd(p.conv, CORB_SET_DIGITAL_CONTROL_L, 0);
}
