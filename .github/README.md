# Anathema drivers

Drivers for PCs that run [Anathema](https://github.com/summythq/anathema), made by the people who use them.

Anathema comes with the drivers most PCs need. This is the place for the rest: new ones, unfinished ones, and ones for hardware only a few people have. Later, the driver manager in the Anathema app will show the ones that fit your PC and let you try one for a single start before you keep it.

**There are no drivers here yet, and the app doesn't read this list yet.** That comes after Anathema 0.1.3.

## Made one?

Read [CONTRIBUTING.md](../CONTRIBUTING.md). In short: open a pull request with the source, say which hardware it's for, and tell us honestly where it ran.

## What the two levels mean

| Level | What it took | Who sees it |
|---|---|---|
| Test | It passed the automatic check, and one Anathema developer read the source | People who turn on "Show test drivers" |
| Approved | A second developer read it, it ran on two real PCs, and nobody reported a bad start | Everybody whose PC it fits |

The person who made a driver never approves it.

## Is it safe?

A driver gets full control of a PC, so this is what stands behind the list:

- Only source is accepted. What people get is built from the source you can read here, never uploaded by hand.
- The list is signed by a person on their own computer. The keys are never on GitHub.
- A driver that turns out to be bad is withdrawn, and Anathema leaves it out from the next start on.
- Your PC compares the list by itself. Nothing about your PC is sent to us.

No check finds everything. Back up what you can't lose before you try a driver.

## Something wrong?

A driver that doesn't work: [open an issue](https://github.com/summythq/anathema-drivers/issues/new/choose). A security problem: please don't write it in public, see [SECURITY.md](../SECURITY.md).

Each driver has its own licence, named in its folder. Everything else here is under the [MIT licence](../LICENSE). Not affiliated with Apple.

## What is where

- `drivers/`: what people send in. Read [CONTRIBUTING.md](../CONTRIBUTING.md).
- Everything else at the top (`Anathema*`, `AnxWiFi80211`, `NVClean`, `shared`, `portable`, `tests`, `thirdparty-net`):
  the drivers Anathema ships with. The [main repository](https://github.com/summythq/anathema) mounts this repository
  as a submodule at `tools/m27/kext`, and their [notes](../README.md) are written from there.

To work on one of those, clone the main repository with `--recurse-submodules` and edit it in `tools/m27/kext`.
