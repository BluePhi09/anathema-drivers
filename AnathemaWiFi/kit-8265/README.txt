WI-FI TEST FOR THE INTEL 8265 (ThinkPad T480s)

You are the first person to run this driver on a real card. Everything so far was a simulated one, so
"it doesn't work" is a useful answer too.

About ten minutes of your time, plus waiting. macOS runs from the USB drive. The kit writes to that USB
drive and to its own folder, not to the laptop's drive. macOS saved nothing in the firmware (BIOS) either
when we compared it before and after in a virtual machine.


BEFORE YOU START

- If Windows on the laptop uses BitLocker, save its recovery key first. Windows can ask for it after a
  change in the BIOS.
- In the BIOS (F1 at start): Secure Boot off.
- Does the drive inside the laptop have a partition in exFAT or FAT32, for example one for data that
  Windows and Linux share? Then please tell us and wait, before the first start from the USB drive.
  macOS opens such partitions by itself and can write to them. Windows' own partitions (NTFS) are only
  read, and the small EFI partition that every laptop has isn't opened.
- Anathema has to be on the USB drive already, and this folder on a drive that macOS can read.
- Apple's Kernel Debug Kit (1.2 GB) belongs in this folder or in the one above it. Any computer can
  download it:
  https://github.com/dortania/KdkSupportPkg/releases/download/26C60/Kernel_Debug_Kit_27.3_build_26C60.dmg
- If you have a USB stick or drive in the laptop that isn't needed for this, take it out.


THE TEST

1. Start the laptop from the USB drive (F12 at start) and log in to macOS.

2. Open Terminal. Type "sudo sh " with a space at the end, drag the file wifi-8265.sh from this folder
   into the window, type " go" and press Return. Your macOS password isn't shown while you type it.
   This takes 2 to 10 minutes. At the end it says READY.

3. Restart, and start from the USB drive again.

4. In Terminal the same way, but with " test" at the end. It asks for the name and the password of your
   Wi-Fi network (WPA2). After about two minutes it says that it wrote wifi-result.txt.

5. If it asks for one more try: the same with " soft", restart from the USB drive, then " test" again.


PLEASE SEND US

- wifi-result.txt (and the second one, if there is one). It has no network name, no password and no
  address in it. You can read it before you send it.
- A photo of the screen if the laptop stops, restarts by itself or shows an error.
- One sentence: did a web page open?


IF SOMETHING GOES WRONG

- The laptop hangs: hold the power button. The new driver is used for one start only, so the next start
  from the USB drive is the usual one.
- Without the USB drive the laptop starts as it always did.
- The Wi-Fi password is given to the driver and isn't saved. It is gone after the next start.


This kit contains firmware by Intel. Its licence is in the folder LICENSES. Please don't pass the kit on.
