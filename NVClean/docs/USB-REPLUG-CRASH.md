# Back at the login screen after swapping the USB keyboard and mouse

**Cause: not NVClean. The code that Anathema's translator (`tools/m27/aot`) puts into every translated library leaves pointers to itself behind when
macOS unloads that library.** Unplugging a mouse makes WindowServer unload the mouse plug-in. A little later one of its worker threads ends,
jumps to where the plug-in was, and WindowServer dies. Not fixed yet: the fix is small, but it belongs in the translator and needs the
translated files made again (below).

Everything here is from QEMU, on macOS 27.3 (26C5056a) with no NVIDIA card. The crash on the GTX 1650 looks the same from outside; its report
has not been seen.

## What happens, in order

1. The keyboard or mouse leaves. macOS drops its event service, and WindowServer unloads the plug-ins from `/System/Library/HIDPlugins` that no device needs.
2. A worker thread of WindowServer that ran the plug-in's code once ends. That can be seconds later, or never: hence "after a few swaps".
3. The system calls what the plug-in had registered for the end of a thread. That memory is gone: `EXC_BAD_ACCESS`, `KERN_INVALID_ADDRESS`, "not in any region".
4. **WindowServer is the first process to end** (launchd: "exited due to SIGSEGV | sent by exc handler"). loginwindow follows about 150 ms later, by itself and with
   exit code 0, and takes the session with it. The text console shows until the new WindowServer is up. `hidd` keeps running throughout.

`build_signal_reason: unable to allocate signal reason buffer` is a side effect of a process being ended by a signal at that moment, not the cause.

Which port the device goes back into makes no difference: it is the leaving that counts.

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

- How often it happens depends on what else runs. With NotificationCenter and the accessibility agent AXVisualSupportAgent stopped, 48 swaps on the installed plug-ins gave no crash. They only change
  which threads WindowServer has and when those end.
- The fix below was tried on a small library of its own in the same VM (one that registers a clean-up function, is closed, and then sees its thread end): crash without it, 2 of 2; "still
  mapped" and no crash with it, 2 of 2.
- **Not tested:** the fix in really translated plug-ins; anything of this on the real card; a crash report from the test PC.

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

It needs each translated library that can be unloaded to be translated again; for this crash, the seven in `/System/Library/HIDPlugins`. `main` had the same two
lines at `ae454e5`. This branch leaves the shared runtime alone until that is decided.

## Are crash reports written?

On installs of this age, no: `com.apple.ReportCrash.plist` (LaunchAgents) and `com.apple.ReportCrash.Root.plist` (LaunchDaemons) are renamed to `.off` when Anathema
prepares the disk, so there is nobody to write them. That fits the missing `.ips` files. Later versions of `m27_apply.rs` leave them on. To check:

    ls /System/Library/LaunchDaemons /System/Library/LaunchAgents | grep ReportCrash

With them on, reports are written, with one catch: macOS holds at most five crashed processes at a time. Programs that crash in a loop use those up, the kernel says
"Too many corpses being created", and WindowServer gets no report.
