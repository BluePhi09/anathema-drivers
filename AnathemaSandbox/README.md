# AnathemaSandbox

Our own (MIT) "Sandbox" MAC policy for macOS 27.3 on PCs. 27.3's KDK ships Apple's Sandbox.kext for arm64 only, so
this kext takes its bundle id (com.apple.security.sandbox) and its interface: Apple's x86_64 Quarantine.kext links
against it, the containers are real, and since phase 1 of the evaluator it reads the compiled profiles processes
apply. Everything is written from the security clean room's specs and public xnu headers.

## The profile evaluator (phase 1)

- `sbeval.h` parses the compiled profile call 0 hands the kernel (header, operation count 0xCC, tables, nodes, path
  and regex data) and walks it for one operation. Byte-identical profiles share one copy; a process keeps its profile
  over fork and exec; the same profile again is 0, a different one is EPERM when enforcing (`procs.h`).
- Hooks that ask it: `vnode_check_open` (file-read-data / file-write-data), `create`, `unlink`, `rename`, `exec`,
  `truncate`, `file_check_mmap` (file-map-executable, only for a map that asks for PROT_EXEC). Call 2 with an operation asks the TARGET process's profile (mach-lookup for launchd, preferences for
  cfprefsd, notifications for notifyd: those daemons enforce the answer).
- Report-only by default: a denial is logged and allowed. Each first (process name, operation, path) prints
  `AnathemaSandbox: would deny(errno) proc(pid) operation path | node N of own flags ... unsure ...`, rate-limited;
  all of them, with counts, are in `sudo sysctl security.mac.sandbox.denies` (root only, like
  `unimpl`); counters in `sysctl security.mac.sandbox.eval`.
