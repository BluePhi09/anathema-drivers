# Back at the login screen after swapping the USB keyboard and mouse

**Cause: not NVClean. The code that Anathema's translator (`tools/m27/aot`) puts into every translated library leaves pointers to itself behind when
macOS unloads that library.** Unplugging a mouse can make WindowServer unload the mouse plug-in, `IOHIDPointerScrollFilter`. A little later one of its worker
threads ends, jumps to where the plug-in was, and WindowServer dies. The fix is in the translator (pull request #436, not merged yet) and needs the
translated files made again (below).

Everything here is from QEMU, on macOS 27.3 (26C5056a) with no NVIDIA card. The crash on the GTX 1650 looks the same from outside; its report
has not been seen. **No other build of macOS was tested:** there was no image of 26C62 (beta 1) at hand.

## What happens, in order

1. The keyboard or mouse leaves. macOS drops its event service, and with it the last user of a plug-in from `/System/Library/HIDPlugins`. WindowServer may then unload that plug-in (next section).
2. A worker thread of WindowServer that ran the plug-in's code once ends. That can be seconds later, or never: hence "after a few swaps".
3. The system calls what the plug-in had registered for the end of a thread. That memory is gone: `EXC_BAD_ACCESS`, `KERN_INVALID_ADDRESS`, "not in any region".
4. **WindowServer is the first process to end** (launchd: "exited due to SIGSEGV | sent by exc handler"). loginwindow follows about 150 ms later, by itself and with
   exit code 0, and takes the session with it. The text console shows until the new WindowServer is up. `hidd` keeps running throughout.

`build_signal_reason: unable to allocate signal reason buffer` is a side effect of a process being ended by a signal at that moment, not the cause.

Which port the device goes back into makes no difference: it is the leaving that counts.

## Which plug-in is unloaded, and when

`IOHIDPointerScrollFilter`, the filter for a mouse's pointer and wheel. It is the only one seen to go. Of the 19 HID plug-ins WindowServer has loaded on this
desktop (`lsof -p` of WindowServer, before and after), 18 were left after a swap.

It does not go at every swap, and on a quiet desktop not at all:

| On the desktop | Taken out | Unloaded |
|---|---|---|
| NotificationCenter and AXVisualSupportAgent stopped | mouse; keyboard; mouse while a USB tablet stays | nothing, 19 before and after |
| both running, 8 swaps of keyboard and mouse | keyboard and mouse | `IOHIDPointerScrollFilter`, after three of the swaps; WindowServer died four times within the 8 |

**So a machine on which nothing is unloaded cannot show the crash, and that is no sign that it is free of it.** The reason is in CoreFoundation's public source
(`CFPlugIn.c`, `CFBundle.c`): when the last instance of a plug-in goes, the plug-in is only put on a list (`_CFPlugInScheduleForUnloading`). What is on the list is
unloaded the next time anything in that process unloads a bundle (`_CFPlugInUnloadScheduledPlugIns`, called from `_CFBundleUnloadExecutable`), and a device that comes back before
that takes its plug-in off the list again. (That source is older than macOS 27; that it still works this way fits what was seen, but was not checked in macOS itself.)

To make it likelier: have both agents running, take out **every** mouse and keyboard, leave them out for half a second or more, and do it a dozen times. In the runs below
the crash came at swap 1 to 11. Six single swaps can pass.

## The two pointers

Both are in `tools/m27/aot/rt/aot_rt.c`, which every translated library has its own copy of. Neither is ever taken back:

| Registered with | Function | In the report |
|---|---|---|
| `pthread_key_create(&aot_key, aot_free_cpu)` | frees a thread's emulated registers | `_pthread_tsd_cleanup` at `…090`; `aot_free_cpu` of `IOHIDPointerScrollFilter` is at `0x49090` |
| `pthread_introspection_hook_install(aot_thread_hook)` | sets up and frees a thread's signal stack | `_pthread_introspection_hook_callout_thread_terminate` at `…d50`; `aot_thread_hook` of the same plug-in is at `0x43d50` |

The second one appeared once the first had been taken out of the plug-ins. The runtime's signal handlers (`sigaction` in the same function) are left behind the same
way; they would only matter in a process that is crashing anyway, where they would spoil its report.

## Tests

QEMU, logged in, `usb-kbd` and `usb-mouse` taken out and put back over QMP every 1.2 s, up to 12 swaps a trial, each trial from the same frozen desktop. There is no NVIDIA card in the VM, so
NVClean, where present, is loaded but drives nothing.

| Collection | Plug-ins | WindowServer crashed |
|---|---|---|
| with NVClean `0115a4f4c01d`, no IOHIDFamily override | as installed | 4 of 4 trials, at swap 1 to 4 |
| **without NVClean** | as installed | **4 of 4 trials, at swap 1, 2, 3 and 11** |
| with NVClean | first pointer taken out of seven plug-ins | 2 of 2 trials, at swap 3 and 4; the report names the second pointer |
| with NVClean | **both pointers taken out** | **0 of 4 trials, 48 swaps** |
| with NVClean, 22 December | as installed (control) | 2 of 2 trials, at swap 3 and 3 |
| with NVClean, 22 December | **the seven translated again with the fix** | **0 of 4 trials, 48 swaps** |

- How often it happens depends on what else runs. With NotificationCenter and the accessibility agent AXVisualSupportAgent stopped, 48 swaps on the installed plug-ins gave no crash. They only change
  which threads WindowServer has and when those end.
- The fix below was tried on a small library of its own in the same VM (one that registers a clean-up function, is closed, and then sees its thread end): crash without it, 2 of 2; "still
  mapped" and no crash with it, 2 of 2.
- With the fix, all 19 plug-ins are still loaded after 6 swaps with both agents running.
- On the test PC (GTX 1650, 26C5056a) the seven new plug-ins have been installed since 22 December, and swapping keyboard and mouse appears to work. The swaps weren't counted.
- **Not tested:** a crash report from the test PC; another build of macOS.

### The virtual machine

QEMU 10 with KVM on Linux. The stick starts Anathema, the SATA disk holds the installed macOS. NAMES in capitals are files of your own.

```sh
qemu-system-x86_64 -machine q35,accel=kvm -cpu EPYC-Rome,kvm=on,-wbnoinvd -smp 4,sockets=1,cores=2,threads=2 -m 8G \
  -vga std -global VGA.vgamem_mb=64 -display none -no-reboot \
  -drive if=pflash,format=raw,readonly=on,file=OVMF_CODE_4M.fd -drive if=pflash,format=raw,file=VARS.fd \
  -device qemu-xhci,id=xhci \
  -drive if=none,id=stick,format=raw,file=STICK.img -device usb-storage,bus=xhci.0,drive=stick,bootindex=1 \
  -device usb-kbd,id=kbd,bus=xhci.0 -device usb-mouse,id=mse,bus=xhci.0 \
  -drive if=none,id=mac,format=qcow2,file=MACOS.qcow2 -device ide-hd,drive=mac,bus=ide.0,bootindex=2 \
  -monitor unix:MON.sock,server,nowait -qmp unix:QMP.sock,server,nowait \
  -chardev socket,id=s0,path=SER.sock,server=on,wait=off,logfile=serial.log -serial chardev:s0
```

One swap, once the desktop is up, over the QMP socket (after `{"execute":"qmp_capabilities"}`), then a second or so until the next:

```
{"execute":"device_del","arguments":{"id":"kbd"}}
{"execute":"device_del","arguments":{"id":"mse"}}
      wait 0.6 s
{"execute":"device_add","arguments":{"driver":"usb-kbd","id":"kbd","bus":"xhci.0"}}
{"execute":"device_add","arguments":{"driver":"usb-mouse","id":"mse","bus":"xhci.0"}}
      wait 0.6 s, then on the monitor socket: mouse_move 20 20
```

WindowServer's process number tells whether it died (`pgrep -x WindowServer`), and `lsof -p NUMBER | grep HIDPlugins` which plug-ins it has. The two agents are
`com.apple.notificationcenterui` and `com.apple.accessibility.AXVisualSupportAgent` in `/System/Library/LaunchAgents`; `launchctl print gui/501/NAME` shows whether they run.

## The fix

A translated library must stay in memory once it has been loaded. Its constructor can ask for that. In `aot_install_crash`:

```c
/* threads, signal handlers and the pthread hook keep pointers into this image: it must never be unmapped */
Dl_info self;
if (dladdr((void *)aot_free_cpu, &self) && self.dli_fname)
    dlopen(self.dli_fname, RTLD_LAZY | RTLD_NOLOAD | RTLD_NODELETE);
```

Undoing the registrations on unload instead would not do: there is no call that takes a pthread hook out of the chain again, and
threads that are still running the plug-in's code would lose their registers. The cost of the fix is that a plug-in's memory stays used, once per plug-in.

It needs each translated library that can be unloaded to be translated again; for this crash, the seven in `/System/Library/HIDPlugins` that have the runtime and can be unloaded:
`IOHIDPointerScrollFilter`, `IOHIDKeyboardFilter`, `IOHIDNXEventTranslatorServiceFilter`, `IOHIDEventProcessorFilter`, `IOHIDDFREventFilter`, `UniversalControlServiceFilter` and
`IOHIDEventServicePlugin`. Pull request #436 (`agent/aot-keep-loaded`) has the change and a test (`tests/stay_loaded.rs`) that crashes without it. An existing install keeps the old plug-ins until
they are replaced; the translated files themselves are made from macOS and are not published.

## Are crash reports written?

On installs of this age, no: `com.apple.ReportCrash.plist` (LaunchAgents) and `com.apple.ReportCrash.Root.plist` (LaunchDaemons) are renamed to `.off` when Anathema
prepares the disk, so there is nobody to write them. That fits the missing `.ips` files. Later versions of `m27_apply.rs` leave them on. To check:

    ls /System/Library/LaunchDaemons /System/Library/LaunchAgents | grep ReportCrash

With them on, reports are written, with one catch: macOS holds at most five crashed processes at a time. Programs that crash in a loop use those up, the kernel says
"Too many corpses being created", and WindowServer gets no report.
