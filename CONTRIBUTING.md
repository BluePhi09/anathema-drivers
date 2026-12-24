# Send in a driver

Open a pull request that adds one folder:

    drivers/broadcom-wifi/
      driver.json    what it is and what it's for
      LICENSE        the driver's licence
      TESTED.md      which PCs it ran on
      src/           the source

## driver.json

```json
{
  "id": "org.example.broadcom-wifi",
  "name": "Broadcom Wi-Fi",
  "version": "0.4",
  "maker": "your GitHub name",
  "about": "Connects to WPA2 networks. Sleep isn't finished.",
  "licence": "ISC",
  "macos": "26C62",
  "hardware": ["pci:14e4:4359", "pci:14e4:43a0"]
}
```

- `id` stays the same for ever, `version` goes up with every change.
- `about` is what people read before they try it. One or two plain sentences, and say what doesn't work.
- `hardware` names exact devices: `pci:vendor:device`, `usb:vendor:product` or `acpi:ID`. A driver that grabs a whole class of devices isn't accepted.
- `macos` is the build of macOS it was made for.

## TESTED.md

One line per PC. "Not tried on a real PC" is a fine answer, as long as it's true.

| PC | Hardware id | What worked | What didn't |
|---|---|---|---|
| Dell OptiPlex 9020 | pci:14e4:4359 | Joining, 2 hours of use | Waking up |

## What isn't accepted

- Finished driver files, or anything else that was built. We build it ourselves.
- Apple's files, and parts of them.
- Firmware. Say in `about` where people get it.
- Code whose licence doesn't allow this. BSD, ISC, MIT, zlib and Apache 2.0 are fine. GPL code can't be used in these drivers.
- Drivers that switch off a security check of macOS.

## What happens then

1. An automatic check looks at the folder. Run it yourself first: `python3 tools/check.py`
2. An Anathema developer reads the source and builds it.
   They write `review.json`, and `python3 tools/make_list.py` brings `list.json` up to date.
3. After the merge it's a test driver. It's approved once a second developer has read it, they built the same thing from the same source, and it ran on two real PCs.

`list.json` is what the website, the Anathema app and the installer read. Nobody edits it by hand.

Not sure whether your idea fits? Ask in #dev-talk on the [Discord](https://discord.gg/ZSQxYC8RT7).
