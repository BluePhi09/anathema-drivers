#!/usr/bin/env python3
"""gen_abi.py SPEC_ABI_DIR OUT_DIR

Generates our own C++ declarations of the IO80211Family classes we subclass, from the clean-room spec's vtable
tables (abi/*.vtable.tsv), plus the request thunks of the station interface.

Clean-room note: the only input is the spec. Every slot is declared in table order; each declaration carries an
asm label naming the symbol the spec gives for that slot, so the vtable our compiler emits for a subclass names
exactly the functions the spec lists, whatever C++ name and parameter list we give the placeholder. Real names and
parameter types are only written for the slots we call or override (KNOWN below); the others are placeholders
`anx_vNNN_<name>()` that nobody calls.

Outputs:
  anx_abi_gen.h          class IO80211Controller, IOSkywalkInterface ... IO80211InfraProtocol (declarations only)
  anx_infra_thunks.h     the 206+1 pure request slots of IO80211InfraProtocol as override declarations (a macro)
  anx_infra_thunks.cpp   their definitions: each one calls handleRequest(slot, isSet, request, data)
"""
import os, re, sys

abi, out = sys.argv[1], sys.argv[2]


def rows(name):
    r = []
    for l in open(os.path.join(abi, name)):
        if l.startswith('#') or not l.strip():
            continue
        p = l.rstrip('\n').split('\t')
        while len(p) < 7:
            p.append('')
        r.append(dict(slot=int(p[0]), decl=p[2], sym=p[3], sig=p[4], disp=p[5], req=p[6]))
    return r


def mname(sig):
    return sig.split('(')[0].strip()


def params(sig):
    return sig[sig.index('(') + 1:sig.rindex(')')]


