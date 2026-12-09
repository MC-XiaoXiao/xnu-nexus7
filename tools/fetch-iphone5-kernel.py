#!/usr/bin/env python3
"""Extract the N41 11D257 kernel from Apple's IPSW using HTTP ranges.

Uses only Python's standard library. Optionally unpack with an external
xpwntool; no Apple firmware or external tool binaries belong in this repo.
Public IV/key provenance: The Apple Wiki, Keys:Sochi 11D257 (iPhone5,1).
"""
import argparse
import hashlib
import io
import json
from pathlib import Path
import plistlib
import struct
import subprocess
import urllib.request
import zipfile
import zlib

URL = ('https://secure-appldnld.apple.com/iOS7.1/031-4773.20140627.undN4/'
       'iPhone5,1_7.1.2_11D257_Restore.ipsw')
SIZE = 1363433485
KERNEL_SHA256 = '3fc1e7f780b20c1e734d411276463c174c46627ac6a3b19eaef24ac8614c21e7'
MACHO_SHA256 = '6b45ff035f0ed18f2fe44b942a257359a7773cb7dbf4b432d9b3f2b04c710293'
IV = 'd22ed13be5e76ba1bc6a9b223012da45'
KEY = '900c6e6e517b5f387dad15b48a1ac490329800d363de6aaffda62a4667b24dec'


def fetch(first, last):
    request = urllib.request.Request(URL, headers={'Range': f'bytes={first}-{last}'})
    with urllib.request.urlopen(request, timeout=60) as response:
        if response.status != 206:
            raise ValueError('Apple server did not honor HTTP Range')
        if response.headers.get('Content-Range') != f'bytes {first}-{last}/{SIZE}':
            raise ValueError('Unexpected IPSW Content-Range')
        content = response.read(last-first+2)
    if len(content) != last-first+1:
        raise ValueError('Truncated/oversized HTTP response')
    return content


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--xpwntool', type=Path, help='optional external IMG3/LZSS unpacker')
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    tail = fetch(SIZE-65558, SIZE-1)
    pos = tail.rfind(b'PK\x05\x06')
    if pos < 0:
        raise ValueError('ZIP end record missing')
    e = struct.unpack_from('<4s4H2IH', tail, pos)
    if e[1] or e[2] or e[3] != e[4]:
        raise ValueError('Unsupported multi-volume ZIP')
    cd = fetch(e[6], e[6]+e[5]-1)
    # zipfile parses the central directory only; local headers are fetched below.
    fake = cd + struct.pack('<4s4H2IH', b'PK\x05\x06', 0, 0, e[3], e[4], len(cd), 0, 0)
    archive = zipfile.ZipFile(io.BytesIO(fake))
    names = ('BuildManifest.plist', 'Restore.plist', 'kernelcache.release.n41')
    for name in names:
        entry = archive.getinfo(name)
        if entry.flag_bits & 1 or entry.compress_type not in (0, 8):
            raise ValueError('Unsupported ZIP compression/encryption')
        header = fetch(entry.header_offset, entry.header_offset+29)
        h = struct.unpack('<4s5H3I2H', header)
        if h[0] != b'PK\x03\x04':
            raise ValueError('Bad ZIP local header')
        first = entry.header_offset+30+h[-2]+h[-1]
        content = fetch(first, first+entry.compress_size-1)
        if entry.compress_type == 8:
            content = zlib.decompress(content, -15)
        if len(content) != entry.file_size or zlib.crc32(content) != entry.CRC:
            raise ValueError(f'ZIP size/CRC mismatch: {name}')
        (args.output/name).write_bytes(content)
        print(f'{name}: {len(content)} bytes, ZIP CRC verified')
    kernel = args.output/'kernelcache.release.n41'
    if hashlib.sha256(kernel.read_bytes()).hexdigest() != KERNEL_SHA256:
        raise ValueError('N41 kernel SHA256 mismatch')
    manifest = plistlib.loads((args.output/'BuildManifest.plist').read_bytes())
    if (manifest['ProductVersion'] != '7.1.2' or manifest['ProductBuildVersion'] != '11D257'
            or manifest['SupportedProductTypes'] != ['iPhone5,1']):
        raise ValueError('Wrong product/version/build')
    identities = manifest['BuildIdentities']
    if not all(b['Info']['DeviceClass'] == 'n41ap' and
               b['Manifest']['KernelCache']['Info']['Path'] == kernel.name for b in identities):
        raise ValueError('Wrong board/kernel member')
    report = {'url': URL, 'ipsw_size': SIZE, 'product': 'iPhone5,1', 'board': 'n41ap',
              'version': '7.1.2', 'build': '11D257',
              'method': 'HTTP Range ZIP member extraction; member CRC32 and kernel SHA256 checked'}
    files = list(names)
    if args.xpwntool:
        macho = args.output/'kernel.macho'
        subprocess.run([str(args.xpwntool.resolve()), str(kernel), str(macho),
                        '-iv', IV, '-k', KEY], check=True)
        if hashlib.sha256(macho.read_bytes()).hexdigest() != MACHO_SHA256:
            raise ValueError('Unpacked kernel SHA256 mismatch')
        files.append(macho.name)
        report['kernel_version'] = 'Darwin 14.0.0 xnu-2423.10.71~1 RELEASE_ARM_S5L8950X'
    report['files'] = {n: hashlib.sha256((args.output/n).read_bytes()).hexdigest() for n in files}
    (args.output/'download.json').write_text(json.dumps(report, indent=2)+'\n')


if __name__ == '__main__':
    main()
