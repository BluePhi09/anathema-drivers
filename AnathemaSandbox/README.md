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
  `truncate`. Call 2 with an operation asks the TARGET process's profile (mach-lookup for launchd, preferences for
  cfprefsd, notifications for notifyd: those daemons enforce the answer).
- Report-only by default: a denial is logged and allowed. Each first (process name, operation, path) prints
  `AnathemaSandbox: would deny(errno) proc(pid) operation path | node N of own flags ... unsure ...`, rate-limited;
  all of them, with counts, are in `sysctl security.mac.sandbox.denies`; counters in `sysctl security.mac.sandbox.eval`.
- Boot args: `ansb_enforce=1` returns the denials (`ansb_enforce_proc=NAME` limits that to processes named NAME);
  `ansb_eval=0` switches the evaluator off (the kext then answers exactly as before it).
- `unsure` in a line says the answer may differ from Apple's kernel: regex (AppleMatch matching is not known yet,
  every regex filter is "no match"), ext (extensions are not issued for real yet; only the container extension is
  inferred from call 0's container path), filter 0xNN (a filter the evaluator does not compute), base (a delegation
  with no base profile), and the other bits in `sbeval.h`.
- `sysctl -b security.mac.sandbox.profile` returns the last profile loaded (or the one of `profile_pid`). It is built
  from Apple's SBPL: keep such dumps on the test machine, never commit one.

## Built-in and platform profiles

Apple's built-in profiles and its platform profile are compiled blobs inside Apple's Sandbox.kext (spec/14 §4). They
are Apple's bytes: they are never put in git, and phase 1 needs neither:

- the platform profile: the evaluator takes it as a parameter (`anx_sb_check(platform, own, ...)`) and is passed none,
  which is "allow" for that step, as before. When it is needed it will be read at run time from the installed system
  and used only if its SHA-256 matches a pinned value (as NVClean does with firmware); a missing or different one is
  skipped with a log line, never a failure.
- built-ins (as base profiles or by name through call 1): none are loaded. A profile that names a base still loads;
  its "delegate" answers then deny, marked `unsure base` in report mode. Call 1 still only records the process.

## Tests

`tests/run.sh` builds and runs the host tests; `tests/sbeval_test.c` builds small profiles by hand in the spec's
format (allow, deny, default, literal, prefix, subpath, variables, repeat-seek, regex through a test callback, base
chain, platform profile, modifiers, invalid nodes, refused headers).
