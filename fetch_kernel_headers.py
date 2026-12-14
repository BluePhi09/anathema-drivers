#!/usr/bin/env python3
"""Fetch the macOS SDK's Kernel.framework headers from Apple's Command Line Tools package, after showing Apple's
SDK license and getting the user's explicit acceptance, so our kexts build without a Mac (with anathema-kextld).

usage: fetch_kernel_headers.py [--dest DIR] [--full] [--accept-license] [--license-only] [--list] [--payload FILE]

Steps (all from swscan.apple.com / swcdn.apple.com, no login):
  1. the public software update catalog -> the newest "Command Line Tools" product with a CLTools_macOSNMOS_SDK.pkg
  2. its distribution file -> Apple's license (the MACOS SDK AND XCODE AGREEMENT), shown in $PAGER
  3. the user must type AGREE; anything else stops here and nothing else is downloaded
  4. only then the SDK pkg's Payload (~70 MB) -> only MacOSX<ver>.sdk/.../Kernel.framework/Versions/A/Headers,
     or with --full the whole SDK (~1 GB: the frameworks' headers and .tbd stubs that userspace code such as the USB
     installer app builds against with clang and ld64.lld)

DIR (default $WORK/sdk, else ~/m27/sdk) gets MacOSX.sdk/System/Library/Frameworks/Kernel.framework/Headers (the
SDK's own layout, so `portable/xcrun --show-sdk-path` can name DIR/MacOSX.sdk), SDK_VERSION and license/ (the license
text and an acceptance record: product, sha256 of the text, UTC time). Nothing else of the SDK is kept. --accept-license
skips the prompt: pass it only if the user already read and accepted this exact license.
"""
import argparse, datetime, gzip, hashlib, os, plistlib, re, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'r273', 'pipeline'))
import fetch_apple  # noqa: E402
import xar_member  # noqa: E402

SDK_PKG = 'CLTools_macOSNMOS_SDK.pkg'
SDK_FILE = re.compile(r'(?:^|/)SDKs/(MacOSX\d[\d.]*\.sdk)/(.+)$')
MIN_SDK_MAJOR = 27  # the kexts are built for macOS 27; older headers are refused
KHDR = 'System/Library/Frameworks/Kernel.framework/Versions/A/Headers/'


def find_clt():
    raw = fetch_apple.curl(fetch_apple.CATALOGS['public'])
    cat = plistlib.loads(gzip.decompress(raw) if raw[:2] == b'\x1f\x8b' else raw)
    best = None
    for pid, p in cat.get('Products', {}).items():
        pkg = next((x['URL'] for x in p.get('Packages', []) if x.get('URL', '').endswith('/' + SDK_PKG)), None)
        dist = p.get('Distributions', {}).get('English')
        if pkg and dist and (best is None or p.get('PostDate') > best[0]):
            best = (p.get('PostDate'), pid, pkg, dist)
    if not best:
        sys.exit(f'no Command Line Tools product with {SDK_PKG} in Apple\'s catalog')
    return best


def rtf_text(r):
    """plain text of the RTF license in the .dist: enough to read it, not a full RTF reader"""
    # a backslash before a line break is a paragraph break; other line breaks in RTF source mean nothing
    r = re.sub(r'\\\r?\n', '\\\\par ', r)
    r = re.sub(r'\r?\n', '', r)
    r = re.sub(r'\{\\\*\\fldinst\{[^{}]*\}\}', '', r)  # a link's field code; its visible text (\fldrslt) stays
    r = re.sub(r'\\\'([0-9a-fA-F]{2})', lambda m: bytes([int(m.group(1), 16)]).decode('cp1252', 'replace'), r)
    r = re.sub(r'\\u(-?\d+)\??', lambda m: chr(int(m.group(1)) % 65536), r)
    r = re.sub(r'\{\\\*[^{}]*\}', '', r)
    r = re.sub(r'\{\\(fonttbl|colortbl|stylesheet|info)(?:[^{}]|\{[^{}]*\})*\}', '', r)
    r = re.sub(r'\\(par|line)\b ?', '\n', r)
    r = re.sub(r'\\tab\b ?', '\t', r)
    r = re.sub(r'\\[a-zA-Z]+-?\d* ?', '', r)
    r = r.replace('\\{', '{').replace('\\}', '}').replace('\\\\', '\\').replace('{', '').replace('}', '')
    return re.sub(r'\n\s*\n\s*\n+', '\n\n', '\n'.join(s.rstrip() for s in r.split('\n'))).strip() + '\n'