# Slots we call or override: method name/params -> (return type, C++ name, parameter list, const). Return types
# are ours: the spec gives what each one returns (or we chose a type of the same register width, see notes).
KNOWN = {
    # IOService-range overrides by the Apple classes (types as in the public SDK headers)
    'free()': ('void', 'free', '', False),
    'init()': ('bool', 'init', '', False),
    'init(OSDictionary*)': ('bool', 'init', 'OSDictionary *dict', False),
    'start(IOService*)': ('bool', 'start', 'IOService *provider', False),
    'stop(IOService*)': ('void', 'stop', 'IOService *provider', False),
    'willTerminate(IOService*, unsigned int)': ('bool', 'willTerminate', 'IOService *provider, IOOptionBits options', False),
    'didTerminate(IOService*, unsigned int, bool*)': ('bool', 'didTerminate', 'IOService *provider, IOOptionBits options, bool *defer', False),
    'configureReport(IOReportChannelList*, unsigned int, void*, void*)': ('IOReturn', 'configureReport', 'IOReportChannelList *channels, IOReportConfigureAction action, void *result, void *destination', False),
    'updateReport(IOReportChannelList*, unsigned int, void*, void*)': ('IOReturn', 'updateReport', 'IOReportChannelList *channels, IOReportUpdateAction action, void *result, void *destination', False),
    'getWorkLoop() const': ('IOWorkLoop *', 'getWorkLoop', '', True),
    'getFeatures() const': ('UInt32', 'getFeatures', '', True),
    'newVendorString() const': ('const OSString *', 'newVendorString', '', True),
    'newModelString() const': ('const OSString *', 'newModelString', '', True),
    'createWorkLoop()': ('bool', 'createWorkLoop', '', False),
    'getHardwareAddress(IOEthernetAddress*)': ('IOReturn', 'getHardwareAddress', 'IOEthernetAddress *addr', False),
    'setMulticastMode(bool)': ('IOReturn', 'setMulticastMode', 'bool active', False),
    'setPromiscuousMode(bool)': ('IOReturn', 'setPromiscuousMode', 'bool active', False),
    'setPowerState(unsigned long, IOService*)': ('IOReturn', 'setPowerState', 'unsigned long state, IOService *device', False),
    'stringFromReturn(int)': ('const char *', 'stringFromReturn', 'IOReturn rtn', False),
    'errnoFromReturn(int)': ('int', 'errnoFromReturn', 'IOReturn rtn', False),
    'newUserClient(task*, void*, unsigned int, IOUserClient**)': ('IOReturn', 'newUserClient', 'task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler', False),
    'newUserClient(task*, void*, unsigned int, OSDictionary*, IOUserClient**)': ('IOReturn', 'newUserClient', 'task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler', False),
    'message(unsigned int, IOService*, void*)': ('IOReturn', 'message', 'UInt32 type, IOService *provider, void *argument', False),
    'terminate(unsigned int)': ('bool', 'terminate', 'IOOptionBits options', False),
    'requestTerminate(IOService*, unsigned int)': ('bool', 'requestTerminate', 'IOService *provider, IOOptionBits options', False),
    'handleOpen(IOService*, unsigned int, void*)': ('bool', 'handleOpen', 'IOService *forClient, IOOptionBits options, void *arg', False),
    'handleClose(IOService*, unsigned int)': ('void', 'handleClose', 'IOService *forClient, IOOptionBits options', False),
    'handleIsOpen(IOService const*) const': ('bool', 'handleIsOpen', 'const IOService *forClient', True),
    'joinPMtree(IOService*)': ('void', 'joinPMtree', 'IOService *driver', False),
    'setAggressiveness(unsigned long, unsigned long)': ('IOReturn', 'setAggressiveness', 'unsigned long type, unsigned long newLevel', False),
    'maxCapabilityForDomainState(unsigned long)': ('unsigned long', 'maxCapabilityForDomainState', 'IOPMPowerFlags domainState', False),
    'initialPowerStateForDomainState(unsigned long)': ('unsigned long', 'initialPowerStateForDomainState', 'IOPMPowerFlags domainState', False),
    'powerStateForDomainState(unsigned long)': ('unsigned long', 'powerStateForDomainState', 'IOPMPowerFlags domainState', False),
    'setProperties(OSObject*)': ('IOReturn', 'setProperties', 'OSObject *properties', False),
    'serializeProperties(OSSerialize*) const': ('bool', 'serializeProperties', 'OSSerialize *s', True),
    'getProperty(OSSymbol const*) const': None,  # never overridden by these classes; listed to catch surprises
    'systemWillShutdown(unsigned int)': ('void', 'systemWillShutdown', 'IOOptionBits specifier', False),
    'powerStateWillChangeTo(unsigned long, unsigned long, IOService*)': ('IOReturn', 'powerStateWillChangeTo', 'IOPMPowerFlags capabilities, unsigned long stateNumber, IOService *whatDevice', False),
    'powerStateDidChangeTo(unsigned long, unsigned long, IOService*)': ('IOReturn', 'powerStateDidChangeTo', 'IOPMPowerFlags capabilities, unsigned long stateNumber, IOService *whatDevice', False),
    'attach(IOService*)': ('bool', 'attach', 'IOService *provider', False),
    'detach(IOService*)': ('void', 'detach', 'IOService *provider', False),
    'registerService(unsigned int)': ('void', 'registerService', 'IOOptionBits options = 0', False),
    'probe(IOService*, int*)': ('IOService *', 'probe', 'IOService *provider, SInt32 *score', False),
    'getProvider() const': ('IOService *', 'getProvider', '', True),
    'setPropertyTable(OSDictionary*)': ('void', 'setPropertyTable', 'OSDictionary *dict', False),
    'getMetaClass() const': None,  # comes from OSDeclareAbstractStructors
    # IO80211Controller (slots 394-464)
    'isCommandProhibited(int)': ('int', 'isCommandProhibited', 'int request', False),
    'createWorkQueue()': ('bool', 'createWorkQueue', '', False),
    'getWorkQueue() const': ('IO80211WorkQueue *', 'getWorkQueue', '', True),
    'getPrimarySkywalkInterface()': ('IO80211SkywalkInterface *', 'getPrimarySkywalkInterface', '', False),
    'handleCardSpecific(IO80211SkywalkInterface*, unsigned long, void*, bool)': ('IOReturn', 'handleCardSpecific', 'IO80211SkywalkInterface *iface, unsigned long cmd, void *data, bool isSet', False),
    'getDRIVER_VERSION(IO80211SkywalkInterface*, apple80211_version_data*)': ('IOReturn', 'getDRIVER_VERSION', 'IO80211SkywalkInterface *iface, apple80211_version_data *d', False),
    'getHARDWARE_VERSION(IO80211SkywalkInterface*, apple80211_version_data*)': ('IOReturn', 'getHARDWARE_VERSION', 'IO80211SkywalkInterface *iface, apple80211_version_data *d', False),
    'getCARD_CAPABILITIES(IO80211SkywalkInterface*, apple80211_capability_data*)': ('IOReturn', 'getCARD_CAPABILITIES', 'IO80211SkywalkInterface *iface, apple80211_capability_data *d', False),
    'getPOWER(IO80211SkywalkInterface*, apple80211_power_data*)': ('IOReturn', 'getPOWER', 'IO80211SkywalkInterface *iface, apple80211_power_data *d', False),
    'setPOWER(IO80211SkywalkInterface*, apple80211_power_data*)': ('IOReturn', 'setPOWER', 'IO80211SkywalkInterface *iface, apple80211_power_data *d', False),
    'getCOUNTRY_CODE(IO80211SkywalkInterface*, apple80211_country_code_data*)': ('IOReturn', 'getCOUNTRY_CODE', 'IO80211SkywalkInterface *iface, apple80211_country_code_data *d', False),
    'setCOUNTRY_CODE(IO80211SkywalkInterface*, apple80211_country_code_data*)': ('IOReturn', 'setCOUNTRY_CODE', 'IO80211SkywalkInterface *iface, apple80211_country_code_data *d', False),
    'setGET_DEBUG_INFO(IO80211SkywalkInterface*, apple80211_debug_command*)': ('IOReturn', 'setGET_DEBUG_INFO', 'IO80211SkywalkInterface *iface, apple80211_debug_command *d', False),
    'getLogger() const': ('CCLogStream *', 'getLogger', '', True),
    'getFaultReporterFromDriver()': ('IO80211FaultReporter *', 'getFaultReporterFromDriver', '', False),
    # attachInterface/detachInterface: return types are not in the spec; we never use the results (SPEC-QUESTIONS Q2)
    'attachInterface(OSObject*, IOService*)': ('bool', 'attachInterface', 'OSObject *iface, IOService *controller', False),
    'detachInterface(OSObject*, bool)': ('void', 'detachInterface', 'OSObject *iface, bool sync', False),
    'setMulticastList(ether_addr const*, unsigned int)': ('IOReturn', 'setMulticastList', 'const ether_addr *addrs, unsigned int count', False),
    # interface chain
    'enable(unsigned int)': ('IOReturn', 'enable', 'unsigned int options', False),
    'disable(unsigned int)': ('IOReturn', 'disable', 'unsigned int options', False),
    'setRunningState(bool)': ('IOReturn', 'setRunningState', 'bool running', False),
    'deferBSDAttach(bool)': ('IOReturn', 'deferBSDAttach', 'bool defer', False),
    'postMessage(unsigned int, void*, unsigned long, bool)': ('void', 'postMessage', 'unsigned int code, void *data, unsigned long len, bool toWcl', False),
    'getHardwareAssists()': ('uint32_t', 'getHardwareAssists', '', False),
    'getTxHeadroom()': ('uint32_t', 'getTxHeadroom', '', False),
    'getRxCompQueue()': ('IOSkywalkRxCompletionQueue *', 'getRxCompQueue', '', False),
    'getTxCompQueue()': ('IOSkywalkTxCompletionQueue *', 'getTxCompQueue', '', False),
    'getTxSubQueue(apple80211_wme_ac)': ('IOSkywalkTxSubmissionQueue *', 'getTxSubQueue', 'int ac', False),
    'getTxPacketPool()': ('IOSkywalkPacketBufferPool *', 'getTxPacketPool', '', False),
    'getRxPacketPool()': ('IOSkywalkPacketBufferPool *', 'getRxPacketPool', '', False),
    'getMultiCastQueue()': ('IOSkywalkTxSubmissionQueue *', 'getMultiCastQueue', '', False),
    'enableDatapath()': ('IOReturn', 'enableDatapath', '', False),
    'disableDatapath()': ('IOReturn', 'disableDatapath', '', False),
    'getNumTxQueues()': ('uint32_t', 'getNumTxQueues', '', False),
    'setMulticastAddresses(ether_addr const*, unsigned int)': ('IOReturn', 'setMulticastAddresses', 'const ether_addr *addrs, unsigned int count', False),
    'setAllMulticastModeEnable(bool)': ('IOReturn', 'setAllMulticastModeEnable', 'bool enable', False),
    'setWCL_LINK_STATE_UPDATE(apple80211_wcl_update_link_state*)': ('IOReturn', 'setWCL_LINK_STATE_UPDATE', 'apple80211_wcl_update_link_state *d', False),
    'getController()': ('IO80211Controller *', 'getController', '', False),
}

