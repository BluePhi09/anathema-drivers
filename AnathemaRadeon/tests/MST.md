<!-- SPDX-License-Identifier: MIT -->
# DisplayPort MST diagnostics

Run `bash tests/run_mst.sh` from AnathemaRadeon. The tests exercise the
existing eDP and backlight fixtures plus an MST branch on a simulated AUX
channel. There are no hardware calls in the test program.

The link and payload readers accept a native AUX read callback that returns
the number of bytes received. The caller owns port routing and serializes
hotplug and topology changes. Supply a generation callback that advances
on every hotplug or topology change, including identical reconnects.
Inspect only a known connector. An AUX read
may require hardware register writes in a live backend, even though this
diagnostic never sends a DPCD write. No live backend is selected here.

For a trained DP 1.2–1.4 MST link, inspectPayload samples the 63 payload
slots twice and checks the link again. Empty means no slots assigned.
Allocated reports the occupied slot count and distinct payload IDs. This
cannot establish how many monitors are present or whether pixels reached
them. Discard snapshots on disconnect or retraining.

Based on the [MIT link checks](https://github.com/Jason-V-hub/anathema-drivers/tree/63aea5006b4290a74c416c1a866bffb6582a45a4/tests/gpu).
Protocol background is in [AMD's MST guide](https://docs.amd.com/r/en-US/pg299-v-dp-txss1/Enabling-MST).
