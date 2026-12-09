#!/usr/bin/env python3
"""Source USB analysis/build/check helpers, invoked only by run-nexus7.sh.
Firmware extraction is optional and exclusively for ABI analysis.
"""
from pathlib import Path
from zipfile import ZipFile
import hashlib
import json
import os
import struct
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/usb'
REF = OUT / 'reference'
KERNEL_SHA = '4d9ee55163f133f53689184d58ec8d9023e61a63a025e60b65e25f552356a828'
PACKED_SHA = '2c272aa108e8ac28a935220ba56ec983cd78e26e7b2f75e575c3892654c8796e'
BUNDLES = ('com.apple.iokit.IOUSBDeviceFamily', 'com.apple.driver.AppleUSBDeviceMux')


def run(*args, **kwargs):
    return subprocess.run([str(a) for a in args], check=True, **kwargs)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def align(value, alignment=4096):
    return (value + alignment - 1) & -alignment


class MachO:
    def __init__(self, data):
        self.data = bytearray(data)
        magic, cpu, subtype, self.kind, count, size, flags = struct.unpack_from('<7I', data)
        assert (magic, cpu, subtype & 0xffffff) == (0xfeedface, 12, 9)
        self.commands, self.segments, self.sections = [], [], []
        cursor = 28
        for _ in range(count):
            cmd, length = struct.unpack_from('<2I', data, cursor)
            assert length >= 8 and cursor + length <= 28 + size
            self.commands.append((cmd, cursor, length))
            if cmd == 1:
                name, address, vsize, offset, fsize, maximum, prot, nsects, segflags = struct.unpack_from('<16s8I', data, cursor + 8)
                assert offset + fsize <= len(data)
                self.segments.append(dict(name=name.rstrip(b'\0').decode(), address=address,
                    vsize=vsize, offset=offset, size=fsize, command=cursor, prot=prot))
                for index in range(nsects):
                    p = cursor + 56 + index * 68
                    sn, sg, a, n, off, al, ro, rn, sf, r1, r2 = struct.unpack_from('<16s16s9I', data, p)
                    self.sections.append(dict(name=sn.rstrip(b'\0').decode(), segment=sg.rstrip(b'\0').decode(),
                        address=a, size=n, offset=off, command=p, flags=sf))
            cursor += length
        assert cursor == 28 + size

    def offset(self, address, size=4):
        for s in self.segments:
            if s['address'] <= address and address + size <= s['address'] + s['size']:
                return s['offset'] + address - s['address']
        raise ValueError('Unmapped file address: %#x' % address)

    def read(self, address, size):
        p = self.offset(address, size)
        return bytes(self.data[p:p + size])

    def word(self, address):
        return struct.unpack('<I', self.read(address, 4))[0]

    def segment(self, name):
        return next(s for s in self.segments if s['name'] == name)

    def symbols(self):
        result = {}
        for cmd, p, length in self.commands:
            if cmd != 2:
                continue
            off, count, strings, stringsize = struct.unpack_from('<4I', self.data, p + 8)
            assert off + count * 12 <= len(self.data) and strings + stringsize <= len(self.data)
            for i in range(count):
                name, typ, sect, desc, value = struct.unpack_from('<IBBHI', self.data, off + 12 * i)
                if not name or typ & 0xe0 or not typ & 0xe:
                    continue
                end = self.data.index(0, strings + name, strings + stringsize)
                text = self.data[strings + name:end].decode()
                result[text] = value | (1 if desc & 8 else 0)
        return result


def prelink_info(kernel):
    s = kernel.segment('__PRELINK_INFO')
    xml = ET.fromstring(kernel.data[s['offset']:s['offset'] + s['size']].rstrip(b'\0'))
    ids = {e.attrib['ID']: e for e in xml.iter() if 'ID' in e.attrib}

    def value(e):
        if 'IDREF' in e.attrib:
            return value(ids[e.attrib['IDREF']])
        if e.tag == 'dict':
            return {e[i].text: value(e[i + 1]) for i in range(0, len(e), 2)}
        if e.tag == 'array':
            return [value(x) for x in e]
        if e.tag == 'integer':
            return int(e.text or '0', 0)
        if e.tag in ('true', 'false'):
            return e.tag == 'true'
        return e.text

    return value(xml)['_PrelinkInfoDictionary']


