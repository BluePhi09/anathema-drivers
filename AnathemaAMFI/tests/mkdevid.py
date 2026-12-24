#!/usr/bin/env python3
"""Test signatures for devid_test.c: our own throwaway root stands in for Apple's (no Apple certificate here).

usage: mkdevid.py OUTDIR
Writes OUTDIR/roots.der (the anchors the test loads), one OUTDIR/NAME.sig per case (an embedded-signature superblob,
the CodeDirectory the kernel would use named by its offset) and OUTDIR/cases.txt: NAME CD_OFFSET STATUS CATEGORY CS_ADD
TEAM. The certificates are shaped as Apple's are (spec 13, 1.1 and 1.3): leaf + intermediate + root, the Apple policy
extensions under 1.2.840.113635.100, the team id as the leaf's OU. Needs python3 with `cryptography`."""
import datetime, hashlib, os, plistlib, struct, sys
from cryptography import x509
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import ec, padding, rsa
from cryptography.x509.oid import NameOID

OUT = sys.argv[1]
APPLE = "1.2.840.113635.100."
TEAM = "ANXTEAM001"
NOW = datetime.datetime(2024, 1, 1, tzinfo=datetime.timezone.utc)


def key(bits=2048):
    return rsa.generate_private_key(public_exponent=65537, key_size=bits)


def name(cn, ou=None):
    attrs = [x509.NameAttribute(NameOID.COMMON_NAME, cn)]
    if ou:
        attrs.append(x509.NameAttribute(NameOID.ORGANIZATIONAL_UNIT_NAME, ou))
    attrs.append(x509.NameAttribute(NameOID.ORGANIZATION_NAME, "Anathema Test"))
    return x509.Name(attrs)


def cert(subject, subj_key, issuer, issuer_key, ca, apple=(), critical_apple=False, extra=(), alg=hashes.SHA256(),
         path_len=None, cert_sign=True):
    b = (x509.CertificateBuilder().subject_name(subject).issuer_name(issuer).public_key(subj_key.public_key())
         .serial_number(x509.random_serial_number()).not_valid_before(NOW)
         .not_valid_after(NOW + datetime.timedelta(days=3650)))
    b = b.add_extension(x509.BasicConstraints(ca=ca, path_length=path_len if ca else None), critical=True)
    b = b.add_extension(x509.KeyUsage(digital_signature=not ca, content_commitment=False, key_encipherment=False,
                                      data_encipherment=False, key_agreement=False, key_cert_sign=ca and cert_sign,
                                      crl_sign=ca, encipher_only=False, decipher_only=False), critical=True)
    b = b.add_extension(x509.SubjectKeyIdentifier.from_public_key(subj_key.public_key()), critical=False)
    b = b.add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(issuer_key.public_key()), critical=False)
    for arcs in apple:
        b = b.add_extension(x509.UnrecognizedExtension(x509.ObjectIdentifier(APPLE + arcs), b"\x05\x00"),
                            critical=critical_apple)
    for oid, crit in extra:
        b = b.add_extension(x509.UnrecognizedExtension(x509.ObjectIdentifier(oid), b"\x05\x00"), critical=crit)
    return b.sign(issuer_key, alg)


def der(c):
    from cryptography.hazmat.primitives.serialization import Encoding
    return c.public_bytes(Encoding.DER)