hdr = []
w = hdr.append


def decl(r, cls, sdk_override):
    """One slot declaration. sdk_override: the slot already exists in the SDK base class (must be `override`)."""
    sig, sym, slot = r['sig'], r['sym'], r['slot']
    pure = sym == '___cxa_pure_virtual'
    if mname(sig).startswith('~') or sig == 'getMetaClass() const':
        return None   # from OSDeclareAbstractStructors
    if mname(sig).startswith('_RESERVED'):
        return '\tvirtual void anx_v%03d_%s() __asm__("%s");' % (slot, mname(sig), sym)
    k = KNOWN.get(sig)
    if sig == '___cxa_pure_virtual' and pure and cls == 'IO80211InfraInterface':
        # slot 477: setMacAddress(mloAddrArray&) (01-linking §5); the table names it only as pure
        return '\tvirtual IOReturn setMacAddress(mloAddrArray &addrs) = 0;   /* slot 477, request 368 */'
    if pure:
        if k:
            ret, nm, ps, c = k
        else:
            ret, nm, ps, c = 'IOReturn', mname(sig), 'void *d', False   # payload type: ours (apple80211_types.h)
        return '\tvirtual %s %s(%s)%s = 0;   /* slot %d%s */' % (ret, nm, ps, ' const' if c else '', slot,
                                                              ', request ' + r['req'] if r['req'] else '')
    label = ' __asm__("%s")' % sym   # always: the spec's symbol, whatever our C++ name mangles to
    if k:
        ret, nm, ps, c = k
        ov = ' override' if sdk_override else ''
        return '\tvirtual %s %s(%s)%s%s%s;   /* slot %d */' % (ret, nm, ps, ' const' if c else '', ov, label, slot)
    if sdk_override:
        raise SystemExit('slot %d %s: overrides an SDK method; add its signature to KNOWN' % (slot, sig))
    return '\tvirtual void anx_v%03d_%s()%s;   /* %s */' % (slot, mname(sig), label, sig)


