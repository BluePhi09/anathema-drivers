# AnathemaHDA: onboard audio

27 ships no AppleHDA (not in the 25G342, 26B131 or 26C5056a KDKs), so this is our own driver for Intel High
Definition Audio controllers (PCI class 0403). Intel's 700 series on-package chipset
(8086:51c8 to 51cf) is taken whatever its class is: with its sound processor on it says 0401. That part is shown in host tests
(`test/laptops.sh pch`) and on a QEMU model only, on no real laptop yet. It sits on 27's x86 `IOAudioFamily`.

- `azalia/`: the codec side, from OpenBSD's `azalia(4)` (two-clause BSD, see `THIRD_PARTY.md`): the widgets, which DAC
  goes with which jack, pin set-up (direction, microphone bias, EAPD), amplifiers, quirks, unsolicited events. Kept as
  close to OpenBSD's files as a kext allows, so that its fixes can be taken over.
- `AnathemaHDA.cpp`: the controller (command rings, streams, MSI) and the IOAudio engines, ours.

What macOS gets:

- **Built-in Output**: stereo, and 5.1 where the board has three line-out jacks; 16 and 24 bits at every rate from 44.1
  to 192 kHz that the DACs have; volume in the DAC's own steps, mute. It is called after what plays: "Internal
  Speakers", "Line Out", or "Headphones" while some are plugged in, with the others silent; pulling them out switches
  back. Each has a volume of its own, which starts at -20 dB.
- **Line Out** on a PC with a speaker inside and a line-out jack. Where the jack has a DAC of its own it is an output of
  its own, there while something is plugged in, and always if the jack can't tell; macOS makes it the default when it
  comes and goes back to the speaker when it goes. Where both share one DAC the Built-in
  Output plays through the jack while something is plugged in, else through the speaker. A jack that has said "plugged
  in" since the start may be wrong: until it has once said "empty" the speaker is never silenced for it, it plays what
  the speaker plays until somebody chooses Line Out, and it is not offered as the better output. While it says "empty"
  it plays what the speaker plays.
- **Microphone (rear)**, **Microphone (front)**, **Microphone** (a jack at the side), **Line In**: a device for every
  input jack, in the sizes and rates that the ADCs have, as many at a time as there are ADCs (two on the ALC1220). Input
  volume is the ADC's amplifier; microphone jacks have a fixed boost on top (two of the pin's steps, 20 dB on Realtek's).
- **S/PDIF Output** where the codec has one: PCM only.

Graphics cards' own controllers are left alone (NVIDIA's unless `anahda_gpu=1`, AMD's 1002 always). 1002:4383 is taken: it is the
mainboard's sound of AMD's SB600 to SB950 (boards for AMD FX). Run with QEMU's controller under that number only, on no real board.

Logs the codec, every jack with its DAC or ADC, plugs going in and out, and each stream's format.

Build into the stick: `M27_HDA=1` with `70-stick.sh` or `70-stick-portable.sh` (off by default).

After a sleep the controller, the rings and the codec are set up again, with the volumes as they were.

Sound over HDMI and DisplayPort (`hdmi.cpp`): each screen that takes it is an output of its own with the screen's
name, 2 channels at 48 kHz, and comes and goes with the cable. This side needs a display driver that hands the
screen's description (ELD) to the sound codec and turns sound on in its mode; with only the firmware's picture no
screen is offered. Intel's Skylake codec (8086:2809) so far; graphics cards only with the boot argument
`anahda_gpu=1`. Shown on made-up codecs only, on no real one yet: `test/screens.h` (`test/laptops.sh screens`), and in macOS 27.3 in QEMU
with a model of Intel's display codec, where the output came and went with the cable, had the screen's name and played.

Not done: front panels that need their own jack logic, a second analog codec, surround and compressed formats.

`test/run.sh` runs `azalia/` on the build host against a recorded codec (`/proc/asound/card*/codec#*` of a Linux system)
and prints which DAC, ADC and amplifier it picks for each jack: a quick look at another board's codec.

Test in QEMU with `-audiodev wav,id=a0,path=out.wav -device intel-hda -device hda-duplex,audiodev=a0`, or with Anthem's
QEMU and its model of the Realtek ALC1220 (`-device intel-hda,id=hda,device-id=0x06c8 -device
hda-alc1220,bus=hda.0,audiodev=a0`), which is silent unless the path is really set up.

`test/laptops.sh` runs the driver itself against 71 machine profiles in `test/laptops.txt`, including four desktops.
The tests cover speakers, headphones in and out, volume, mute, microphones and sleep.
The two ASUS ALC1220 cases share the analog wiring. Only `10438724` has S/PDIF. To replay the TUF GAMING X870-PLUS WIFI,
run `test/laptops.sh 1043886d`. These tests check what the driver tells the codec. Hearing the result needs a physical
machine, especially on laptops with additional I2C or SPI amplifiers.

`test/laptops.sh lineout` (`test/lineout.h`) has the rules for a speaker beside a line out, on the codec of a Dell OptiPlex
3040 and on every way its three outputs can reach its two DACs.
