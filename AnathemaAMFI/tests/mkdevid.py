#!/usr/bin/env python3
"""Test signatures for devid_test.c: our own throwaway root stands in for Apple's (no Apple certificate here).

usage: mkdevid.py OUTDIR
Writes OUTDIR/roots.der (the anchors the test loads), one OUTDIR/NAME.sig per case (an embedded-signature superblob,
the CodeDirectory the kernel would use named by its offset) and OUTDIR/cases.txt: NAME CD_OFFSET STATUS CATEGORY CS_ADD
TEAM. The certificates are shaped as Apple's are (spec 13, 1.1 and 1.3): leaf + intermediate + root, the Apple policy
extensions under 1.2.840.113635.100, the team id as the leaf's OU. Needs python3 with `cryptography`."""
import datetime, hashlib, os, struct, sys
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
def codedirectory(ident, team, hashtype, special):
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
                     hsize, hashtype, 0, 12, 0)
    cd += struct.pack(">II", 0, team_off) + bytes(hdr - 0x34)  # scatterOffset, teamOffset, the rest of v0x20400
    return cd + idb + teamb + slots


def blob(magic, body):
    return struct.pack(">II", magic, 8 + len(body)) + body


def der_ents(keys):
    items = b""
    for k, v in keys:
        val = tlv(0x01, b"\xff") if v is True else tlv(0x0C, v.encode()) if isinstance(v, str) else tlv(0x01, b"\x00")
        items += tlv(0x30, tlv(0x0C, k.encode()) + val)
    return tlv(0x70, tlv(0x02, b"\x01") + tlv(0xB0, items))


def xml_ents(keys):
    body = "".join("<key>%s</key>%s" % (k, "<true/>" if v is True else "<string>%s</string>" % v if isinstance(v, str)
                                        else "<false/>") for k, v in keys)
    return ('<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0">\n<dict>\n%s\n</dict>\n</plist>\n' % body).encode()


def superblob(chain, signer, skey, team=TEAM, ents=(), two_cds=False, use_alt=False, v1=True, v2=True, tamper_cd=False,
              tamper_sig=False, digest="sha256", empty_cms=False, ident="net.summyt.anathema.devidtest"):
    slots = []
    special = {}
    if ents:
        xe, de = blob(0xFADE7171, xml_ents(ents)), blob(0xFADE7172, der_ents(ents))
        special = {5: xe, 7: de}
        slots += [(5, xe), (7, de)]
    cd0 = codedirectory(ident, team, 1 if two_cds else 2, special)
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
        ("ec_leaf", dict(chain=[leaf_ec, inter, root], signer=leaf_ec, skey=eck), "ALGORITHM", 0, 0, TEAM),
        ("tampered_cd", dict(chain=dev, signer=leaf, skey=lk, tamper_cd=True), "DIGEST", 0, 0, TEAM),
        ("tampered_cms_signature", dict(chain=dev, signer=leaf, skey=lk, tamper_sig=True), "SIGNATURE", 0, 0, TEAM),
        ("team_mismatch", dict(chain=dev, signer=leaf, skey=lk, team="OTHERTEAM1"), "TEAM", 0, 0, TEAM),
        ("adhoc", dict(chain=dev, signer=leaf, skey=lk, empty_cms=True), "NO_CMS", 0, 0, ""),
        ("devid_restricted", dict(chain=dev, signer=leaf, skey=lk, ents=unres + [("com.apple.developer.web-browser.public-key-credential", True)]),
         "ENT_PROFILE", 0, 0, TEAM),
        ("devid_application_identifier", dict(chain=dev, signer=leaf, skey=lk, ents=[("com.apple.application-identifier", TEAM + ".x")]),
         "ENT_PROFILE", 0, 0, TEAM),
        ("devid_keychain_groups", dict(chain=dev, signer=leaf, skey=lk, ents=[("keychain-access-groups", "OTHER.x")]),
         "ENT_PROFILE", 0, 0, TEAM),
        ("devid_private", dict(chain=dev, signer=leaf, skey=lk, ents=[("com.apple.private.tcc.allow", "x")]), "ENT_PLATFORM", 0, 0, TEAM),
        ("mas_ok", dict(chain=[mas, wwdr, root], signer=mas, skey=lk, ents=unres), "OK", 4, S, TEAM),
        ("mas_restricted", dict(chain=[mas, wwdr, root], signer=mas, skey=lk,
                                ents=[("com.apple.application-identifier", TEAM + ".x"), ("com.apple.developer.icloud-services", "x"),
                                      ("com.example.other", True)]), "OK", 4, S | K | R, TEAM),
        ("mas_private", dict(chain=[mas, wwdr, root], signer=mas, skey=lk, ents=[("com.apple.rootless.install", True)]),
         "ENT_PLATFORM", 0, 0, TEAM),
    ]
    with open(os.path.join(OUT, "cases.txt"), "w") as f:
        for nm, kw, st, cat, add, team in cases:
            if kw.get("signer") is None:
                kw["signer"] = kw["chain"][0]
            sb, cd_at = superblob(**kw)
            with open(os.path.join(OUT, nm + ".sig"), "wb") as g:
                g.write(sb)
            f.write("%s %d %s %d %#x %s\n" % (nm, cd_at, st, cat, add, team or "-"))


main()