def reference():
    REF.mkdir(parents=True, exist_ok=True)
    path = REF / 'kernel.p105'
    if not path.exists():
        ipsw = Path(os.environ.get('NEXUS7_USB_IPSW', ROOT.parent / 'firmwares/iPad2,5_6.1.3_10B329_Restore.ipsw'))
        with ZipFile(ipsw) as archive:
            packed = archive.read('kernelcache.release.p105')
        assert sha(packed) == PACKED_SHA, 'Expected iPad2,5 10B329 kernelcache'
        source = REF / 'kernelcache.release.p105'
        source.write_bytes(packed)
        run(os.environ.get('NEXUS7_XPWNTOOL', '/home/xxiao/Projects/Project_5C_6/build/xpwn/ipsw-patch/xpwntool'),
            source, path, '-iv', 'b560ea51f73a12079fc59f7234d3a190',
            '-k', '9f30a312c0568f439a140b19ca3201b33bf2d14fe64b7fc17b67d82f3b7add1d',
            stdout=subprocess.DEVNULL)
    assert sha(path.read_bytes()) == KERNEL_SHA, 'Original USB framework reference changed'
    kernel = MachO(path.read_bytes())
    bundles = {b['CFBundleIdentifier']: b for b in prelink_info(kernel)}
    for ident in (*BUNDLES, 'com.apple.driver.AppleSynopsysOTGDevice'):
        b = bundles[ident]
        content = kernel.read(b['_PrelinkExecutableSourceAddr'], b['_PrelinkExecutableSize'])
        (REF / (b['CFBundleExecutable'] + '.macho')).write_bytes(content)
        (REF / (b['CFBundleExecutable'] + '.json')).write_text(json.dumps(b, indent=2) + '\n')
    return kernel, bundles


def inspect():
    """Read-only controller snapshot through the known FTDI console."""
    import datetime
    import importlib
    import re
    import time
    setup = importlib.import_module('setup-userland')
    directory = OUT / datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ-inspect')
    directory.mkdir(parents=True)
    with (directory / 'serial.log').open('wb') as log:
        console = setup.U.Console(setup.PORT, log)
        try:
            console.connect(interrupt=True)
            while console.read(.15):
                pass
            values = {}
            for address, count in ((0x600060c0, 4), (0x60006484, 2), (0x7d000120, 16),
                                   (0x7d0001b4, 1), (0x7d0001f4, 16), (0x7d000400, 5), (0x7d000800, 16)):
                for attempt in range(3):
                    console.write(b'\r')
                    while console.read(.15):
                        pass
                    for byte in f'md.l {address:x} {count:x}\r'.encode():
                        console.write(bytes((byte,)))
                        time.sleep(.012)
                    received = b''
                    end = time.monotonic() + 5
                    words = {}
                    while time.monotonic() < end:
                        received += console.read(.1)
                        for m in re.finditer(rb'(?m)^([0-9a-fA-F]{8}):((?: [0-9a-fA-F]{8}){1,4})', received):
                            for n, word in enumerate(m[2].split()):
                                words[int(m[1], 16) + n * 4] = int(word, 16)
                        if all(address+n*4 in words for n in range(count)) and setup.U.PROMPT.search(received):
                            break
                    else:
                        continue
                    values.update({hex(address+n*4): hex(words[address+n*4]) for n in range(count)})
                    break
                else:
                    raise RuntimeError('Read-only register snapshot incomplete at ' + hex(address))
            (directory / 'registers.json').write_text(json.dumps(values, indent=2)+'\n')
            print(json.dumps(values, indent=2))
        finally:
            console.close()
    print('Read-only U-Boot USB snapshot:', directory)


def check():
    output = OUT / 'tests'
    output.mkdir(parents=True, exist_ok=True)
    run('clang++', '-std=c++98', '-g', '-Wall', '-Wextra', '-Werror',
        '-fsanitize=address,undefined', ROOT / 'tools/tests/tegra30-usb.cpp', '-o', output / 'protocol')
    run(output / 'protocol')
    # Empty system headers let a host model compile the production services unchanged.
    headers = ('IOKit/IOService.h', 'IOKit/IOBufferMemoryDescriptor.h', 'IOKit/IOUserClient.h',
        'IOKit/IOLib.h', 'IOKit/IOWorkLoop.h', 'IOKit/IOCommandGate.h', 'kern/clock.h',
        'libkern/c++/OSString.h', 'libkern/c++/OSDictionary.h', 'libkern/c++/OSArray.h',
        'libkern/c++/OSData.h', 'libkern/c++/OSNumber.h', 'IOKit/IODeviceTreeSupport.h', 'sys/kpi_socket.h',
        'sys/errno.h', 'sys/uio.h', 'netinet/in.h')
    for header in headers:
        path = output / 'include' / header
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('/* host model */\n')
    for name,trace in (('services',0),('services-trace',1)):
        run('clang++', '-std=c++98', '-g', '-Wall', '-Wextra', '-Werror',
            '-fsanitize=address,undefined', '-DTEGRA30_USB_TRACE='+str(trace),
            '-I' + str(output / 'include'), ROOT / 'tools/tests/usb-services.cpp',
            '-o', output / name)
        run(output / name)
    run(sys.executable, ROOT / 'tools/tests/test-device-tree.py')
    if (OUT / 'device/objects/SETUP/config/config').exists():
        configuration_check(OUT / 'device/objects')
    sys.path.insert(0, str(ROOT / 'tools/gpu'))
    from firmware_board import native_board_profile
    board = (ROOT / 'boot/device-tree/nexus7.dts').read_text()
    assert 'nvidia,tegra30-usb-device' in native_board_profile(board)
    assert 'nvidia,tegra30-usb-device' not in native_board_profile(board, usb=False)
    print('PASS: source USB DMA/control/Mux protocol and native firmware retains its USB node')