# ---------------------------------------------------------------- DER/BER writing
def tlv(tag, body, indefinite=False):
    if indefinite:
        return bytes([tag, 0x80]) + body + b"\0\0"
    n = len(body)
    if n < 0x80:
        return bytes([tag, n]) + body
    b = n.to_bytes((n.bit_length() + 7) // 8, "big")
    return bytes([tag, 0x80 | len(b)]) + b + body


def oid(dotted):
    a = [int(x) for x in dotted.split(".")]
    out = bytes([40 * a[0] + a[1]])
    for v in a[2:]:
        enc = [v & 0x7F]
        v >>= 7
        while v:
            enc.append(0x80 | (v & 0x7F))
            v >>= 7
        out += bytes(reversed(enc))
    return tlv(0x06, out)


SHA = {"sha1": ("1.3.14.3.2.26", hashes.SHA1(), hashlib.sha1), "sha256": ("2.16.840.1.101.3.4.2.1", hashes.SHA256(), hashlib.sha256),
       "sha384": ("2.16.840.1.101.3.4.2.2", hashes.SHA384(), hashlib.sha384)}


def cms(cd0, cds_for_agility, signer_cert, signer_key, chain, digest="sha256", v1=True, v2=True, content_type=True,
        tamper_sig=False):
    """codesign's detached CMS (BER, indefinite outer lengths as Apple's encoder writes them)"""
    d_oid, d_hash, d_fn = SHA[digest]
    alg = tlv(0x30, oid(d_oid) + b"\x05\x00")
    attrs = []
    if content_type:
        attrs.append(tlv(0x30, oid("1.2.840.113549.1.9.3") + tlv(0x31, oid("1.2.840.113549.1.7.1"))))
    attrs.append(tlv(0x30, oid("1.2.840.113549.1.9.4") + tlv(0x31, tlv(0x04, d_fn(cd0).digest()))))
    if v1:
        import base64
        items = "".join("<data>%s</data>" % base64.b64encode(hashlib.new(h, c).digest()[:20]).decode()
                        for c, h in cds_for_agility)
        plist = ('<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0"><dict><key>cdhashes</key><array>%s'
                 '</array></dict></plist>\n' % items).encode()
        attrs.append(tlv(0x30, oid(APPLE + "9.1") + tlv(0x31, tlv(0x04, plist))))
    if v2:
        vals = b"".join(tlv(0x30, oid(SHA[h][0]) + tlv(0x04, hashlib.new(h, c).digest())) for c, h in cds_for_agility)
        attrs.append(tlv(0x30, oid(APPLE + "9.2") + tlv(0x31, vals)))
    attrs.sort(key=lambda a: a)  # DER SET OF order
    signed = tlv(0x31, b"".join(attrs))
    if isinstance(signer_key, ec.EllipticCurvePrivateKey):
        sig = signer_key.sign(signed, ec.ECDSA(d_hash))
    else:
        sig = signer_key.sign(signed, padding.PKCS1v15(), d_hash)
    if tamper_sig:
        sig = bytes([sig[0] ^ 1]) + sig[1:]
    sid = tlv(0x30, der_name(signer_cert.issuer) + tlv(0x02, int_bytes(signer_cert.serial_number)))
    si = tlv(0x30, tlv(0x02, b"\x01") + sid + alg + tlv(0xA0, signed[2 if signed[1] < 0x80 else 2 + (signed[1] & 0x7f):])
             + tlv(0x30, oid("1.2.840.113549.1.1.1") + b"\x05\x00") + tlv(0x04, sig))
    certs = tlv(0xA0, b"".join(der(c) for c in chain), indefinite=True)
    sd = tlv(0x30, tlv(0x02, b"\x01") + tlv(0x31, alg) + tlv(0x30, oid("1.2.840.113549.1.7.1"), indefinite=True) + certs
             + tlv(0x31, si), indefinite=True)
    return tlv(0x30, oid("1.2.840.113549.1.7.2") + tlv(0xA0, sd, indefinite=True), indefinite=True)


def int_bytes(n):
    b = n.to_bytes((n.bit_length() + 8) // 8, "big")
    return b


def der_name(n):
    return n.public_bytes()


# ---------------------------------------------------------------- code signature
def codedirectory(ident, team, hashtype, special, platform=0):
    """a CodeDirectory v0x20400 with no code pages and `special` special-slot hashes (slot 1..n, highest first)"""
    hsize = {1: 20, 2: 32, 4: 48}[hashtype]
    fn = {1: hashlib.sha1, 2: hashlib.sha256, 4: hashlib.sha384}[hashtype]
    nspecial = max(special) if special else 0
    hdr = 0x58
    idb = ident.encode() + b"\0"
    teamb = (team.encode() + b"\0") if team else b""
    ident_off = hdr
    team_off = hdr + len(idb) if team else 0
    hash_off = hdr + len(idb) + len(teamb) + nspecial * hsize
    slots = b""
    for i in range(nspecial, 0, -1):
        slots += fn(special[i]).digest() if i in special else bytes(hsize)
    length = hash_off
    cd = struct.pack(">IIIIIIIIIBBBBI", 0xFADE0C02, length, 0x20400, 0x10000, hash_off, ident_off, nspecial, 0, 0,
                     hsize, hashtype, platform, 12, 0)
    cd += struct.pack(">II", 0, team_off) + bytes(hdr - 0x34)  # scatterOffset, teamOffset, the rest of v0x20400
    return cd + idb + teamb + slots


def blob(magic, body):
    return struct.pack(">II", magic, 8 + len(body)) + body


def der_val(v):
    if v is True or v is False:
        return tlv(0x01, b"\xff" if v else b"\x00")
    if isinstance(v, str):
        return tlv(0x0C, v.encode())
    if isinstance(v, int):
        return tlv(0x02, v.to_bytes((v.bit_length() + 8) // 8, "big", signed=True))
    if isinstance(v, list):
        return tlv(0x30, b"".join(der_val(x) for x in v))
    # keys in order, as codesign writes them: genuine 27.3 kills a program whose dict isn't
    return tlv(0xB0, b"".join(tlv(0x30, tlv(0x0C, k.encode()) + der_val(x)) for k, x in sorted(v.items())))


def der_ents(keys):
    return tlv(0x70, tlv(0x02, b"\x01") + der_val(dict(keys)))


def der_shapes():
    """(name, blob, what a Mac does): OK runs, ENT_FORMAT kills"""
    s = lambda b: tlv(0x0C, b)
    p = lambda k, *v: tlv(0x30, s(k) + b"".join(v))
    t, one, a = tlv(1, b"\xff"), tlv(1, b"\1"), b"com.apple.security."
    N, S = lambda *i: tlv(0xB0, b"".join(i)), lambda *i: tlv(0x31, b"".join(i))
    top = lambda *i, ver=b"\1", tail=b"": tlv(0x70, tlv(2, ver) + N(*i) + tail)
    val = lambda v: top(p(a + b"x", v))
    deep = lambda n, d: d(p(b"a", deep(n - 1, d) if n else t))
    ok = [("prefix_first", top(p(a + b"a", t), p(a + b"ab", t))), ("upper_first", top(p(a + b"B", t), p(a + b"a", t))),
          ("old_unsorted", S(p(a + b"b", one), p(a + b"a", one))), ("nested_unsorted_old", S(p(a + b"x", S(p(b"b", one), p(b"a", one))))),
          ("old_second_dict_behind", S(p(a + b"a", one)) + S(p(b"keychain-access-groups", one))),
          ("true_is_1", val(one)), ("negative", val(tlv(2, b"\xff"))), ("empty_string", val(s(b""))), ("array_of_dict", val(tlv(0x30, N(p(b"a", t))))),
          ("nested_restricted", val(N(p(b"keychain-access-groups", t)))), ("deep_9", val(deep(9, N)))]
    bad = [("unsorted", top(p(a + b"b", t), p(a + b"a", t))), ("prefix_last", top(p(a + b"ab", t), p(a + b"a", t))), ("upper_last", top(p(a + b"a", t), p(a + b"B", t))),
           ("nested_unsorted", val(N(p(b"b", t), p(b"a", t)))), ("nested_twice", val(N(p(b"a", t), p(b"a", t)))),
           ("nested_twice_old", S(p(a + b"x", S(p(b"a", one), p(b"a", one))))), ("three_in_pair", top(p(a + b"x", t, s(b"y")))),
           ("three_in_pair_old", S(p(a + b"x", one, s(b"y")))), ("nested_three_in_pair", val(N(p(b"a", t, t)))), ("one_in_pair", top(p(a + b"x"))),
           ("second_dict_behind", top(p(a + b"a", t), tail=N(p(b"keychain-access-groups", t)))), ("version_2", top(p(a + b"a", t), ver=b"\2")),
           ("long_length", b"\x31\x83\x00\x00" + S(p(a + b"a", one))[1:]), ("indefinite", b"\x31\x80" + p(a + b"a", one) + b"\0\0"),
           ("key_not_utf8string", top(tlv(0x30, tlv(0x16, a + b"a") + t))), ("empty_key", top(p(b"", t))), ("nul_in_key", top(p(a + b"a\0x", t))),
           ("nul_in_string", val(s(b"a\0b"))), ("data", val(tlv(4, b"abc"))), ("date", val(tlv(0x18, b"20200101000000Z"))), ("null", val(tlv(5, b""))),
           ("printable", val(tlv(0x13, b"x"))), ("int_9_bytes", val(tlv(2, b"\1" * 9))), ("int_long", val(tlv(2, b"\0\1"))), ("bool_2_bytes", val(tlv(1, b"\xff\xff"))), ("bool_empty", val(tlv(1, b""))),
           ("array_mixed", val(tlv(0x30, t + s(b"a")))), ("array_cut", val(tlv(0x30, b"\x0c\x05ab"))), ("old_dict_in_new", val(S(p(b"a", t)))),
           ("old_dict_in_array", val(tlv(0x30, S(p(b"a", t))))), ("new_dict_in_old", S(p(a + b"x", N(p(b"a", one))))), ("deep_12", val(deep(12, N))),
           ("deep_12_old", S(p(a + b"x", deep(12, S)))), ("empty_blob", b"")]
    return [(n, d, "OK") for n, d in ok] + [(n, d, "ENT_FORMAT") for n, d in bad]


def der_val_old(v):
    if v is True or v is False:
        return tlv(0x01, b"\x01" if v else b"\x00")
    if isinstance(v, list):
        return tlv(0x30, b"".join(der_val_old(x) for x in v))
    if isinstance(v, dict):
        return tlv(0x31, b"".join(tlv(0x30, tlv(0x0C, k.encode()) + der_val_old(x)) for k, x in v.items()))
    return der_val(v)


def der_ents_old(keys):
    """the layout codesign wrote from mid-2020 on, until 2022 by some: no version, every dict a SET"""
    return der_val_old(dict(keys))


def xml_ents(keys):
    return plistlib.dumps(dict(keys), fmt=plistlib.FMT_XML)


def superblob(chain, signer, skey, team=TEAM, ents=(), two_cds=False, use_alt=False, v1=True, v2=True, tamper_cd=False,
              tamper_sig=False, digest="sha256", empty_cms=False, ident="net.summyt.anathema.devidtest", xml_extra=(),
              xml_raw=None, der_raw=None, extra_slots=(), platform=0):
    slots = []
    special = {}
    if ents:
        xe = blob(0xFADE7171, xml_raw or xml_ents(list(ents) + list(xml_extra)))
        de = blob(0xFADE7172, der_raw if der_raw is not None else der_ents(ents))
        special = {5: xe, 7: de}
        slots += [(5, xe), (7, de)]
    # more entries after the usual ones (a second entitlements slot, ...): not in the CodeDirectory's special slots
    slots += list(extra_slots)
    cd0 = codedirectory(ident, team, 1 if two_cds else 2, special, platform)
    alt = codedirectory(ident, team, 2, special) if two_cds else None
    agility = [(cd0, "sha1" if two_cds else "sha256")] + ([(alt, "sha256")] if alt else [])
    if empty_cms:
        c = b""
    else:
        c = cms(cd0, agility, signer, skey, chain, digest=digest, v1=v1, v2=v2, tamper_sig=tamper_sig)
    if tamper_cd:
        cd0 = cd0[:-1] + bytes([cd0[-1] ^ 1])
    entries = [(0, cd0)] + slots + ([(0x1000, alt)] if alt else []) + [(0x10000, blob(0xFADE0B01, c))]
    hdr = 12 + 8 * len(entries)
    out, index, off = b"", b"", hdr
    cd_at = None
    for t, b in entries:
        index += struct.pack(">II", t, off)
        if (t == 0 and not use_alt) or (t == 0x1000 and use_alt):
            cd_at = off
        out += b
        off += len(b)
    return struct.pack(">III", 0xFADE0CC0, hdr + len(out), len(entries)) + index + out, cd_at


# ---------------------------------------------------------------- provisioning profiles (spec 15, 1.4-1.5)
def utctime(t):
    return tlv(0x17, t.strftime("%y%m%d%H%M%SZ").encode())


def profile(plist, signer, skey, chain, signed_at, tamper_sig=False, tamper_content=False, signing_time=True):
    """a profile as spec 15 describes it: DER SignedData, the plist attached, one signer with signingTime"""
    content = plistlib.dumps(plist, fmt=plistlib.FMT_XML)
    alg = tlv(0x30, oid("2.16.840.1.101.3.4.2.1") + b"\x05\x00")
    attrs = [tlv(0x30, oid("1.2.840.113549.1.9.3") + tlv(0x31, oid("1.2.840.113549.1.7.1"))),
             tlv(0x30, oid("1.2.840.113549.1.9.4") + tlv(0x31, tlv(0x04, hashlib.sha256(content).digest())))]
    if signing_time:
        attrs.append(tlv(0x30, oid("1.2.840.113549.1.9.5") + tlv(0x31, utctime(signed_at))))
    attrs.sort()
    signed = tlv(0x31, b"".join(attrs))
    sig = skey.sign(signed, padding.PKCS1v15(), hashes.SHA256())
    if tamper_sig:
        sig = bytes([sig[0] ^ 1]) + sig[1:]
    if tamper_content:
        content = content.replace(b"<true/>", b"<false/>", 1)
    sid = tlv(0x30, der_name(signer.issuer) + tlv(0x02, int_bytes(signer.serial_number)))
    hdr = 2 if signed[1] < 0x80 else 2 + (signed[1] & 0x7F)
    si = tlv(0x30, tlv(0x02, b"\x01") + sid + alg + tlv(0xA0, signed[hdr:])
             + tlv(0x30, oid("1.2.840.113549.1.1.1") + b"\x05\x00") + tlv(0x04, sig))
    sd = tlv(0x30, tlv(0x02, b"\x01") + tlv(0x31, alg) + tlv(0x30, oid("1.2.840.113549.1.7.1") + tlv(0xA0, tlv(0x04, content)))
             + tlv(0xA0, b"".join(der(c) for c in chain)) + tlv(0x31, si))
    return tlv(0x30, oid("1.2.840.113549.1.7.2") + tlv(0xA0, sd))


def profile_cases(root, rk, root_n, inter, ik, inter_n, wwdr, mk, wwdr_n, leaf, lk, other_root, xk, dev, S, K, R):
    """profiles.txt: NAME SIG PROFILE|- NOW DEVICE|- STATUS REFUSE PROFILE_STATUS CS_ADD KEY|-"""
    D = datetime.timedelta
    pk = key()
    signer = cert(name("Mac OS X Provisioning Profile Signing"), pk, wwdr_n, mk, False, apple=["4.11"], critical_apple=True)
    signer_nomark = cert(name("Mac OS X Provisioning Profile Signing"), pk, wwdr_n, mk, False)
    devca_signer = cert(name("Mac OS X Provisioning Profile Signing"), pk, inter_n, ik, False, apple=["4.11"])
    wwdr_untrusted = cert(wwdr_n, mk, root_n, xk, True, apple=["6.2.1"])
    leaf2 = cert(name("Developer ID Application: Anathema Test (%s)" % TEAM, TEAM), key(), inter_n, ik, False,
                 apple=["6.1.13"], critical_apple=True)
    chain = [signer, wwdr, root]
    signed_at = NOW + D(days=30)
    now = NOW + D(days=500)           # 2025-05: inside every certificate's validity
    ff_id = TEAM + ".org.mozilla.firefox"
    good_ents = {"com.apple.application-identifier": ff_id, "com.apple.developer.team-identifier": TEAM,
                 "keychain-access-groups": [TEAM + ".*"], "com.apple.developer.web-browser.public-key-credential": True,
                 "com.apple.developer.icloud-services": "*", "com.apple.developer.icloud-container-identifiers": [],
                 "com.apple.security.application-groups": [TEAM + ".*"], "aps-environment": ["development", "production"],
                 "com.apple.developer.ubiquity-kvstore-identifier": TEAM + ".*", "com.example.custom": True}

    def plist(ents=None, certs=None, exp=NOW + D(days=365 * 18), all_devices=True, devices=None, drop=()):
        p = {"AppIDName": "Test", "ApplicationIdentifierPrefix": [TEAM], "CreationDate": NOW, "Platform": ["OSX"],
             "IsXcodeManaged": False, "DeveloperCertificates": [der(c) for c in (certs or [leaf])],
             "Entitlements": dict(good_ents if ents is None else ents), "Name": "Test Developer ID", "TeamIdentifier": [TEAM],
             "TeamName": "Anathema Test", "TimeToLive": 6570, "UUID": "00000000-0000-4000-8000-000000000001", "Version": 1}
        if exp is not None:
            p["ExpirationDate"] = exp
        if all_devices is not None:
            p["ProvisionsAllDevices"] = all_devices
        if devices is not None:
            p["ProvisionedDevices"] = devices
        for k in drop:
            p.pop(k, None)
        return p

    ff = [("com.apple.application-identifier", ff_id), ("com.apple.developer.web-browser.public-key-credential", True),
          ("com.apple.security.cs.allow-jit", True)]
    V = 0x4200
    sigs = {
        "p_ff": dict(ents=ff),
        "p_ff_old": dict(ents=ff, der_raw=der_ents_old(ff)),
        "p_kc": dict(ents=[("com.apple.application-identifier", ff_id), ("keychain-access-groups", [TEAM + ".a", TEAM + ".b.c"])]),
        "p_kc_nodot": dict(ents=[("com.apple.application-identifier", ff_id), ("keychain-access-groups", [TEAM + "X.a"])]),
        "p_star": dict(ents=[("com.apple.application-identifier", ff_id), ("com.apple.developer.icloud-services", ["CloudKit"])]),
        "p_vs_empty": dict(ents=[("com.apple.application-identifier", ff_id),
                                 ("com.apple.developer.icloud-container-identifiers", ["iCloud.x"])]),
        "p_empty_empty": dict(ents=[("com.apple.application-identifier", ff_id),
                                    ("com.apple.developer.icloud-container-identifiers", [])]),
        "p_str_in_array": dict(ents=[("com.apple.application-identifier", ff_id), ("aps-environment", "production")]),
        "p_custom": dict(ents=[("com.apple.application-identifier", ff_id), ("com.example.custom", True)]),
        "p_custom_false": dict(ents=[("com.apple.application-identifier", ff_id), ("com.example.custom", False)]),
        "p_soft": dict(ents=[("com.apple.application-identifier", ff_id),
                             ("com.apple.security.application-groups", [TEAM + ".group"])]),
        "p_platform": dict(ents=[("com.apple.application-identifier", ff_id), ("com.apple.private.tcc.allow", ["x"])]),
        "p_xml_extra": dict(ents=[("com.apple.application-identifier", ff_id)], xml_extra=[("com.example.custom", True)]),
        # the key once more, with a value the profile does not allow, behind the one it allows: every entry is judged
        "p_custom_twice": dict(ents=[("com.apple.application-identifier", ff_id), ("com.example.custom", True)],
                               xml_extra=[("com.example.custom", False)]),
        "p_amp": dict(ents=[("com.apple.application-identifier", TEAM + ".a&b<c")]),
    }
    profs = {
        "good": profile(plist(), signer, pk, chain, signed_at),
        "good_no_root": profile(plist(), signer, pk, [signer, wwdr], signed_at),
        "expired": profile(plist(exp=now - D(days=1)), signer, pk, chain, signed_at),
        "no_expiry": profile(plist(exp=None), signer, pk, chain, signed_at),
        "wrong_leaf": profile(plist(certs=[leaf2]), signer, pk, chain, signed_at),
        "two_leaves": profile(plist(certs=[leaf2, leaf]), signer, pk, chain, signed_at),
        "no_webauthn": profile(plist(ents={k: v for k, v in good_ents.items()
                                           if k != "com.apple.developer.web-browser.public-key-credential"}),
                               signer, pk, chain, signed_at),
        "other_appid": profile(plist(ents=dict(good_ents, **{"com.apple.application-identifier": TEAM + ".other"})),
                               signer, pk, chain, signed_at),
        "appid_wild": profile(plist(ents=dict(good_ents, **{"com.apple.application-identifier": TEAM + ".*"})),
                              signer, pk, chain, signed_at),
        "no_appid": profile(plist(ents={k: v for k, v in good_ents.items() if k != "com.apple.application-identifier"}),
                            signer, pk, chain, signed_at),
        "platform_listed": profile(plist(ents=dict(good_ents, **{"com.apple.private.tcc.allow": "*"})), signer, pk, chain, signed_at),
        "amp": profile(plist(ents={"com.apple.application-identifier": TEAM + ".a&b<c"}), signer, pk, chain, signed_at),
        "bad_sig": profile(plist(), signer, pk, chain, signed_at, tamper_sig=True),
        "bad_content": profile(plist(), signer, pk, chain, signed_at, tamper_content=True),
        "signer_no_mark": profile(plist(), signer_nomark, pk, [signer_nomark, wwdr, root], signed_at),
        "signer_under_devid_ca": profile(plist(), devca_signer, pk, [devca_signer, inter, root], signed_at),
        "untrusted_root": profile(plist(), signer, pk, [signer, wwdr_untrusted, other_root], signed_at),
        "signed_after_expiry": profile(plist(), signer, pk, chain, NOW + D(days=3650 + 30)),
        "signed_before_issue": profile(plist(), signer, pk, chain, NOW - D(days=30)),
        "device_list": profile(plist(all_devices=None, devices=["ANX-DEVICE-1", "ANX-DEVICE-2"]), signer, pk, chain, signed_at),
        "device_list_empty": profile(plist(all_devices=None, devices=[]), signer, pk, chain, signed_at),
        "not_all_devices": profile(plist(all_devices=False), signer, pk, chain, signed_at),
        "garbage": b"\x30\x03\x02\x01\x01",
    }
    later = NOW + D(days=3650 + 400)  # every certificate has expired by now; the profile itself has not
    cases = [
        # name, code, profile, now, device, status, refuse, profile status, cs_add, key
        ("ff_valid", "p_ff", "good", now, None, "OK", 0, "OK", S | K | V, None),
        ("ff_valid_no_root_in_cms", "p_ff", "good_no_root", now, None, "OK", 0, "OK", S | K | V, None),
        ("ff_no_profile", "p_ff", None, now, None, "ENT_PROFILE", 1, "NONE", 0, "com.apple.developer.web-browser.public-key-credential"),
        ("ff_garbage", "p_ff", "garbage", now, None, "ENT_PROFILE", 1, "CMS", 0, None),
        ("ff_expired", "p_ff", "expired", now, None, "ENT_PROFILE", 1, "EXPIRED", 0, None),
        ("ff_no_expiry", "p_ff", "no_expiry", now, None, "OK", 0, "OK", S | K | V, None),
        ("ff_wrong_leaf", "p_ff", "wrong_leaf", now, None, "ENT_PROFILE", 1, "LEAF", 0, None),
        ("ff_two_leaves", "p_ff", "two_leaves", now, None, "OK", 0, "OK", S | K | V, None),
        ("ff_old_layout", "p_ff_old", "good", now, None, "OK", 0, "OK", S | K | V, None),
        ("ff_old_layout_not_allowed", "p_ff_old", "no_webauthn", now, None, "ENT_PROFILE", 1, "ENTITLEMENT", 0,
         "com.apple.developer.web-browser.public-key-credential"),
        ("ff_not_allowed", "p_ff", "no_webauthn", now, None, "ENT_PROFILE", 1, "ENTITLEMENT", 0,
         "com.apple.developer.web-browser.public-key-credential"),
        ("ff_soft_unsatisfied", "p_ff", "other_appid", now, None, "OK", 0, "ENTITLEMENT", S | K, "com.apple.application-identifier"),
        ("ff_appid_wildcard", "p_ff", "appid_wild", now, None, "OK", 0, "OK", S | K | V, None),
        ("ff_no_appid", "p_ff", "no_appid", now, None, "ENT_PROFILE", 1, "NO_APPID", 0, None),
        ("ff_bad_signature", "p_ff", "bad_sig", now, None, "ENT_PROFILE", 1, "SIGNATURE", 0, None),
        ("ff_bad_content", "p_ff", "bad_content", now, None, "ENT_PROFILE", 1, "CMS", 0, None),
        ("ff_signer_no_marker", "p_ff", "signer_no_mark", now, None, "ENT_PROFILE", 1, "CHAIN", 0, None),
        ("ff_signer_under_devid_ca", "p_ff", "signer_under_devid_ca", now, None, "ENT_PROFILE", 1, "CHAIN", 0, None),
        ("ff_untrusted_root", "p_ff", "untrusted_root", now, None, "ENT_PROFILE", 1, "CHAIN", 0, None),
        ("ff_signed_after_expiry", "p_ff", "signed_after_expiry", now, None, "ENT_PROFILE", 1, "TIME", 0, None),
        ("ff_signed_before_issue", "p_ff", "signed_before_issue", now, None, "ENT_PROFILE", 1, "TIME", 0, None),
        ("ff_chain_judged_at_signing", "p_ff", "good", later, None, "OK", 0, "OK", S | K | V, None),
        ("ff_device_listed", "p_ff", "device_list", now, "ANX-DEVICE-2", "OK", 0, "OK", S | K | V, None),
        ("ff_device_not_listed", "p_ff", "device_list", now, "ANX-DEVICE-3", "ENT_PROFILE", 1, "DEVICE", 0, None),
        ("ff_device_unknown", "p_ff", "device_list", now, None, "ENT_PROFILE", 1, "DEVICE", 0, None),
        ("ff_device_list_empty", "p_ff", "device_list_empty", now, None, "ENT_PROFILE", 1, "NO_DEVICES", 0, None),
        ("ff_not_all_devices", "p_ff", "not_all_devices", now, None, "ENT_PROFILE", 1, "NO_DEVICES", 0, None),
        ("kc_team_wildcard", "p_kc", "good", now, None, "OK", 0, "OK", S | K | V, None),
        ("kc_wildcard_needs_dot", "p_kc_nodot", "good", now, None, "ENT_PROFILE", 1, "ENTITLEMENT", 0, "keychain-access-groups"),
        ("star_any_type", "p_star", "good", now, None, "OK", 0, "OK", S | K | V, None),
        ("array_vs_empty", "p_vs_empty", "good", now, None, "ENT_PROFILE", 1, "ENTITLEMENT", 0,
         "com.apple.developer.icloud-container-identifiers"),
        ("empty_vs_empty", "p_empty_empty", "good", now, None, "OK", 0, "OK", S | K | V, None),
        ("string_in_array", "p_str_in_array", "good", now, None, "OK", 0, "OK", S | K | R | V, None),
        ("custom_restricted", "p_custom", "good", now, None, "OK", 0, "OK", S | K | R | V, None),
        ("custom_bool_differs", "p_custom_false", "good", now, None, "ENT_PROFILE", 1, "ENTITLEMENT", 0, "com.example.custom"),
        ("soft_only_no_profile", "p_soft", None, now, None, "OK", 0, "NONE", S | K, None),
        ("soft_only_valid", "p_soft", "good", now, None, "OK", 0, "OK", S | K | V, None),
        ("soft_only_wrong_leaf", "p_soft", "wrong_leaf", now, None, "OK", 0, "LEAF", S | K, None),
        ("platform_key_never", "p_platform", "platform_listed", now, None, "ENT_PLATFORM", 1, "NOT_ASKED", 0, "com.apple.private.tcc.allow"),
        ("xml_only_key_checked", "p_xml_extra", "good", now, None, "OK", 0, "OK", S | K | R | V, None),
        ("xml_only_key_unallowed", "p_xml_extra", "amp", now, None, "ENT_PROFILE", 1, "ENTITLEMENT", 0, "com.example.custom"),
        ("xml_key_twice_second_unallowed", "p_custom_twice", "good", now, None, "ENT_PROFILE", 1, "ENTITLEMENT", 0, "com.example.custom"),
        ("entity_decoded", "p_amp", "amp", now, None, "OK", 0, "OK", S | K | V, None),
    ]
    with open(os.path.join(OUT, "profiles.txt"), "w") as f:
        for nm, code, prof, t, device, st, refuse, pst, add, k in cases:
            if not os.path.exists(os.path.join(OUT, code + ".sig")):
                sb, cd_at = superblob(chain=dev, signer=leaf, skey=lk, **sigs[code])
                with open(os.path.join(OUT, code + ".sig"), "wb") as g:
                    g.write(sb)
                with open(os.path.join(OUT, code + ".at"), "w") as g:
                    g.write("%d\n" % cd_at)
            if prof and not os.path.exists(os.path.join(OUT, prof + ".provisionprofile")):
                with open(os.path.join(OUT, prof + ".provisionprofile"), "wb") as g:
                    g.write(profs[prof])
            f.write("%s %s %s %d %s %s %d %s %#x %s\n" % (nm, code, prof + ".provisionprofile" if prof else "-",
                                                         int(t.timestamp()), device or "-", st, refuse, pst, add, k or "-"))


# What genuine macOS 27.3 (26C62, SIP on) does with an ad-hoc program that claims one key: True = it runs, False = SIGKILL
# at exec (amfid -424, "adhoc signed but contains restricted entitlements"). Asked key by key on 2026-12-24 with a
# program of our own signed there by codesign; the seven marked "own certificate" there also with a self-signed one, with
# the same answers. A value of False or an empty array changes nothing: the key decides.
APP, GROUP = "net.anathema.claimtest", "group.net.anathema.claimtest"
GENUINE = [
    ("com.apple.security.get-task-allow", True, True),  # own certificate
    ("com.apple.security.cs.allow-jit", True, True),
    ("com.apple.security.cs.allow-unsigned-executable-memory", True, True),
    ("com.apple.security.cs.disable-library-validation", True, True),
    ("com.apple.security.cs.allow-dyld-environment-variables", True, True),
    ("com.apple.security.cs.debugger", True, True),
    ("com.apple.security.device.camera", True, True),
    ("com.apple.security.device.audio-input", True, True),
    ("com.apple.security.device.usb", True, True),
    ("com.apple.security.network.client", True, True),
    ("com.apple.security.files.user-selected.read-write", True, True),
    ("com.apple.security.automation.apple-events", True, True),
    ("com.apple.security.personal-information.addressbook", True, True),
    ("com.apple.security.hypervisor", True, True),
    ("com.apple.security.virtualization", True, True),
    ("com.apple.security.smartcard", True, True),
    ("com.apple.security.made-up-by-us", True, True),
    ("com.apple.developer.hardened-process", True, True),
    ("com.apple.security.temporary-exception.mach-lookup.global-name", ["net.x"], True),
    ("com.apple.private.signing-identifier", "net.x.y", True),
    ("com.apple.security.application-groups", [GROUP], True),  # own certificate
    ("com.apple.security.application-groups", ["ABCDE12345." + APP], True),
    ("com.apple.application-identifier", APP, True),  # own certificate
    ("com.apple.application-identifier", "ABCDE12345." + APP, True),
    ("com.apple.application-identifier", "com.apple.rapportd", True),
    ("get-task-allow", True, False),  # own certificate; the name iOS uses, macOS has com.apple.security.get-task-allow
    ("application-identifier", APP, False),
    ("keychain-access-groups", [APP], False),  # own certificate
    ("keychain-access-groups", ["ABCDE12345." + APP], False),
    ("keychain-access-groups", [], False),
    ("com.apple.developer.team-identifier", False, False),
    ("com.apple.developer.team-identifier", "ABCDE12345", False),
    ("com.apple.developer.associated-domains", ["webcredentials:example.org"], False),
    ("com.apple.developer.networking.networkextension", ["packet-tunnel-provider"], False),
    ("com.apple.developer.icloud-services", ["CloudKit"], False),
    ("com.apple.developer.endpoint-security.client", True, False),
    ("com.apple.developer.system-extension.install", True, False),
    ("com.apple.developer.driverkit", True, False),
    ("com.apple.developer.usernotifications.critical-alerts", True, False),
    ("com.apple.developer.web-browser.public-key-credential", True, False),
    ("com.apple.developer.applesignin", True, False),
    ("com.apple.developer.made-up-by-us", True, False),  # own certificate
    ("com.apple.vm.networking", True, False),
    ("com.apple.vm.hypervisor", True, False),
    ("com.apple.vm.device-access", True, False),
    ("beta-reports-active", True, False),
    ("aps-connection-initiate", True, False),
    ("task_for_pid-allow", True, False),
    ("com.apple.system-task-ports", True, False),
    ("com.apple.rootless.install", True, False),
    ("com.apple.keystore.device", True, False),
    ("com.apple.private.tcc.allow", True, False),
    ("com.apple.locationd.authorizeapplications", True, False),
    ("platform-application", True, False),
    ("dynamic-codesigning", True, False),
    ("inter-app-audio", True, False),
    ("net.anathema.made-up", True, False),
    ("com.apple.tcc.delegated-services", ["kTCCServiceCamera"], False),
    ("aps-environment", "development", False),
    ("com.apple.developer.aps-environment", "development", False),
]
# killed there too, but under a rule of its own here (no certificate or profile allows them)
PLATFORM_ONLY = ("com.apple.private.", "com.apple.rootless.", "com.apple.system-task-ports", "task_for_pid-allow", "com.apple.keystore.")


def main():
    os.makedirs(OUT, exist_ok=True)
    rk, ik, lk, mk, xk = key(), key(), key(), key(), key()
    root_n = name("Anathema Test Root CA")
    root = cert(root_n, rk, root_n, rk, True, alg=hashes.SHA384())
    inter_n = name("Developer ID Certification Authority")
    inter = cert(inter_n, ik, root_n, rk, True, apple=["6.2.6"], alg=hashes.SHA512())
    leaf = cert(name("Developer ID Application: Anathema Test (%s)" % TEAM, TEAM), lk, inter_n, ik, False,
                apple=["6.1.13"], critical_apple=True)
    wwdr_n = name("Apple Worldwide Developer Relations Certification Authority")
    wwdr = cert(wwdr_n, mk, root_n, rk, True, apple=["6.2.1"], alg=hashes.SHA256())
    mas = cert(name("Apple Mac OS Application Signing", TEAM), lk, wwdr_n, mk, False, apple=["6.1.9"], critical_apple=True)
    # the same names under a root nobody trusts
    other_root = cert(root_n, xk, root_n, xk, True)
    fake_inter = cert(inter_n, ik, root_n, xk, True, apple=["6.2.6"])
    # a Developer ID leaf under the WWDR CA: chain flags 0x20 & WWDR's = 0
    leaf_wwdr = cert(name("Developer ID Application: Anathema Test (%s)" % TEAM, TEAM), lk, wwdr_n, mk, False,
                     apple=["6.1.13"], critical_apple=True)
    self_leaf = cert(name("Developer ID Application: Anathema Test (%s)" % TEAM, TEAM), lk,
                     name("Developer ID Application: Anathema Test (%s)" % TEAM, TEAM), lk, False, apple=["6.1.13"])
    inter_noca = cert(inter_n, ik, root_n, rk, True, apple=["6.2.6"], cert_sign=False)
    leaf_crit = cert(name("Developer ID Application: Anathema Test (%s)" % TEAM, TEAM), lk, inter_n, ik, False,
                     apple=["6.1.13"], critical_apple=True, extra=[("1.3.6.1.4.1.99999.1", True)])
    # a real kind of Developer ID certificate: may sign kexts too, 6.1.18 critical; and one with an Apple extension nobody knows
    dn = name("Developer ID Application: Anathema Test (%s)" % TEAM, TEAM)
    leaf_kext = cert(dn, lk, inter_n, ik, False, apple=["6.1.13"], critical_apple=True,
                     extra=[("1.2.840.113635.100.6.1.33", False), ("1.2.840.113635.100.6.1.18", True)])
    leaf_kext_only = cert(dn, lk, inter_n, ik, False, extra=[("1.2.840.113635.100.6.1.18", True)])
    leaf_apple_crit = cert(dn, lk, inter_n, ik, False, apple=["6.1.13"], critical_apple=True,
                           extra=[("1.2.840.113635.100.6.1.199", True)])
    # Apple's own tools outside the system (Xcode, the Command Line Tools): Software Signing <- Apple Code Signing CA <- root
    code_n = name("Apple Code Signing Certification Authority")
    code_ca = cert(code_n, ik, root_n, rk, True)
    apple_leaf = cert(name("Software Signing"), lk, code_n, ik, False, apple=["6.22"])
    fake_code_ca = cert(code_n, ik, root_n, xk, True)
    eck = ec.generate_private_key(ec.SECP256R1())
    leaf_ec = cert(name("Developer ID Application: Anathema Test (%s)" % TEAM, TEAM), eck, inter_n, ik, False,
                   apple=["6.1.13"], critical_apple=True)
    with open(os.path.join(OUT, "roots.der"), "wb") as f:
        f.write(der(root))

    dev = [leaf, inter, root]
    unres = [("com.apple.security.cs.allow-jit", True), ("com.apple.security.device.camera", True)]
    S, K, R = 0x20000000, 0x200, 0x800
    cases = [
        # name, superblob args, expected status, category, cs_add, team
        ("devid_ok", dict(chain=dev, signer=leaf, skey=lk, ents=unres), "OK", 6, S, TEAM),
        ("devid_no_root_in_cms", dict(chain=[leaf, inter], signer=leaf, skey=lk), "OK", 6, S, TEAM),
        ("devid_sha1_cd_alt_sha256", dict(chain=dev, signer=leaf, skey=lk, two_cds=True, use_alt=True), "OK", 6, S, TEAM),
        ("devid_alt_v1_only", dict(chain=dev, signer=leaf, skey=lk, two_cds=True, use_alt=True, v2=False), "OK", 6, S, TEAM),
        ("devid_alt_v2_only", dict(chain=dev, signer=leaf, skey=lk, two_cds=True, use_alt=True, v1=False), "OK", 6, S, TEAM),
        ("devid_alt_no_agility", dict(chain=dev, signer=leaf, skey=lk, two_cds=True, use_alt=True, v1=False, v2=False),
         "AGILITY", 0, 0, TEAM),
        ("devid_sha384_digest", dict(chain=dev, signer=leaf, skey=lk, digest="sha384"), "OK", 6, S, TEAM),
        ("devid_no_team_in_cd", dict(chain=dev, signer=leaf, skey=lk, team=None), "OK", 6, S, TEAM),
        ("devid_sandbox", dict(chain=dev, signer=leaf, skey=lk, ents=[("com.apple.security.app-sandbox", True)]), "OK", 6,
         S | K, TEAM),
        # get-task-allow is on none of spec 13's unrestricted lists: a profile's business for Developer ID
        ("devid_get_task_allow", dict(chain=dev, signer=leaf, skey=lk, ents=[("get-task-allow", True)]), "ENT_PROFILE", 0, 0, TEAM),
        ("mas_get_task_allow", dict(chain=[mas, wwdr, root], signer=mas, skey=lk, ents=[("get-task-allow", True)]), "OK", 4,
         S | K | R | 4, TEAM),
        ("wrong_intermediate", dict(chain=[leaf, fake_inter, other_root], signer=leaf, skey=lk), "LINK", 0, 0, TEAM),
        ("intermediate_not_devid", dict(chain=[leaf_wwdr, wwdr, root], signer=leaf_wwdr, skey=lk), "POLICY", 0, 0, TEAM),
        ("intermediate_no_certsign", dict(chain=[leaf, inter_noca, root], signer=leaf, skey=lk), "CA", 0, 0, TEAM),
        ("self_signed_leaf", dict(chain=[self_leaf], signer=self_leaf, skey=lk), "CHAIN", 0, 0, TEAM),
        ("leaf_under_root", dict(chain=[cert(name("Developer ID Application: X", TEAM), lk, root_n, rk, False,
                                             apple=["6.1.13"]), root],
                                 signer=None, skey=lk), "CHAIN", 0, 0, TEAM),
        ("unknown_critical_ext", dict(chain=[leaf_crit, inter, root], signer=leaf_crit, skey=lk), "EXTENSION", 0, 0, TEAM),
        ("devid_kext_leaf", dict(chain=[leaf_kext, inter, root], signer=leaf_kext, skey=lk), "OK", 6, S, TEAM),
        ("kext_marker_alone", dict(chain=[leaf_kext_only, inter, root], signer=leaf_kext_only, skey=lk), "POLICY", 0, 0, TEAM),
        ("unknown_critical_apple_ext", dict(chain=[leaf_apple_crit, inter, root], signer=leaf_apple_crit, skey=lk), "EXTENSION", 0, 0, TEAM),
        ("ec_leaf", dict(chain=[leaf_ec, inter, root], signer=leaf_ec, skey=eck), "ALGORITHM", 0, 0, TEAM),
        ("tampered_cd", dict(chain=dev, signer=leaf, skey=lk, tamper_cd=True), "DIGEST", 0, 0, TEAM),
        ("tampered_cms_signature", dict(chain=dev, signer=leaf, skey=lk, tamper_sig=True), "SIGNATURE", 0, 0, TEAM),
        ("team_mismatch", dict(chain=dev, signer=leaf, skey=lk, team="OTHERTEAM1"), "TEAM", 0, 0, TEAM),
        ("adhoc", dict(chain=dev, signer=leaf, skey=lk, empty_cms=True), "NO_CMS", 0, 0, ""),
        ("adhoc_private", dict(chain=dev, signer=leaf, skey=lk, empty_cms=True, ents=unres + [("com.apple.private.tcc.allow", "x")]), "NO_CMS", 0, 0, ""),
        ("adhoc_keychain_groups", dict(chain=dev, signer=leaf, skey=lk, empty_cms=True, ents=unres + [("keychain-access-groups", ["net.x"])]), "NO_CMS", 0, 0, ""),
        ("adhoc_app_identifier", dict(chain=dev, signer=leaf, skey=lk, empty_cms=True, ents=unres + [("com.apple.application-identifier", "com.apple.rapportd")]), "NO_CMS", 0, 0, ""),
        ("self_signed_keychain_groups", dict(chain=[self_leaf], signer=self_leaf, skey=lk, ents=[("keychain-access-groups", ["net.x"])]), "CHAIN", 0, 0, TEAM),
        ("self_signed_debug", dict(chain=[self_leaf], signer=self_leaf, skey=lk, ents=unres + [("com.apple.security.get-task-allow", True)]), "CHAIN", 0, 0, TEAM),
        ("adhoc_unrestricted", dict(chain=dev, signer=leaf, skey=lk, empty_cms=True, ents=unres), "NO_CMS", 0, 0, ""),
        ("devid_restricted", dict(chain=dev, signer=leaf, skey=lk, ents=unres + [("com.apple.developer.web-browser.public-key-credential", True)]),
         "ENT_PROFILE", 0, 0, TEAM),
        ("devid_application_identifier", dict(chain=dev, signer=leaf, skey=lk, ents=[("com.apple.application-identifier", TEAM + ".x")]),
         "ENT_PROFILE", 0, 0, TEAM),
        ("devid_keychain_groups", dict(chain=dev, signer=leaf, skey=lk, ents=[("keychain-access-groups", "OTHER.x")]),
         "ENT_PROFILE", 0, 0, TEAM),
        ("devid_signing_identifier", dict(chain=dev, signer=leaf, skey=lk, ents=unres + [("com.apple.private.signing-identifier", "x")]),
         "OK", 6, S, TEAM),
        ("devid_signing_identifier_longer", dict(chain=dev, signer=leaf, skey=lk, ents=[("com.apple.private.signing-identifier.x", "x")]),
         "ENT_PLATFORM", 0, 0, TEAM),
        ("devid_private", dict(chain=dev, signer=leaf, skey=lk, ents=[("com.apple.private.tcc.allow", "x")]), "ENT_PLATFORM", 0, 0, TEAM),
        ("apple_tool_private", dict(chain=[apple_leaf, code_ca, root], signer=apple_leaf, skey=lk, team=None, ents=[("com.apple.private.cs.debugger", True)]), "KIND", 0, 0, ""),
        ("apple_os_private", dict(chain=[apple_leaf, code_ca, root], signer=apple_leaf, skey=lk, team=None, platform=1, ents=[("com.apple.private.cs.debugger", True)]), "KIND", 0, 0, ""),
        ("apple_tool_other_root", dict(chain=[apple_leaf, fake_code_ca, other_root], signer=apple_leaf, skey=lk, team=None, ents=[("com.apple.private.cs.debugger", True)]), "LINK", 0, 0, ""),
        ("apple_tool_changed", dict(chain=[apple_leaf, code_ca, root], signer=apple_leaf, skey=lk, team=None, tamper_cd=True, ents=[("com.apple.private.cs.debugger", True)]), "DIGEST", 0, 0, ""),
        ("apple_tool_restricted", dict(chain=[apple_leaf, code_ca, root], signer=apple_leaf, skey=lk, team=None, ents=[("keychain-access-groups", "x")]), "KIND", 0, 0, ""),
        ("apple_os_restricted", dict(chain=[apple_leaf, code_ca, root], signer=apple_leaf, skey=lk, team=None, platform=1, ents=[("keychain-access-groups", "x")]), "KIND", 0, 0, ""),
        ("apple_tool_other_root_restricted", dict(chain=[apple_leaf, fake_code_ca, other_root], signer=apple_leaf, skey=lk, team=None, ents=[("keychain-access-groups", "x")]), "LINK", 0, 0, ""),
        ("mas_ok", dict(chain=[mas, wwdr, root], signer=mas, skey=lk, ents=unres), "OK", 4, S, TEAM),
        ("mas_restricted", dict(chain=[mas, wwdr, root], signer=mas, skey=lk,
                                ents=[("com.apple.application-identifier", TEAM + ".x"), ("com.apple.developer.icloud-services", "x"),
                                      ("com.example.other", True)]), "OK", 4, S | K | R, TEAM),
        ("mas_private", dict(chain=[mas, wwdr, root], signer=mas, skey=lk, ents=[("com.apple.rootless.install", True)]),
         "ENT_PLATFORM", 0, 0, TEAM),
    ]
    # a platform-only key only in the XML blob, written the ways a plist parser reads it and a tag scan did not: white
    # space inside the tag, a character reference, a comment holding markup
    head = b'<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0">\n<dict>\n'
    for nm, body in [("xml_key_tag_space", b"<key >com.apple.private.tcc.allow</key ><true/>"),
                     ("xml_key_char_ref", b"<key>com.apple.&#112;rivate.tcc.allow</key><true/>"),
                     ("xml_key_in_comments", b"<!-- x><array> --><key>com.apple.private.tcc.allow</key><true/><!-- x></array> -->")]:
        cases.append((nm, dict(chain=dev, signer=leaf, skey=lk, ents=unres,
                               xml_raw=head + body + b"\n</dict>\n</plist>\n"), "ENT_PLATFORM", 0, 0, TEAM))
    # XML entitlements as other signers write them: a byte order mark, a bare dict without <plist>, the integer limits
    plain = xml_ents(unres)
    bare = plain[plain.index(b"<dict>"):plain.rindex(b"</dict>") + 7]
    for nm, raw, st, cat, add in [("xml_bom", b"\xef\xbb\xbf" + plain, "OK", 6, S), ("xml_bare_dict", bare, "OK", 6, S),
                                  ("xml_bare_dict_private", bare.replace(b"<dict>", b"<dict><key>com.apple.private.tcc.allow</key><true/>"),
                                   "ENT_PLATFORM", 0, 0),
                                  ("xml_int64_min", plain.replace(b"<dict>", b"<dict><key>com.example.n</key><integer>-9223372036854775808</integer>"),
                                   "ENT_PROFILE", 0, 0),
                                  ("xml_int64_over", plain.replace(b"<dict>", b"<dict><key>com.example.n</key><integer>9223372036854775808</integer>"),
                                   "ENT_FORMAT", 0, 0)]:
        cases.append((nm, dict(chain=dev, signer=leaf, skey=lk, ents=unres, xml_raw=raw), st, cat, add, TEAM))
    # the exec hook's entitlement check (anx_ents_check) on every kind of signature: NAME, superblob args,
    # expected status, the key it names ("-": none). Ad hoc first: what an attacker signs himself.
    tcc = ("com.apple.private.tcc.allow", ["kTCCServiceAccessibility"])
    ents_cases = [
        ("e_adhoc_none", dict(empty_cms=True), "OK", "-"),
        ("e_adhoc_sandbox", dict(empty_cms=True, ents=[("com.apple.security.app-sandbox", True)] + unres), "OK", "-"),
        # restricted but not platform-only: the hook refuses them unless a certificate allows them (policy.c)
        ("e_adhoc_developer_key", dict(empty_cms=True, ents=[("com.apple.developer.icloud-services", ["CloudKit"])]), "ENT_PROFILE",
         "com.apple.developer.icloud-services"),
        # the key named is the one that stops it, not the open or soft-restricted one before it
        ("e_adhoc_soft_then_hard", dict(empty_cms=True, ents=unres + [("com.apple.application-identifier", "x"), ("keychain-access-groups", ["x"])]),
         "ENT_PROFILE", "keychain-access-groups"),
        ("e_adhoc_hard_then_platform", dict(empty_cms=True, ents=[("keychain-access-groups", ["x"]), tcc]), "ENT_PLATFORM", tcc[0]),
        ("e_adhoc_hard_der_only", dict(empty_cms=True, ents=unres, der_raw=der_ents(unres + [("keychain-access-groups", ["x"])])),
         "ENT_PROFILE", "keychain-access-groups"),
        # the one private key a Mac lets any program hold; the exact name only
        ("e_adhoc_signing_identifier", dict(empty_cms=True, ents=unres + [("com.apple.private.signing-identifier", "x")]), "OK", "-"),
        ("e_adhoc_signing_identifier_longer", dict(empty_cms=True, ents=[("com.apple.private.signing-identifier.x", "x")]),
         "ENT_PLATFORM", "com.apple.private.signing-identifier.x"),
        ("e_adhoc_tcc", dict(empty_cms=True, ents=unres + [tcc]), "ENT_PLATFORM", tcc[0]),
        ("e_adhoc_rootless", dict(empty_cms=True, ents=[("com.apple.rootless.install", True)]), "ENT_PLATFORM",
         "com.apple.rootless.install"),
        ("e_adhoc_task_ports", dict(empty_cms=True, ents=[("task_for_pid-allow", True)]), "ENT_PLATFORM", "task_for_pid-allow"),
        ("e_adhoc_keybag", dict(empty_cms=True, ents=[("com.apple.keystore.device", True)]), "ENT_PLATFORM",
         "com.apple.keystore.device"),
        # only in the DER blob, which is what csops hands tccd: the XML one is clean
        ("e_adhoc_der_only", dict(empty_cms=True, ents=unres, der_raw=der_ents(unres + [tcc])), "ENT_PLATFORM", tcc[0]),
        # only in the XML blob, hidden from a tag scan
        ("e_adhoc_xml_comment", dict(empty_cms=True, ents=unres, xml_raw=head + b"<!-- x><array> --><key>com.apple.private.tcc.allow</key><true/>\n</dict>\n</plist>\n"),
         "ENT_PLATFORM", tcc[0]),
        # a second XML blob in the same slot (the first is clean): every blob the kernel could take is read
        ("e_adhoc_second_blob", dict(empty_cms=True, ents=unres,
                                     extra_slots=[(5, blob(0xFADE7171, xml_ents(unres + [tcc])))]), "ENT_PLATFORM", tcc[0]),
        ("e_adhoc_bad_der", dict(empty_cms=True, ents=unres, der_raw=b"\x70\x05\x02\x01\x01\xb0"), "ENT_FORMAT", "-"),
        ("e_adhoc_bad_xml", dict(empty_cms=True, ents=unres, xml_raw=b"<plist><dict><key>a</key>"), "ENT_FORMAT", "-"),
        # Developer ID: devid.c lets this one run unverified; the exec hook refuses it first
        ("e_devid_tcc", dict(chain=dev, signer=leaf, skey=lk, ents=[tcc]), "ENT_PLATFORM", tcc[0]),
        ("e_devid_ok", dict(chain=dev, signer=leaf, skey=lk, ents=unres), "OK", "-"),
        ("e_mas_rootless", dict(chain=[mas, wwdr, root], signer=mas, skey=lk, ents=[("com.apple.rootless.install", True)]),
         "ENT_PLATFORM", "com.apple.rootless.install"),
    ]
    # LAYOUTS: the DER blob in the older layout, broken, or missing. Genuine 27.3 answers the same
    # (asked with ad-hoc programs, 2026-12-24) but for e_old_tcc_xml_only: it runs that one, without the key
    o, claims = der_ents_old(unres), unres + [tcc]
    xml_slot, der_slot = lambda e: (5, blob(0xFADE7171, xml_ents(e))), lambda d: (7, blob(0xFADE7172, d))
    xml_twice = lambda e, f: (5, blob(0xFADE7171, xml_ents(e).replace(b"</dict>\n</plist>", xml_ents(f).split(b"<dict>", 1)[1].strip())))
    ents_cases += [
        ("e_old_open", dict(empty_cms=True, ents=unres, der_raw=o), "OK", "-"),
        ("e_old_empty", dict(empty_cms=True, ents=unres, xml_raw=xml_ents([]), der_raw=der_ents_old([])), "OK", "-"),
        ("e_old_trailing", dict(empty_cms=True, ents=unres, der_raw=o + b"\0\0"), "OK", "-"),
        ("e_old_devid", dict(chain=dev, signer=leaf, skey=lk, ents=unres, der_raw=o), "OK", "-"),
        ("e_old_tcc", dict(empty_cms=True, ents=claims, der_raw=der_ents_old(claims)), "ENT_PLATFORM", tcc[0]),
        ("e_old_tcc_der_only", dict(empty_cms=True, ents=unres, der_raw=der_ents_old(claims)), "ENT_PLATFORM", tcc[0]),
        ("e_old_tcc_xml_only", dict(empty_cms=True, ents=claims, der_raw=o), "ENT_PLATFORM", tcc[0]),
        ("e_old_cut", dict(empty_cms=True, ents=unres, der_raw=o[:-3]), "ENT_FORMAT", "-"),
        # today's dict without a version, and the older dict behind one: neither layout
        ("e_bare_new_dict", dict(empty_cms=True, ents=unres, der_raw=der_val(dict(unres))), "ENT_FORMAT", "-"),
        ("e_versioned_old_dict", dict(empty_cms=True, ents=unres, der_raw=tlv(0x70, tlv(2, b"\1") + o)), "ENT_FORMAT", "-"),
        # both layouts in one signature: a Mac runs none of these; each blob is judged here
        ("e_both_layouts", dict(empty_cms=True, ents=unres, extra_slots=[der_slot(o)]), "OK", "-"),
        ("e_both_layouts_tcc", dict(empty_cms=True, ents=unres, extra_slots=[der_slot(der_ents_old(claims))]), "ENT_PLATFORM", tcc[0]),
        # a key twice in the XML copy (KeePassXC 2.5): each entry is judged
        ("e_xml_twice", dict(empty_cms=True, extra_slots=[xml_twice(unres, unres)]), "OK", "-"),
        ("e_der_twice", dict(empty_cms=True, extra_slots=[der_slot(tlv(0x70, tlv(2, b"\1") + tlv(0xB0, 2 * der_val(dict(unres))[2:])))]), "ENT_FORMAT", "-"),
        ("e_der_twice_old", dict(empty_cms=True, extra_slots=[der_slot(tlv(0x31, 2 * o[2:]))]), "ENT_FORMAT", "-"),
        ("e_xml_twice_tcc", dict(empty_cms=True, extra_slots=[xml_twice([(tcc[0], False)], [tcc])]), "ENT_PLATFORM", tcc[0]),
        # what genuine 27.3 answered for blobs codesign doesn't write (asked with ad-hoc programs, 2026-12-24)
        *[("e_der_" + nm, dict(empty_cms=True, extra_slots=[der_slot(d)]), st, "-") for nm, d, st in der_shapes()],
        # one copy alone: XML (signatures before mid-2020), DER in either layout
        ("e_xml_alone", dict(empty_cms=True, extra_slots=[xml_slot(unres)]), "OK", "-"),
        ("e_xml_alone_tcc", dict(empty_cms=True, extra_slots=[xml_slot(claims)]), "ENT_PLATFORM", tcc[0]),
        ("e_der_alone_old", dict(empty_cms=True, extra_slots=[der_slot(o)]), "OK", "-"),
        ("e_der_alone_old_tcc", dict(empty_cms=True, extra_slots=[der_slot(der_ents_old(claims))]), "ENT_PLATFORM", tcc[0]),
        ("e_der_alone_new_tcc", dict(empty_cms=True, extra_slots=[der_slot(der_ents(claims))]), "ENT_PLATFORM", tcc[0]),
    ]
    hard = unres + [("keychain-access-groups", ["x"])]
    ents_cases += [
        ("e_old_hard", dict(empty_cms=True, ents=hard, der_raw=der_ents_old(hard)), "ENT_PROFILE", hard[-1][0]),
        ("e_old_hard_der_only", dict(empty_cms=True, ents=unres, der_raw=der_ents_old(hard)), "ENT_PROFILE", hard[-1][0]),
        ("e_xml_alone_hard", dict(empty_cms=True, extra_slots=[xml_slot(hard)]), "ENT_PROFILE", hard[-1][0]),
        ("e_der_alone_old_hard", dict(empty_cms=True, extra_slots=[der_slot(der_ents_old(hard))]), "ENT_PROFILE", hard[-1][0]),
        ("e_der_alone_new_hard", dict(empty_cms=True, extra_slots=[der_slot(der_ents(hard))]), "ENT_PROFILE", hard[-1][0]),
        # a Mac goes by the DER copy alone and runs these without the key; codesign never writes them
        ("e_old_hard_xml_only", dict(empty_cms=True, ents=hard, der_raw=o), "ENT_PROFILE", hard[-1][0]),
    ]
    for i, (k, v, runs) in enumerate(GENUINE):
        st = "OK" if runs else "ENT_PLATFORM" if k.startswith(PLATFORM_ONLY) else "ENT_PROFILE"
        ents_cases.append(("e_genuine_%d" % i, dict(empty_cms=True, ents=[(k, v)]), st, "-" if runs else k))
    with open(os.path.join(OUT, "ents.txt"), "w") as f:
        for nm, kw, st, k in ents_cases:
            kw.setdefault("chain", dev), kw.setdefault("signer", leaf), kw.setdefault("skey", lk)
            sb, cd_at = superblob(**kw)
            with open(os.path.join(OUT, nm + ".sig"), "wb") as g:
                g.write(sb)
            f.write("%s %s %s\n" % (nm, st, k))
    with open(os.path.join(OUT, "cases.txt"), "w") as f:
        for nm, kw, st, cat, add, team in cases:
            if kw.get("signer") is None:
                kw["signer"] = kw["chain"][0]
            sb, cd_at = superblob(**kw)
            with open(os.path.join(OUT, nm + ".sig"), "wb") as g:
                g.write(sb)
            f.write("%s %d %s %d %#x %s\n" % (nm, cd_at, st, cat, add, team or "-"))
    profile_cases(root, rk, root_n, inter, ik, inter_n, wwdr, mk, wwdr_n, leaf, lk, other_root, xk, dev, S, K, R)


main()