def license_from_dist(dist):
    d = fetch_apple.curl(dist).decode('utf-8', 'replace')
    m = re.search(r'<license[^>]*language="English"[^>]*>(.*?)</license>', d, re.S) or re.search(r'<license[^>]*>(.*?)</license>', d, re.S)
    if not m:
        sys.exit(f'no license in {dist}')
    body = m.group(1)
    c = re.match(r'\s*<!\[CDATA\[(.*)\]\]>\s*$', body, re.S)
    body = c.group(1) if c else body
    t = re.search(r'<title>([^<]+)</title>', d)
    title = t.group(1) if t else '?'
    loc = re.search(r'"' + re.escape(title) + r'"\s*=\s*"([^"]+)"', d)
    title = loc.group(1) if loc else title
    return rtf_text(body) if body.lstrip().startswith('{\\rtf') else fetch_apple.html_text(body), title


def cpio_entries(data):
    """odc ('070707') cpio with the mode, so symlinks come out as symlinks"""
    i = 0
    while i + 76 <= len(data):
        if data[i:i + 6] != b'070707':
            sys.exit(f'Payload: bad cpio header at {i}')
        mode = int(data[i + 18:i + 24], 8)
        namesize, filesize = int(data[i + 59:i + 65], 8), int(data[i + 65:i + 76], 8)
        name = data[i + 76:i + 76 + namesize - 1].decode('utf-8', 'replace')
        body = i + 76 + namesize
        if name == 'TRAILER!!!':
            return
        yield name, mode, data[body:body + filesize]
        i = body + filesize


def extract_full(o, sdk, files, pid, resolve):
    """the whole SDK into DEST/MacOSX.sdk; symlinks that stay inside it stay symlinks, ones that leave it are refused"""
    root = os.path.join(o.dest, 'MacOSX.sdk')
    shutil.rmtree(root, ignore_errors=True)
    os.makedirs(root)
    nfiles = nlinks = 0
    for rel, (mode, body) in sorted(files.items()):
        if '..' in rel.split('/'):
            sys.exit(f'refusing path {rel}')
        p = os.path.join(root, rel)
        kind = mode & 0o170000
        if kind == 0o040000:
            os.makedirs(p, exist_ok=True)
            continue
        os.makedirs(os.path.dirname(p), exist_ok=True)
        if kind == 0o120000:
            target = body.decode()
            if target.startswith('/') or os.path.normpath(os.path.join(os.path.dirname(rel), target)).startswith('..'):
                sys.exit(f'refusing symlink {rel} -> {target} (leaves the SDK)')
            os.symlink(target, p)
            nlinks += 1
        elif kind == 0o100000:
            with open(p, 'wb') as f:
                f.write(body)
            os.chmod(p, 0o755 if mode & 0o111 else 0o644)
            nfiles += 1
    if not os.path.isdir(os.path.join(root, 'System/Library/Frameworks/Kernel.framework/Headers/IOKit')):
        sys.exit(f'{sdk}: no Kernel.framework headers came out: the SDK layout changed')
    with open(os.path.join(o.dest, 'SDK_VERSION'), 'w') as f:
        f.write(f'{sdk}\n{pid}\nfull\n')
    print(f'{sdk}: {nfiles} files, {nlinks} symlinks (whole SDK) -> {root}', file=sys.stderr)
    print(root)