w('/* Generated by tools/gen_abi.py from the vtable tables in abi/. Do not edit. */')
w('#pragma once')
w('#include "anx_abi_base.h"')
w('')

# ---- controller ---------------------------------------------------------------------------------------------
c = rows('IO80211Controller.vtable.tsv')
assert len(c) == 465, len(c)
w('/* IO80211Controller: %d slots (0-393 IOEthernetController from the SDK, 394-464 new) */' % len(c))
w('class IO80211Controller : public IOEthernetController {')
w('\tOSDeclareAbstractStructors(IO80211Controller)')
w('public:')
for r in c:
    if r['slot'] < 394:
        if r['decl'] == 'IO80211Controller':
            d = decl(r, 'IO80211Controller', True)
            if d: w(d)
    else:
        d = decl(r, 'IO80211Controller', False)
        if d: w(d)
w('\tuint8_t anx_opaque[0x128 - sizeof(IOEthernetController)];   /* base data: opaque (01-linking §2.1) */')
w('};')
w('static_assert(sizeof(IO80211Controller) == 0x128, "IO80211Controller size (01-linking §2)");')
w('')

# ---- interface chain ----------------------------------------------------------------------------------------
it = rows('IO80211InfraProtocol.vtable.tsv')
assert len(it) == 684, len(it)
chain = [  # class, base, first new slot, last new slot, instance size
    ('IOSkywalkInterface', 'IOService', 266, 281, 0xb0),
    ('IOSkywalkNetworkInterface', 'IOSkywalkInterface', 282, 337, 0xe0),
    ('IOSkywalkEthernetInterface', 'IOSkywalkNetworkInterface', 338, 357, 0x120),
    ('IO80211SkywalkInterface', 'IOSkywalkEthernetInterface', 358, 468, 0x128),
    ('IO80211InfraInterface', 'IO80211SkywalkInterface', 469, 477, 0x130),
    ('IO80211InfraProtocol', 'IO80211InfraInterface', 478, 683, 0x130),
]
w('/* The station interface chain: 684 slots. IOService (0-265) comes from the SDK. Slot ranges per class follow the')
w(' * _RESERVED<Class>N padding slots; the split between the three IO80211 classes (no padding) is ours and only')
w(' * cosmetic: super calls always go through IO80211InfraProtocol, whose vtable holds every slot. */')
prev_size = 0
for cls, base, lo, hi, size in chain:
    w('class %s : public %s {' % (cls, base))
    if cls == 'IO80211InfraProtocol':
        w('\tOSDeclareAbstractStructors(IO80211InfraProtocol)')
    w('public:')
    if cls == 'IO80211InfraProtocol':
        # the final overriders, in the IOService range, of the Apple chain: declared here with asm labels
        for r in it:
            if r['slot'] < 266 and r['decl'] not in ('OSObject', 'OSMetaClassBase', 'IORegistryEntry', 'IOService'):
                d = decl(r, cls, True)
                if d: w(d)
    for r in it:
        if lo <= r['slot'] <= hi:
            d = decl(r, cls, False)
            if d: w(d)
    if size != prev_size:
        w('\tuint8_t anx_opaque_%s[0x%x - sizeof(%s)];   /* base data: opaque */' % (cls, size, base))
    w('};')
    prev_size = size