def probe():
    # The four-symbol libSystem is strictly a link-time stub; deploy only the executable.
    directory = OUT / 'probe-link-only'
    directory.mkdir(parents=True, exist_ok=True)
    pack = lambda *values: struct.pack('<' + 'I' * len(values), *values)
    name16 = lambda name: name.encode().ljust(16, b'\0')
    names = ['_dlopen', '_dlsym', '_printf', 'dyld_stub_binder']
    strings, symbols = b'\0', b''
    for i, name in enumerate(names):
        symbols += struct.pack('<IBBHI', len(strings), 15, 1, 0, 0x1000 + i * 4)
        strings += name.encode() + b'\0'
    text = pack(1, 124) + name16('__TEXT') + pack(0, 0x2000, 0, 0x2000, 7, 5, 1, 0)
    text += name16('__text') + name16('__TEXT') + pack(0x1000, 16, 0x1000, 2, 0, 0, 0x80000400, 0, 0)
    link = pack(1, 56) + name16('__LINKEDIT') + pack(0x2000, 0x1000, 0x2000, 0x1000, 7, 1, 0, 0)
    install = b'/usr/lib/libSystem.B.dylib\0'
    size = (24 + len(install) + 3) & ~3
    ident = pack(13, size, 24, 0, 0xa90300, 0x10000) + install.ljust(size - 24, b'\0')
    commands = text + link + ident + pack(2, 24, 0x2000, 4, 0x2000 + len(symbols), len(strings))
    commands += pack(11, 80, 0, 0, 0, 4, 4, 0, *([0] * 12))
    stub = (pack(0xfeedface, 12, 9, 6, 5, len(commands), 0x80) + commands).ljust(0x1000, b'\0')
    stub += pack(*([0xe12fff1e] * 4))
    (directory / 'libSystem.dylib').write_bytes(stub.ljust(0x2000, b'\0') + symbols + strings)
    object_path = directory / 'probe.o'
    destination = OUT / 'nexus7-usb-probe'
    run(os.environ.get('NEXUS7_CLANG', 'clang'), '-target', 'armv7-apple-ios6.0', '-marm', '-Os',
        '-ffreestanding', '-fno-builtin', '-fno-stack-protector', '-Wall', '-Wextra', '-Werror',
        '-c', ROOT / 'tools/payload/nexus7-usb-probe.c', '-o', object_path)
    toolchain = Path(os.environ.get('NEXUS7_CCTOOLS', '/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))
    run(toolchain / 'arm-apple-darwin11-ld', '-arch', 'armv7', '-iphoneos_version_min', '6.0',
        '-e', '_main', '-o', destination, object_path, '-L' + str(directory), '-lSystem')
    executable = MachO(destination.read_bytes())
    assert executable.kind == 2
    dependencies = []
    for command, offset, size in executable.commands:
        if command == 12:
            start = offset + struct.unpack_from('<I', executable.data, offset + 8)[0]
            dependencies.append(executable.data[start:executable.data.index(0, start, offset + size)].decode())
    assert dependencies == ['/usr/lib/libSystem.B.dylib']
    (OUT / 'probe.json').write_text(json.dumps(dict(architecture='ARMv7', ios_min='6.0',
        dependencies=dependencies, build_has_device_side_effects=False, link_stub_deployed=False), indent=2)+'\n')
    print('PASS: built ARMv7 iOS6 DeviceLib probe (offline build action):', destination)


def host_check(timeout=30):
    """Require a real iPad descriptor and the expected Mux interface on this host."""
    import datetime
    import time
    end = time.monotonic() + timeout
    while True:
        candidates = []
        for path in Path('/sys/bus/usb/devices').glob('*'):
            def value(name):
                try:
                    return (path / name).read_text().strip()
                except (FileNotFoundError, OSError):
                    return None
            if (value('idVendor'), value('idProduct'), value('product')) != ('05ac', '12a5', 'iPad'):
                continue
            data = {name: value(name) for name in ('idVendor', 'idProduct', 'manufacturer', 'product',
                'serial', 'speed', 'busnum', 'devnum', 'bConfigurationValue')}
            data['sysfs_device'] = str(path)
            data['interfaces'] = []
            for interface in sorted(Path('/sys/bus/usb/devices').glob(path.name + ':*')):
                record = {}
                for name in ('bInterfaceNumber', 'bInterfaceClass', 'bInterfaceSubClass', 'bInterfaceProtocol'):
                    try:
                        record[name] = (interface / name).read_text().strip()
                    except FileNotFoundError:
                        record[name] = None
                data['interfaces'].append(record)
            if data['bConfigurationValue'] == '1' and any(
                    (interface['bInterfaceClass'], interface['bInterfaceSubClass'], interface['bInterfaceProtocol']) == ('ff', 'fe', '02')
                    for interface in data['interfaces']):
                candidates.append(data)
        if candidates:
            break
        if time.monotonic() >= end:
            raise RuntimeError('Host did not enumerate the expected configured 05ac:12a5 iPad; charging alone is insufficient')
        time.sleep(.2)
    report = dict(verified=True, host_observed=True,
        recorded_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(), devices=candidates)
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / 'host-enumeration.json').write_text(json.dumps(report, indent=2)+'\n')
    print(json.dumps(report, indent=2))
    return report


def probe_install():
    import importlib
    setup = importlib.import_module('setup-userland')
    probe()
    destination = '/usr/libexec/nexus7-usb-probe'
    source = OUT / 'nexus7-usb-probe'
    with setup.ums() as partition:
        setup.volume(partition, 'add', source, destination)
        setup.volume(partition, 'chmod', '755', destination)
        setup.volume(partition, 'chown', '0:0', destination)
        assert setup.volume(partition, 'cat', destination) == source.read_bytes()
    (OUT / 'probe-install.json').write_text(json.dumps(dict(path=destination,
        sha256=sha(source.read_bytes())), indent=2) + '\n')


def identity_install():
    """Save the stable identity inputs on the device, restoring its backup first."""
    import importlib
    import plistlib
    sys.path.insert(0, str(ROOT / 'tools/gpu'))
    from firmware_identity import DEVICE_PATH, identity_path, identity, validate
    setup = importlib.import_module('setup-userland')
    path = identity_path()
    with setup.ums() as partition:
        present = setup.volume(partition, 'ls', '/private/var/db').decode()
        if 'nexus7-identity.plist' in present:
            saved = setup.volume(partition, 'cat', DEVICE_PATH)
            value = validate(plistlib.loads(saved))
            if path.exists() and identity() != value:
                raise RuntimeError('Device and host identity differ; preserve the existing device identity')
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(saved)
            os.chmod(path, 0o600)
        else:
            identity()
            setup.volume(partition, 'add', path, DEVICE_PATH)
            setup.volume(partition, 'chmod', '600', DEVICE_PATH)
            setup.volume(partition, 'chown', '0:0', DEVICE_PATH)
        assert setup.volume(partition, 'cat', DEVICE_PATH) == path.read_bytes()
    (OUT / 'identity-install.json').write_text(json.dumps(dict(path=DEVICE_PATH,
        host_backup=str(path), sha256=sha(path.read_bytes()),
        serial=identity()['SerialNumber'], udid=identity()['USBSerialNumber']), indent=2) + '\n')
    print('Persistent device identity verified:', DEVICE_PATH)


def configuration_check(objroot):
    import re
    target = Path(objroot) / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7'
    config = target / 'iokit/DEVELOPMENT/config.DEVELOPMENT_ARM'
    parser = Path(objroot) / 'SETUP/config/config'
    for enabled in (True, False):
        directory = OUT / 'conf-tests' / ('enabled' if enabled else 'disabled')
        directory.mkdir(parents=True, exist_ok=True)
        text = re.sub(r'^options\s+TEGRA30_USB\s*\n', '', config.read_text(), flags=re.M)
        if enabled:
            text += '\noptions TEGRA30_USB\n'
        text = re.sub(r'^objectdir\s+"[^"]+"', 'objectdir "' + str(directory) + '"', text, flags=re.M)
        path = directory / 'config.DEVELOPMENT_ARM'
        path.write_text(text)
        run(parser, '-c', ROOT / 'xnu/iokit/conf', path)
        makefile = (directory / 'Makefile').read_text()
        for name in ('Tegra30USB.cpo', 'USBDeviceFamily.cpo', 'USBDeviceUserClient.cpo', 'USBDeviceMux.cpo'):
            assert (name in makefile) == enabled, name
        flags = ['-DTEGRA30_USB'] if enabled else []
        tables = subprocess.check_output(['clang', '-E', '-P', '-D__arm__', *flags,
            str(ROOT / 'xnu/iokit/KernelConfigTables.cpp')], text=True)
        assert ('nvidia,tegra30-usb-device' in tables) == enabled
    print('PASS: actual kernel conf/files selects all four USB units and matching personality')


def service_check():
    """Query the original lockdownd through the host's existing usbmuxd."""
    import datetime
    import plistlib
    import socket
    import time
    report = host_check()
    serial = report['devices'][0]['serial']
    evidence = dict(serial=serial, verified=False,
        recorded_utc=datetime.datetime.now(datetime.timezone.utc).isoformat())

    def receive(connection, length):
        data = bytearray()
        while len(data) < length:
            part = connection.recv(length - len(data))
            if not part:
                raise RuntimeError('USB service connection closed before its reply')
            data.extend(part)
        return bytes(data)

    def mux_request(connection, message):
        body = plistlib.dumps(dict(message, ClientVersionString='nexus7-usb',
            ProgName='nexus7-usb', kLibUSBMuxVersion=3))
        connection.sendall(struct.pack('<4I', len(body) + 16, 1, 8, 1) + body)
        length, version, kind, tag = struct.unpack('<4I', receive(connection, 16))
        if version != 1 or kind != 8 or length < 16 or length > 1024 * 1024:
            raise RuntimeError('Invalid usbmuxd reply')
        return plistlib.loads(receive(connection, length - 16))

    try:
        with socket.socket(socket.AF_UNIX) as connection:
            connection.settimeout(12)
            connection.connect('/var/run/usbmuxd')
            deadline = time.monotonic() + 30
            target = None
            while target is None:
                devices = mux_request(connection, dict(MessageType='ListDevices'))['DeviceList']
                target = next((item for item in devices if item['Properties']['SerialNumber'] == serial
                    and item['Properties'].get('ConnectionType') == 'USB'), None)
                if target is not None or time.monotonic() >= deadline:
                    break
                time.sleep(.5)
            if target is None:
                raise RuntimeError('Target enumerated in USB but is not available through usbmuxd')
            evidence['device_id'] = target['DeviceID']
            result = mux_request(connection, dict(MessageType='Connect',
                DeviceID=target['DeviceID'], PortNumber=socket.htons(62078)))
            evidence['mux_result'] = result
            if result.get('Number') != 0:
                raise RuntimeError('usbmuxd could not connect to target port 62078')
            body = plistlib.dumps(dict(Request='QueryType', Label='nexus7-usb'))
            connection.sendall(struct.pack('>I', len(body)) + body)
            length, = struct.unpack('>I', receive(connection, 4))
            if not 0 < length <= 1024 * 1024:
                raise RuntimeError('Invalid lockdownd reply length')
            evidence['reply'] = plistlib.loads(receive(connection, length))
            evidence['verified'] = evidence['reply'].get('Type') == 'com.apple.mobile.lockdown'
            if not evidence['verified']:
                raise RuntimeError('Unexpected native lockdownd response')
    except Exception as error:
        evidence['error'] = str(error)
        raise
    finally:
        (OUT / 'host-service.json').write_text(json.dumps(evidence, indent=2) + '\n')
        print(json.dumps(evidence, indent=2))
    return evidence


def ptp_check():
    """Read GetDeviceInfo from original ptpd, claiming only its PTP interface."""
    import ctypes as C
    import ctypes.util
    import datetime
    device = host_check()['devices'][0]
    usb = C.CDLL(ctypes.util.find_library('usb-1.0'))
    pointer = C.c_void_p
    signatures = {
        'libusb_init': (C.c_int, [C.POINTER(pointer)]),
        'libusb_get_device_list': (C.c_ssize_t, [pointer, C.POINTER(C.POINTER(pointer))]),
        'libusb_get_bus_number': (C.c_uint8, [pointer]),
        'libusb_get_device_address': (C.c_uint8, [pointer]),
        'libusb_open': (C.c_int, [pointer, C.POINTER(pointer)]),
        'libusb_claim_interface': (C.c_int, [pointer, C.c_int]),
        'libusb_release_interface': (C.c_int, [pointer, C.c_int]),
        'libusb_bulk_transfer': (C.c_int, [pointer, C.c_ubyte, pointer, C.c_int, C.POINTER(C.c_int), C.c_uint]),
        'libusb_close': (None, [pointer]),
        'libusb_free_device_list': (None, [C.POINTER(pointer), C.c_int]),
        'libusb_exit': (None, [pointer]),
    }
    for name, (result, arguments) in signatures.items():
        function = getattr(usb, name)
        function.restype, function.argtypes = result, arguments
    context, handle = pointer(), pointer()
    devices = C.POINTER(pointer)()
    claimed = False
    evidence = dict(verified=False, serial=device['serial'],
        recorded_utc=datetime.datetime.now(datetime.timezone.utc).isoformat())
    transaction = 0  # Sessionless GetDeviceInfo uses the initial transaction.

    def checked(status):
        if status < 0:
            raise RuntimeError('libusb status ' + str(status))
        return status

    def transfer(endpoint, data):
        buffer = C.create_string_buffer(data)
        length = len(data) if isinstance(data, bytes) else data
        actual = C.c_int()
        status = usb.libusb_bulk_transfer(handle, endpoint, buffer, length, C.byref(actual), 30000)
        evidence.setdefault('transfers', []).append(dict(endpoint=hex(endpoint), requested=length,
            actual=actual.value, status=status))
        checked(status)
        return buffer.raw[:actual.value]

    try:
        checked(usb.libusb_init(C.byref(context)))
        count = checked(usb.libusb_get_device_list(context, C.byref(devices)))
        target = next((devices[i] for i in range(count) if
            usb.libusb_get_bus_number(devices[i]) == int(device['busnum']) and
            usb.libusb_get_device_address(devices[i]) == int(device['devnum'])), None)
        if target is None:
            raise RuntimeError('Target USB address disappeared')
        checked(usb.libusb_open(target, C.byref(handle)))
        checked(usb.libusb_claim_interface(handle, 1))
        claimed = True
        command = struct.pack('<IHHI', 12, 1, 0x1001, transaction)
        if len(transfer(2, command)) != len(command):
            raise RuntimeError('Short PTP command write')
        data = bytearray()
        containers = []
        while not containers or containers[-1]['type'] != 3:
            data.extend(transfer(130, 65536))
            while len(data) >= 12:
                length, kind, code, reply_transaction = struct.unpack_from('<IHHI', data)
                if not 12 <= length <= 65536 or reply_transaction != transaction:
                    raise RuntimeError('Invalid PTP container')
                if len(data) < length:
                    break
                containers.append(dict(length=length, type=kind, code=hex(code), transaction=reply_transaction))
                del data[:length]
        evidence['containers'] = containers
        evidence['verified'] = len(containers) == 2 and containers[0]['type'] == 2 and containers[0]['code'] == '0x1001' and \
            containers[1]['type'] == 3 and containers[1]['code'] == '0x2001'
        if not evidence['verified']:
            raise RuntimeError('ptpd did not return GetDeviceInfo + OK')
    except Exception as error:
        evidence['error'] = str(error)
        raise
    finally:
        if claimed:
            usb.libusb_release_interface(handle, 1)
        if handle:
            usb.libusb_close(handle)
        if devices:
            usb.libusb_free_device_list(devices, 1)
        if context:
            usb.libusb_exit(context)
        (OUT / 'host-ptp.json').write_text(json.dumps(evidence, indent=2) + '\n')
        print(json.dumps(evidence, indent=2))
    return evidence


def idevice_check(pair=True):
    """Pair this USB target, then read its complete native lockdown dictionary."""
    import datetime
    import plistlib
    import time
    serial = host_check()['devices'][0]['serial']
    info = os.environ.get('NEXUS7_IDEVICEINFO', 'ideviceinfo')
    identifier = os.environ.get('NEXUS7_IDEVICE_ID', 'idevice_id')
    pairing = os.environ.get('NEXUS7_IDEVICEPAIR', 'idevicepair')
    report = dict(serial=serial, full_identity_verified=False, pairing_verified=False, paired_now=pair,
        recorded_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(), commands=[])

    def query(program, *arguments):
        start = time.monotonic()
        result = subprocess.run([program, *arguments], capture_output=True, text=True, timeout=45)
        report['commands'].append(dict(program=program, arguments=arguments,
            status=result.returncode, seconds=round(time.monotonic()-start, 3), stderr=result.stderr.strip()))
        if result.returncode:
            raise RuntimeError(' '.join([program, *arguments]) + ': ' + result.stdout + result.stderr)
        return result.stdout.strip()

    try:
        report['tool'] = query(info, '--version')
        deadline = time.monotonic() + 30
        while True:
            report['idevice_id_listed'] = serial in query(identifier, '-l').splitlines()
            if report['idevice_id_listed'] or time.monotonic() >= deadline:
                break
            time.sleep(.5)
        if not report['idevice_id_listed']:
            raise RuntimeError('idevice_id did not list the target device')
        # Query the original MG computation before pairing. ProductType is
        # GetProhibited in a simple iOS6 session and is read after the handshake.
        report['simple_udid'] = query(info, '-s', '-u', serial, '-k', 'UniqueDeviceID')
        if report['simple_udid'] != serial:
            raise RuntimeError('Native UniqueDeviceID differs from the USB serial')
        if pair:
            report['pair'] = query(pairing, '-u', serial, 'pair')
        report['validate'] = query(pairing, '-u', serial, 'validate')
        report['pairing_verified'] = True
        raw = query(info, '-u', serial, '-x')
        values = plistlib.loads(raw.encode())
        (OUT / 'device-info.plist').write_text(raw + '\n')
        keys = ('DeviceClass', 'DeviceName', 'ProductVersion', 'ProductType', 'SerialNumber', 'UniqueDeviceID')
        report['values'] = {key: values.get(key) for key in keys}
        report['full_key_count'] = len(values)
        report['trusted_host_attached'] = values.get('TrustedHostAttached') is True
        report['full_identity_verified'] = (all(report['values'].values()) and
            values['DeviceClass'] == 'iPad' and values['ProductType'] == 'iPad2,5' and
            values['UniqueDeviceID'] == serial and report['trusted_host_attached'])
        current = ROOT / 'build/setup-userland/current-run.json'
        if current.exists():
            directory = Path(json.loads(current.read_text())['directory'])
            boot = directory / 'results.json'
            if boot.exists():
                report['boot_directory'] = str(directory)
                report['kernel_sha256'] = json.loads(boot.read_text())['manifest']['files']['xnu-kernel']['sha256']
        if not report['full_identity_verified']:
            raise RuntimeError('Paired native device information is incomplete')
    except Exception as error:
        report['error'] = str(error)
        raise
    finally:
        (OUT / 'idevice-recognition.json').write_text(json.dumps(report, indent=2) + '\n')
        print(json.dumps(report, indent=2))
    return report


def hardware_test():
    """Verify the RAM-booted candidate and repeat PTP after an idle interval."""
    import datetime
    import re
    import time
    candidate_path = OUT / 'device/candidate.json'
    candidate = json.loads(candidate_path.read_text())
    directory = Path(json.loads((ROOT / 'build/setup-userland/current-run.json').read_text())['directory'])
    boot = json.loads((directory / 'results.json').read_text())
    digest = boot['manifest']['files']['xnu-kernel']['sha256']
    if digest != candidate['kernel_sha256'] or digest != sha((OUT / 'device/bundle/xnu-kernel').read_bytes()):
        raise RuntimeError('Running firmware does not match the USB candidate')
    build_check = json.loads((OUT / 'verification.json').read_text())
    if build_check['kernel_sha256'] != digest or build_check['prelinked_binaries'] != 0:
        raise RuntimeError('Missing matching source-only kernel build verification')
    initial = host_check(int(os.environ.get('NEXUS7_USB_HOST_TIMEOUT', '120')))
    if candidate.get('udid') and initial['devices'][0]['serial'] != candidate['udid']:
        raise RuntimeError('Enumerated USB identity does not match the firmware candidate')
    service = service_check()
    ptp = ptp_check()
    print('Checking PTP again after 35 seconds idle...', flush=True)
    time.sleep(35)
    idle_ptp = ptp_check()
    final = host_check()
    first_device, last_device = initial['devices'][0], final['devices'][0]
    if any(first_device[key] != last_device[key] for key in ('serial', 'busnum', 'devnum')):
        raise RuntimeError('Target re-enumerated during the stability check')
    serial = (directory / 'serial.log').read_text(errors='replace')
    running = serial.split('XNU standalone shim', 1)[-1]
    if 'Reset cause:' in running or 'panic(cpu' in running or re.search(r'ptpd\[\d+\]:[^\n]*usermode data abort', running):
        raise RuntimeError('Firmware reset/panic or ptpd crash during USB validation')
    report = dict(verified=True, kernel_sha256=digest, boot_directory=str(directory),
        recorded_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        host=final, lockdownd=service, ptp=ptp, ptp_after_35_seconds_idle=idle_ptp,
        prelinked_apple_kernel_executables=0, bootloader_flashed=False)
    path = OUT / 'device/hardware-validation.json'
    path.write_text(json.dumps(report, indent=2) + '\n')
    candidate.update(hardware_tested=True, hardware_validation=str(path))
    candidate_path.write_text(json.dumps(candidate, indent=2) + '\n')
    print('PASS: current firmware enumerates as iPad; native lockdownd and ptpd respond, including after idle')
    return report


def device_build():
    """Freeze current UI/audio/battery source with USB enabled in kernel conf."""
    import shutil
    output = OUT / 'device'
    output.mkdir(parents=True, exist_ok=True)
    snapshot = output / 'source'
    if snapshot.exists():
        shutil.rmtree(snapshot)
    snapshot.mkdir()
    for name in ('xnu', 'tools', 'userland', 'boot'):
        shutil.copytree(ROOT / name, snapshot / name, ignore=shutil.ignore_patterns('__pycache__'))
    conf = snapshot / 'xnu/iokit/conf/MASTER.arm.tegra30_nexus7'
    text = conf.read_text()
    if not re_search_option(text, 'TEGRA30_USB'):
        raise RuntimeError('USB device candidate requires options TEGRA30_USB')
    # Preserve the board's IONetworkStack and SDIO Wi-Fi selections.
    if not re_search_option(text, 'TEGRA30_USERLAND'):
        text += '\noptions TEGRA30_USERLAND\n'
    conf.write_text(text)
    env = dict(os.environ, NEXUS7_UART_PHYS='0x70006000',
        NEXUS7_OBJROOT=str(output / 'objects'), NEXUS7_BUILD_ROOT=str(output / 'kernel'),
        NEXUS7_MIG=str(ROOT / 'build/host-mig'),
        NEXUS7_APPLE_DTC=str(ROOT / 'build/apple-dtc/dtc'))
    run(snapshot / 'tools/build-nexus7.sh', env=env)
    target = output / 'objects/DEVELOPMENT_ARM_TEGRA30_NEXUS7'
    configuration_check(output / 'objects')
    linked = (target / 'link.filelist').read_text()
    required = ('Tegra30USB.cpo', 'USBDeviceFamily.cpo', 'USBDeviceUserClient.cpo', 'USBDeviceMux.cpo',
        'Tegra30Graphics.cpo', 'Tegra30MobileFramebuffer.cpo', 'Tegra30LCD.cpo', 'Tegra30Battery.cpo')
    if not all(name in linked for name in required):
        raise RuntimeError('Device kernel omitted USB or current UI/battery source')
    sys.path.insert(0, str(ROOT / 'tools/gpu'))
    from firmware_board import native_board_profile
    from firmware_identity import identity, identity_path
    board = native_board_profile((snapshot / 'boot/device-tree/nexus7.dts').read_text(), usb=True)
    assert 'nvidia,tegra30-usb-device' in board
    profile = output / 'native-firmware.dts'
    profile.write_text(board)
    run(snapshot / 'tools/build-xnu-shim.sh', env=dict(env, SHIM_PLATFORM='nexus7',
        SHIM_UART_PHYS='0x70006000', SHIM_OUT=str(output / 'shim'), SHIM_BOARD=str(profile)))
    shutil.copy2(identity_path(), output / 'identity.plist')
    args = ('-v debug=0x8 keepsyms=1 serial=6 rd=disk0s2 init=/usr/libexec/nexus7-init '
        'nexus7_user_darwin=13 launchctl_enforce_codesign=0 cpus=2 n7g=1 '
        'nexus7_display=0 nexus7_lcd=1 nexus7_lcd_cold=1 nexus7_mobilefb=1 nexus7_setup_trace=0')
    kernel = output / 'kernel/output/mach_kernel'
    run(sys.executable, snapshot / 'tools/package-xnu-boot.py', '--kernel', kernel,
        '--shim', output / 'shim/xnu-shim.bin', '--kernel-uart', 'UARTA', '--memory-mib', '512',
        '--bootargs', args, '--out', output / 'bundle')
    (output / 'candidate.json').write_text(json.dumps(dict(kernel_sha256=sha(kernel.read_bytes()),
        required_objects=required, kernel_conf_sha256=sha(conf.read_bytes()),
        device_tree_sha256=sha(profile.read_bytes()), snapshot=str(snapshot), hardware_tested=False,
        product='iPad', vid='05ac', pid='12a5', serial=identity()['SerialNumber'],
        udid=identity()['USBSerialNumber'], identity_sha256=sha((output / 'identity.plist').read_bytes()),
        boot_bundle=str(output / 'bundle')), indent=2)+'\n')
    print('USB-enabled current firmware candidate:', output / 'bundle')


def re_search_option(text, option):
    import re
    return re.search(r'^options\s+' + re.escape(option) + r'\s*$', text, re.M) is not None


def boot():
    import importlib
    setup = importlib.import_module('setup-userland')
    # Keep verified command readback while reducing the conservative generic
    # console pacing, as the existing audio diagnostics already do.
    audio = importlib.import_module('audio')
    setup.Console = audio.console_class(setup.Console)
    os.environ['NEXUS7_SETUP_BUNDLE'] = str(OUT / 'device/bundle')
    setup.test()


def build():
    # Source firmware build; original binaries remain analysis inputs only.
    check()
    device_build()
    source = OUT / 'device/kernel/output'
    image = MachO((source / 'mach_kernel').read_bytes())
    assert all(not segment['size'] for segment in image.segments if segment['name'].startswith('__PRELINK_')), 'Unexpected prelinked executable'
    run(sys.executable, ROOT / 'tools/test-xnu-shim.py', '--kernel', source / 'mach_kernel.sys')
    (OUT / 'verification.json').write_text(json.dumps(dict(implementation='source',
        kernel_sha256=sha((source / 'mach_kernel').read_bytes()), prelinked_binaries=0,
        hardware_run=False, userland='original iOS6 DeviceLib / ptpd / lockdownd'), indent=2)+'\n')
    probe()
    print('Offline current firmware USB boot bundle:', OUT / 'device/bundle')


if __name__ == '__main__':
    action = sys.argv[1] if len(sys.argv) > 1 else 'usb-check'
    if action == 'usb-analyze':
        original, bundles = reference()
        report = {'firmware': 'iPad2,5 iOS 6.1.3 10B329', 'kernel_sha256': KERNEL_SHA,
            'reference_only': True, 'apple_bundles': {n: bundles[n] for n in BUNDLES}, 'hardware_run': False}
        (OUT / 'analysis.json').write_text(json.dumps(report, indent=2) + '\n')
        print('Original Apple USB framework analysis:', OUT / 'analysis.json')
    elif action == 'usb-host-check':
        host_check(int(os.environ.get('NEXUS7_USB_HOST_TIMEOUT', '30')))
    elif action == 'usb-service-check':
        service_check()
    elif action == 'usb-ptp-check':
        ptp_check()
    elif action == 'usb-test':
        hardware_test()
    elif action == 'usb-idevice-check':
        if sys.argv[2:] not in ([], ['--validate-only']):
            raise SystemExit('usb-idevice-check [--validate-only]')
        idevice_check(pair=not sys.argv[2:])
    elif action == 'usb-device-build':
        device_build()
    elif action == 'usb-boot':
        boot()
    elif action == 'usb-inspect':
        inspect()
    elif action == 'usb-check':
        check()
    elif action == 'usb-probe-build':
        probe()
    elif action == 'usb-probe-install':
        probe_install()
    elif action == 'usb-identity-install':
        identity_install()
    elif action == 'usb-build':
        build()
    else:
        raise SystemExit('Unknown offline USB action: ' + action)