- Boot args: `ansb_enforce=1` returns the denials (`ansb_enforce_proc=NAME[,NAME...]` limits that to processes of these names);
  siriactionsd, which exits unless its own sandbox denies its profile cache, is enforced anyway (`ansb_enforce_self=0`
  leaves it in report mode);
  `ansb_enforce_own` (3 by default, 0: only reported) enforces the profiles programs put on themselves. `1`: the page, GPU and network helpers of
  Chromium and Electron, Firefox's content processes, and their children. Not the system's programs (platform code, by the
  trust list; without the list nobody is held) and not apps with the app sandbox. `2` does the same for the system's programs
  that work on what strangers made (WebKit's page, network and graphics processes, `anx_hostile_input`), `3` both. Only for the operations named above:
  network, mach-lookup outside launchd's question, IOKit and sysctl stay unchecked;
  `ansb_eval=0` switches the evaluator off (the kext then answers exactly as before it).
- **`ansb_off=1` is for a PC that does not start or runs badly, and it TURNS THE PROTECTION OFF**: only the sysctls and
  the Sandbox calls are registered, no hook at all. No profile is applied, checked or reported, children do not inherit
  containers, and siriactionsd exits and is started again every ten seconds. Take it out again once the PC starts.
- What one question may cost is limited (`ANX_SB_WORK`): the filters this kext answers itself count too, an entitlement
  filter by the length of the program's entitlements, one that needs a path as much as making the path costs, and a
  file's attributes are fetched once a question. Used up: denied with ENOMEM.
- Extensions (spec/14 §3, `ext.h`): call 5 issues a token signed with HMAC-SHA256 under a key drawn at every boot
  (the issuer's own profile must allow file-/mach-/iokit-/generic-issue-extension), call 6 checks the signature and the
  pid binding and adds the extension to the consumer's set (shared with a fork child until one of them changes it, kept over exec), calls 7 / 80
  release it. A file extension covers its path, its subtree and the atomic-save files beside it (this boot's
  sentinel after its path, with any end, as on 27.3). A generic one covers
  every question of a rule that asks for its class. A process holds at
  most 4096 of them and 2 MB (then call 6 is ENOMEM; "ext_full" in the eval sysctl counts it); every lookup goes
  through an index. A user's processes together hold at most 64 MB of extensions and profiles, all users 128 MB; root isn't
  counted. Past that a new one is ENOMEM: enforced, the program gets no sandbox and is told so; in report mode it runs
  unevaluated. Report mode does not loosen the tokens themselves: a token bound to a process is refused by every other one
  (EPERM), none is made for a process that is not there (ESRCH) or a file whose folder is not there (ENOENT), one that is
  not from this boot is EINVAL, and a process without a sandbox keeps nothing, all as 27.3 does for
  every process. `ansb_ext_bind=0` TURNS THE BINDING OFF and only logs it (for a userspace translated before m27aot passed
  audit tokens by value). With
  `ansb_eval=0` calls 5 / 6 hand out the old placeholders.
- `unsure` in a line says the answer may differ from Apple's kernel: filter 0xNN (a filter the evaluator does not
  compute), base (a delegation with no base profile), and the other bits in `sbeval.h`.
- `sysctl -b security.mac.sandbox.profile` returns the last profile loaded (or the one of `profile_pid`). It is built
  from Apple's SBPL: keep such dumps on the test machine, never commit one.

## Many files at once (call 21, `bulk.h`)

`mds` asks `sandbox_check_bulk` whether the program that searches (`mdfind`, an app) may read the files it found, one byte
per file, and drops the refused ones. The answer is what opening the file would give: the program's own profile decides
where it is enforced, everything is allowed where nothing is. `mds` checks Unix rights and ACLs itself.

**What this does not hide and a Mac does:** in report mode, files a program's sandbox forbids; and in every mode, the places
27.3 closes to programs without Full Disk Access or the user's permission (Mail, Messages, Safari, Desktop, Documents, ...).
The kext does not know what the user allowed in System Settings. It does not stop such a program from opening those files either.

## Where an app's settings are

`cfprefsd` asks about every app whether it may use a settings domain outside its container (`user-preference-read`,
`managed-preference-read`, `user-preference-write`, in call 2's approval form). "No" is no refusal there: cfprefsd then uses the
plist in the app's container. So a program with a container gets its profile's answer to these three in report mode too.
Before, all apps' settings went to `~/Library/Preferences`, as nothing asked the profile.

## Built-in and platform profiles

Apple's built-in profiles and its platform profile are compiled blobs inside Apple's Sandbox.kext (spec/14 §4). They
are Apple's bytes: they are never put in git, and phase 1 needs neither:

- the platform profile: the evaluator takes it as a parameter (`anx_sb_check(platform, own, ...)`) and is passed none,
  which is "allow" for that step, as before. When it is needed it will be read at run time from the installed system
  and used only if its SHA-256 matches a pinned value (as NVClean does with firmware); a missing or different one is
  skipped with a log line, never a failure.
- built-ins (as base profiles or by name through call 1): none are loaded. A profile that names a base still loads;
  its "delegate" answers then deny, marked `unsure base` in report mode. Call 1 still only records the process for
  a 27.3 built-in name and is EINVAL for any other; call 22 ("is there a built-in X") answers 0 only for the 14 names
  of 27.3's collection, ENOENT otherwise. Answering 0 for every name made libsandbox hand siriactionsd's own profile
  (com.apple.siriactionsd.sb) to call 1 as a built-in, so nothing was applied; now it compiles it and uses call 0.
- the posix_spawn "Sandbox" attribute (spec/17 §1): xpcproxy passes it when it starts a launchd job with a sandbox
  profile or container (app extensions: "application", "plugin", an extension point's name; the container id is a
  bundle id). At exec (`cred_label_update_execve`, entered only for execs that carry it) the kext checks its layout
  (0x450 bytes, EINVAL otherwise), reads the new image's entitlements from its code signature's XML (`../shared/plist.h`, AnathemaAMFI's reader: every
  legal spelling, and XML that does not parse is EINVAL, not "no entitlements") (the process
  still answers for the old image there, and the vnode entitlement dictionary is filled only by Apple's AMFI: with
  it every extension looked unsandboxed and was killed) and takes the profile name from the entitlement
  com.apple.private.sandbox.profile(:macos) first, then from the attribute. An app-sandboxed process (or an iOS app)
  gets nothing applied: name and container id are kept for secinitd, which reads the name with call 51 (selector 0;
  1 = container id; ENODATA when there is none) and picks its .sb. Any other process gets the built-in of that name
  (recorded, as call 1), and a name that is no built-in kills the exec with EINVAL, as on a Mac (the VoiceMemos Spotlight
  index extension, which has no app-sandbox entitlement, is one: on a Mac it cannot run either, spec/17 §3). A
  sandboxed spawner needs com.apple.private.security.sandbox-spawnattrs to pass the attribute (EPERM). Every exec
  with an attribute prints `AnathemaSandbox: exec pid N path: spawn attribute name ... -> decision`.
  `ansb_spawnattr=0` refuses nothing (only logs). Not done: the entitlement alone (no attribute) does not apply a
  built-in at exec yet; "uuid:" runtime profiles (call 59) are not kept; a built-in's container id is not kept.
- call 75 (spec/17 §2.3) registers a protected app container (directory fd; needs
  com.apple.private.security.appcontainer-authority, else EPERM; not a directory ENOTSUP; EEXIST when registered).
  The index is in memory only (not written to /private/var/db/Sandbox/containers) and nothing reads it yet.
- the target filter (0x0e) is answered for a call 2 that a process asks about itself (self, its process group, its
  sandbox): siriactionsd's (allow mach-task-name (target self)) now matches. Other target questions stay false.
- state flags (spec/14 e): not done. Call 65 is answered but sets nothing, and the state-flag filter is always false, so a
  profile that closes rules with a flag stays as it started (WebKit's page process, `local:WebContentProcessLaunched`).

## Tests

`tests/run.sh` builds and runs the host tests; `tests/sbeval_test.c` builds small profiles by hand in the spec's
format (allow, deny, default, literal, prefix, subpath, variables, repeat-seek, regex through a test callback, base
chain, platform profile, modifiers, invalid nodes, refused headers).

## Which installs

The kext needs a system volume made for it (the app sandbox half of the cache patches gone, siriactionsd on). Installs
before system version 0.1.3 have one made for the stand-ins, so updates with a new loader, kernel, collection or `xcp3.bin`
are not offered to them for now (`BOOT_FROM` in `tools/release/system-update.sh`). An updater that also brings the volume up
to date could lift that. A new `xcp3.bin` copied by hand beside an older `xkc.bin`
would leave no sandbox policy at all: the loader stops and says which file to put back (`sandbox_pairing`).

## Tests

`tests/run.sh` (host, address and undefined behaviour sanitizers): the parts on their own, and `kext_test.c`, which runs
sandbox.c itself on a small fake kernel (`tests/fake`). It stops on a free with another size than was allocated.

`tests/in_macos.c` runs inside macOS, by hand: every way to start a process, and whether the child is in its parent's sandbox
before it runs, after an exec and with 8 threads starting at once; and `sandbox_check_bulk`'s answers. How to build and boot for it stands at its top.