w('static_assert(sizeof(IO80211InfraProtocol) == 0x130, "IO80211InfraProtocol size (01-linking §2)");')
open(os.path.join(out, 'anx_abi_gen.h'), 'w').write('\n'.join(l for l in hdr if l is not None) + '\n')

# ---- request thunks of the station interface -----------------------------------------------------------------
th, tc = [], []
th.append('/* Generated by gen_abi.py: the pure request slots of IO80211InfraProtocol (478-683). Do not edit. */')
th.append('#define ANX_INFRA_PROTOCOL_REQUEST_OVERRIDES \\')
tc.append('/* Generated by gen_abi.py: each pure request slot forwards to handleRequest(). Do not edit. */')
tc.append('#include "AnxStaInterface.h"')
n = 0
for r in it:
    if r['slot'] < 478 or r['sym'] != '___cxa_pure_virtual':
        continue
    m = re.match(r'(get|set) (\d+)\((\w+)\)', r['req'])
    assert m, r
    isset, num = m.group(1) == 'set', int(m.group(2))
    nm = mname(r['sig'])
    th.append('\tIOReturn %s(void *d) override; \\' % nm)
    tc.append('IOReturn AnxStaInterface::%s(void *d) { return handleRequest(%d, %s, %d, d); }' %
              (nm, r['slot'], 'true' if isset else 'false', num))
    n += 1
th.append('\t/* %d request slots */' % n)
open(os.path.join(out, 'anx_infra_thunks.h'), 'w').write('\n'.join(th) + '\n')
open(os.path.join(out, 'anx_infra_thunks.cpp'), 'w').write('\n'.join(tc) + '\n')

print('ok: controller %d slots, interface %d slots, %d request thunks, ' % (len(c), len(it), n))
