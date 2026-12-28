# SPDX-License-Identifier: MIT
"""Deliberate mistakes that run.py --mutate must catch, per driver: [(name, [(file, old, new)])]."""
Q, W = "shared/pci_quiet.h", "shared/tx_watch.h"


def of(drv, tree):
    d = f"Anathema{drv}"; main = (tree / d / f"{d}.cpp").read_text(); out = []
    out.append(("bus mastering never goes off", [(Q, "pci->setBusMasterEnable(on);", "if (on) pci->setBusMasterEnable(on);")]) if drv != "RE" else
               ("bus mastering never goes off", [(f"{d}/{d}.cpp", "pci->setBusMasterEnable(on);", "if (on) pci->setBusMasterEnable(on);"), (Q, "pci->setBusMasterEnable(on);", "if (on) pci->setBusMasterEnable(on);")]))
    out.append(("left on when the card is taken out in order", [(Q, "if (pci->isInactive()) pci->configWrite16(pci->space, kIOPCIConfigCommand, command);", "if (pci->isInactive()) ;")]))
    K, stop = "shared/pci_keep.h", next(l for l in main.split("\n") if l.strip().startswith("anaKeepAsk("))
    out += [("no answer from the card is not asked about", [(f"{d}/{d}.cpp", stop + "\n", "")]),
            ("memory is given back without the card's word", [(K, "if (!keep->time || !md) return false;", "return false;")]),
            ("kept for ever, also when the card is back", [(K, "if (!anaKeptList || !anaPCIConfirmsQuiet(pci)) return;", "return;")]),
            ("any card gives it back", [(K, "return k->card == card;", "return true;")]),
            ("no end to what is kept", [(K, "return time - k->time >= kAnaKeptMost;", "return false;")])]
    if "anaPCIQuiet(pci);   /* on again" in main:
        out.append(("on from the start, as before", [(f"{d}/{d}.cpp", "anaPCIQuiet(pci);   /* on again", "pci->setBusMasterEnable(true);   /* on again")]))
    on = next((x for x in ("    irq->enable();\n    anaPCIQuiet(pci);", "    irq->enable();\n    busMaster(false);", "    irq->enable();\n    if (!keepsMaster()) anaPCIQuiet(pci);", "\tirq->enable();\n\tanaPCIQuiet(pci);") if x in main), None)
    if on: out.append(("left on after the interrupt", [(f"{d}/{d}.cpp", on, on.split("\n")[0])]))
    shut = "if (provider == pci && provider->isOpen(this)) provider->close(this);"
    if shut in main: out.append(("a card taken out stays open", [(f"{d}/{d}.cpp", shut, "")]))
    if drv == "EM": out.append(("interrupt before the reset", [(f"{d}/{d}.cpp", "    if (hardwareInit() != 0) { LOGNEW(\"unable", "    if (!registerInterrupt(provider)) goto fail;\n    if (hardwareInit() != 0) { LOGNEW(\"unable")]))
    first = {"AQ": ("\tchooseInterrupt();\n\tirqmode", "\tchooseInterrupt();\n\tif (!registerInterrupt(provider)) goto fail;\n\tirqmode"),
             "ALC": ("    alc_phy_reset_816x(sc);\n", "    if (!setupInterrupt(provider)) goto fail;\n    alc_phy_reset_816x(sc);\n")}.get(drv)
    if first: out.append(("interrupt before the reset", [(f"{d}/{d}.cpp", *first)]))
    rings = {"ALC": ("    /* The reset leaves the last owner's", "    if (0)", 6, "    CSR_WRITE_4("), "IX": ("    /* the 82599's reset leaves the last owner's", "    if (0)", 4, "    IXGBE_WRITE_REG(")}.get(drv)
    if rings:
        lines = main[main.index(rings[0]):].split("\n")[1:1 + rings[2]]; assert all(l.startswith(rings[3]) for l in lines), lines
        out.append(("the last owner's rings stay in", [(f"{d}/{d}.cpp", "\n".join(lines) + "\n", "")]))
    port, off = {"ALC": (d, "    anaPCIQuiet(pci);\n}\n\n/* alc_mediachange"), "AQ": (d, "the link */\n\tanaPCIQuiet(pci);"), "IX": (d, "stop_adapter(&hw);\n    anaPCIQuiet(pci);"),
                 "GbE": (d, "    if (!keepsMaster()) anaPCIQuiet(pci);\n    if (hw.mac !="), "BGE": ("bge", "sc->sc_busmaster(sc->sc_ctx, 0);"), "MSK": ("msk", "sc_if->sk_busmaster(sc_if->sk_ctx, 0);"), "VMX": (d, "(void)rd1(VMXNET3_BAR1_CMD);\n    anaPCIQuiet(pci);")}.get(drv, (d, ""))
    pad = {"RGE": ("rge", "\t\tmemset(buf + len, 0, padlen);\n"), "BGE": ("bge", "\t\tbzero(sc->bge_tx_buf[cur] + len,\n\t\t    ETHER_MIN_LEN - ETHER_CRC_LEN - len);\n")}.get(drv)
    if pad: out.append(("old memory behind a short frame", [(f"{d}/{pad[0]}.cpp", pad[1], "")]))
    if off: out.append(("left on when the interface goes down", [(f"{d}/{port}.cpp", off, off.replace("if (!keepsMaster()) anaPCIQuiet(pci);", "").replace("anaPCIQuiet(pci);", "").replace("sc->sc_busmaster(sc->sc_ctx, 0)", "(void)0").replace("sc_if->sk_busmaster(sc_if->sk_ctx, 0)", "(void)0"))]))
    if "    interrupt(NULL, 0);" in main: out.append(("nobody looks after a lost interrupt", [(f"{d}/{d}.cpp", "    interrupt(NULL, 0);", "")]))
    if "if (anxOff(" in main: out.append(("anx_off is ignored", [(f"{d}/{d}.cpp", "if (anxOff(", "if (0 && anxOff(")]))
    if drv == "RGE": out.append(("anx_off is asked after the look at the card", [(f"{d}/{d}.cpp", 'if (anxOff("rge")) return NULL;', ""), (f"{d}/{d}.cpp", "bool AnathemaRGE::start(IOService *provider) {\n", 'bool AnathemaRGE::start(IOService *provider) {\n    if (anxOff("rge")) return false;\n')]))
    if drv in ("RE", "RGE"): out.append(("the last owner's rings stay in", [(f"{d}/{drv.lower()}.cpp", f"\t{drv.lower()}_load_rings(sc);\n" + ("" if drv == "RE" else "\tRGE_CLRBIT_1"), "" if drv == "RE" else "\tRGE_CLRBIT_1")]))
    if drv == "VMX":
        f = f"{d}/{d}.cpp"; setup = '    if (!setupInterrupts(provider)) { LOG("cannot register the interrupt"); goto fail; }\n'
        out += [(name, [(f, a, b)]) for name, a, b in (
            ("interrupt before the last owner's addresses are out", "    initShared();\n    loadShared();\n" + setup, setup + "    initShared();\n    loadShared();\n"),
            ("the first descriptor is given away at once", "uint32_t gen = txGen ^ 1;", "uint32_t gen = txGen;"),
            ("the transmit ring's generation stays", "{ txProd = 0; txGen ^= 1; }", "{ txProd = 0; }"),
            ("the receive ring's generation stays", "{ r.fill = 0; r.gen ^= 1; }", "{ r.fill = 0; }"),
            ("the device is not told of returned buffers", "if (moved[1]) wr0(", "if (0) wr0("),
            ("the interrupt stays masked", "    else wr0(VMXNET3_BAR0_IMASK(0), 0);", "    else (void)0;"),
            ("the pseudo header keeps macOS's length", "        if (!cut) sum +=", "        sum +="),
            ("a short segment goes without its length", "        if (!cut) sum +=", "        if (0) sum +="),
            ("IPv6 option headers are not walked", "while (proto == 0 || proto == 43 || proto == 60)", "while (0)"),
            ("the MTU never reaches the device", "    if (running) hwInit();\n    return kIOReturnSuccess;\n}\n\nIOReturn AnathemaVMX::selectMedium", "    return kIOReturnSuccess;\n}\n\nIOReturn AnathemaVMX::selectMedium"),
            ("large receive while forwarding", "!promisc && !forwarding", "!promisc"))]
    if "anaNetShutdown(this" in main:
        out.append(("nothing at shutdown", [(f"{d}/{d}.cpp", "anaNetShutdown(this, workLoop, specifier);", ";")]))
    if "anaPCISleepD3(pci)" in main:
        out.append(("sleep: left in D0", [("shared/pci_d3.h", "d3 ? kPCIPMCSPowerStateD3 : kPCIPMCSPowerStateD0", "kPCIPMCSPowerStateD0")]))
        out.append(("S3 changed: D3 there too", [("shared/pci_d3.h", 'platform->getProperty("AnathemaIdleSleep") == kOSBooleanTrue', "true")]))
        for old, new in {"RE": [("if (asleep && sleepsD3) {", "if (0) {"), ("if (enabled) re_stop(&sc);", ";"), ("if (enabled && !(asleep && sleepsD3)) {\n        re_init", "if (enabled) {\n        re_init"),
                                ("    if (!state && !asleep && sleepsD3 && workLoop && attached)", "    if (0)")]}.get(drv, []):
            out.append(("sleep: " + old.split("\n")[0].strip(), [(f"{d}/{d}.cpp", old, new)]))
    if "registerPowerDriver" in main:
        out.append(("no part in sleep", [(f"{d}/{d}.cpp", "return policyMaker->registerPowerDriver(this, states, 2);", "return kIOReturnUnsupported;")]))
    if "txWatch.stalled" in main:
        out.append(("the watchdog never fires", [(W, "return true;", "return false;")]))
        out.append(("no link and pause ignored", [(W, "|| held", "")]))
        out.append(("a busy host counts as a stall", [(W, "if (!queued || held || nowDone != done)", "if (!queued || held)"), (W, "ANA_TX_TIMEOUT 5", "ANA_TX_TIMEOUT 1")]))
    return out
