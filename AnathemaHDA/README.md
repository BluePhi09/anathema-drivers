# AnathemaHDA: onboard audio

27 ships no AppleHDA (not in the 25G342, 26B131 or 26C5056a KDKs), so this is our own driver for Intel High
Definition Audio controllers (PCI class 0403). It sits on 27's x86 `IOAudioFamily`.

- Finds the codec, walks from each analog output pin (speaker, line out, headphone) to a DAC using the pin
  defaults the firmware set, and programs all of them with the same stream. No per-codec tables.
- One output engine: 48 kHz, 16-bit stereo, master volume and mute.
- Logs the codec vendor ID and every pin's default configuration, so a real boot tells us what a board has.

Build into the stick: `M27_HDA=1 ./70-stick.sh` (off by default).

Not done: input (microphone), jack detection (headphones don't mute the speakers), other sample rates,
sleep/wake, and HDMI/DisplayPort audio (needs a graphics driver to power the display codec).

QEMU test: `../../r273/hda/` holds a probe that `vm.sh inst` installs into a target, then boot with
`M27_QEMU_EXTRA="-audiodev wav,id=a0,path=$PWD/out.wav -device intel-hda -device hda-duplex,audiodev=a0"`
and listen to `out.wav`.
