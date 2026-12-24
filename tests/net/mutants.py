# SPDX-License-Identifier: MIT
"""Deliberate mistakes that run.py --mutate must catch, per driver: [(name, [(file, old, new)])]."""
Q, W = "shared/pci_quiet.h", "shared/tx_watch.h"


def of(drv, tree):
    d = f"Anathema{drv}"; main = (tree / d / f"{d}.cpp").read_text(); out = []
    out.append(("bus mastering never goes off", [(Q, "pci->setBusMasterEnable(on);", "if (on) pci->setBusMasterEnable(on);")]) if drv != "RE" else
               ("bus mastering never goes off", [(f"{d}/{d}.cpp", "pci->setBusMasterEnable(on);", "if (on) pci->setBusMasterEnable(on);"), (Q, "pci->setBusMasterEnable(on);", "if (on) pci->setBusMasterEnable(on);")]))
    if "anaPCIQuiet(pci);   /* on again" in main:
        out.append(("on from the start, as before", [(f"{d}/{d}.cpp", "anaPCIQuiet(pci);   /* on again", "pci->setBusMasterEnable(true);   /* on again")]))
    on = next((x for x in ("    irq->enable();\n    anaPCIQuiet(pci);", "    irq->enable();\n    busMaster(false);", "    irq->enable();\n    if (!keepsMaster()) anaPCIQuiet(pci);", "\tirq->enable();\n\tanaPCIQuiet(pci);") if x in main), None)
    if on: out.append(("left on after the interrupt", [(f"{d}/{d}.cpp", on, on.split("\n")[0])]))
    shut = "if (provider == pci && provider->isOpen(this)) provider->close(this);"
    if shut in main: out.append(("a card taken out stays open", [(f"{d}/{d}.cpp", shut, "")]))
    if drv == "EM": out.append(("interrupt before the reset", [(f"{d}/{d}.cpp", "    if (hardwareInit() != 0) { LOG(\"unable", "    if (!registerInterrupt(provider)) goto fail;\n    if (hardwareInit() != 0) { LOG(\"unable")]))
    if drv in ("RE", "RGE"): out.append(("the last owner's rings stay in", [(f"{d}/{drv.lower()}.cpp", f"\t{drv.lower()}_load_rings(sc);\n" + ("" if drv == "RE" else "\tRGE_CLRBIT_1"), "" if drv == "RE" else "\tRGE_CLRBIT_1")]))
    if "anaNetShutdown(this" in main:
        out.append(("nothing at shutdown", [(f"{d}/{d}.cpp", "anaNetShutdown(this, workLoop, specifier);", ";")]))
    if "registerPowerDriver" in main:
        out.append(("no part in sleep", [(f"{d}/{d}.cpp", "return policyMaker->registerPowerDriver(this, states, 2);", "return kIOReturnUnsupported;")]))
    if "txWatch.stalled" in main:
        out.append(("the watchdog never fires", [(W, "return true;", "return false;")]))
        out.append(("no link and pause ignored", [(W, "|| held", "")]))
        out.append(("a busy host counts as a stall", [(W, "if (!queued || held || nowDone != done)", "if (!queued || held)"), (W, "ANA_TX_TIMEOUT 5", "ANA_TX_TIMEOUT 1")]))
    return out