def main():
    a = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    a.add_argument('--dest', default=os.path.join(os.environ.get('WORK') or os.path.expanduser('~/m27'), 'sdk'))
    a.add_argument('--accept-license', action='store_true')
    a.add_argument('--license-only', action='store_true')
    a.add_argument('--list', action='store_true', help='print the product found and stop')
    a.add_argument('--full', action='store_true', help='keep the whole SDK, not only the kernel headers')
    a.add_argument('--payload', help='use this already downloaded Payload of the SDK pkg (after the license step)')
    o = a.parse_args()
    date, pid, pkg, dist = find_clt()
    text, title = license_from_dist(dist)
    print(f'{title}, Apple product {pid} ({date:%Y-%m-%d})' if hasattr(date, 'strftime') else f'{title}, Apple product {pid}', file=sys.stderr)
    if o.list:
        print(pkg)
        return
    os.makedirs(os.path.join(o.dest, 'license'), exist_ok=True)
    digest = hashlib.sha256(text.encode()).hexdigest()
    lic = os.path.join(o.dest, 'license', f'{pid}-License.txt')
    with open(lic, 'w') as f:
        f.write(text)
    if o.license_only:
        print(lic)
        return
    rec = os.path.join(o.dest, 'license', f'{pid}-accepted.txt')
    earlier = open(rec).read() if os.path.exists(rec) else ''
    if f'sha256 {digest}\n' in earlier:
        when = re.search(r'^accepted (.+)$', earlier, re.M)
        print(f'license {digest[:16]} already accepted ({when.group(1) if when else "?"}, {rec})', file=sys.stderr)
    elif o.accept_license:
        print(f'license {digest[:16]} accepted with --accept-license', file=sys.stderr)
    else:
        if not sys.stdin.isatty():
            sys.exit(f'Apple\'s license must be accepted interactively (it is in {lic}); run in a terminal, '
                     'or pass --accept-license after reading it')
        try:
            subprocess.run([os.environ.get('PAGER', 'less'), lic], check=False)
        except FileNotFoundError:
            print(text)
        print(f'\nThat is Apple\'s license for {title} ({lic}).')
        print('Downloading the macOS SDK\'s kernel headers requires that you accept it.')
        if input('Type AGREE to accept it and start the download, anything else to stop: ').strip() != 'AGREE':
            sys.exit('not accepted: nothing was downloaded')
    if f'sha256 {digest}\n' not in earlier:
        with open(rec, 'w') as f:
            f.write(f'product {pid}\ntitle {title}\npackage {SDK_PKG}\nsha256 {digest}\n'
                    f'accepted {datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds")}\n')

    if o.payload:
        with open(o.payload, 'rb') as f:
            data = f.read()
    else:
        off, size, _enc = xar_member.locate(pkg, 'Payload')
        print(f'{SDK_PKG} Payload: {size / 1e6:.1f} MB', file=sys.stderr)
        data = fetch_apple.curl(pkg, '-r', f'{off}-{off + size - 1}')
        if len(data) != size:
            sys.exit('Payload: short download')
    # the headers, and the SDK's usr/include: a few kernel headers (Availability.h, TargetConditionals.h, ...) are
    # symlinks into it, so those come out as the files they name
    sdks = {}
    for name, mode, body in cpio_entries(fetch_apple.pbzx(data)):
        m = SDK_FILE.search(name)
        if m and (o.full or m.group(2).startswith(KHDR) or m.group(2).startswith('usr/include/')):
            sdks.setdefault(m.group(1), {})[m.group(2)] = (mode, body)
    sdks = {k: v for k, v in sdks.items() if any(r.startswith(KHDR) for r in v)}
    if not sdks:
        sys.exit(f'no Kernel.framework headers in {SDK_PKG}')
    sdk = max(sdks, key=lambda s: [int(x) for x in re.findall(r'\d+', s)])
    # no Tahoe (macOS 26) or older inputs: the catalog's newest Command Line Tools must carry a macOS 27 SDK
    major = int(re.search(r'MacOSX(\d+)', sdk).group(1))
    if major < MIN_SDK_MAJOR:
        sys.exit(f'{sdk}: this is not a macOS {MIN_SDK_MAJOR} SDK, so its kernel headers are not used (nothing was written)')
    print(f'SDK chosen: {sdk} (product {pid})', file=sys.stderr)
    files = sdks[sdk]

    def resolve(rel, depth=0):
        """the SDK path a symlink chain ends at, or None if it leaves the SDK or loops"""
        mode, body = files.get(rel, (0, b''))
        if mode & 0o170000 != 0o120000:
            return rel if rel in files else None
        t = body.decode()
        nxt = os.path.normpath(os.path.join(os.path.dirname(rel), t))
        if t.startswith('/') or nxt.startswith('..') or depth > 16:
            return None
        return resolve(nxt, depth + 1)

    if o.full:
        return extract_full(o, sdk, files, pid, resolve)
    fw = os.path.join(o.dest, 'MacOSX.sdk', 'System', 'Library', 'Frameworks', 'Kernel.framework')
    out = os.path.join(fw, 'Headers')
    shutil.rmtree(fw, ignore_errors=True)
    nfiles = nlinks = ncopied = 0
    for srel, (mode, body) in sorted(files.items()):
        if not srel.startswith(KHDR):
            continue
        rel = srel[len(KHDR):]
        if not rel or '..' in rel.split('/'):
            continue
        p = os.path.join(out, rel)
        kind = mode & 0o170000
        if kind == 0o040000:
            os.makedirs(p, exist_ok=True)
            continue
        os.makedirs(os.path.dirname(p), exist_ok=True)
        if kind == 0o120000:
            target = body.decode()
            inside = os.path.normpath(os.path.join(os.path.dirname(rel), target))
            if not target.startswith('/') and not inside.startswith('..'):
                os.symlink(target, p)
                nlinks += 1
                continue
            end = resolve(srel)
            if end is None or files[end][0] & 0o170000 != 0o100000:
                sys.exit(f'refusing symlink {rel} -> {target} (does not end at a file in the SDK)')
            body, kind = files[end][1], 0o100000
            ncopied += 1
        if kind == 0o100000:
            with open(p, 'wb') as f:
                f.write(body)
            os.chmod(p, 0o644)
            nfiles += 1
    if not os.path.isdir(os.path.join(out, 'IOKit')):
        sys.exit(f'{sdk}: no IOKit headers came out ({nfiles} files): the SDK layout changed')
    with open(os.path.join(o.dest, 'SDK_VERSION'), 'w') as f:
        f.write(f'{sdk}\n{pid}\n')
    print(f'{sdk}: {nfiles} headers ({ncopied} from usr/include), {nlinks} symlinks -> {out}', file=sys.stderr)
    print(out)


if __name__ == '__main__':
    main()
