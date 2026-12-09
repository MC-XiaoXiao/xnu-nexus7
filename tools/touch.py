#!/usr/bin/env python3
"""Offline touch analysis, checks, kernel and observational payload builds.
Public entry point: tools/run-nexus7.sh touch-{analyze,check,audit,build,probe-build}.
No serial, fastboot, filesystem-image writes, deployment or device execution.
"""
from pathlib import Path
import hashlib
import importlib.util
import json
import os
import struct
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/touch'
APPLE = ROOT / 'xnu/iokit/Drivers/KernelBuiltIn/ARM/AppleHIDTouch'
TEGRA = ROOT / 'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30'


def run(*args, **kwargs):
    return subprocess.run([str(a) for a in args], check=True, **kwargs)


def analyze():
    # Reuse the pinned iOS6 reference parser; production contains no firmware code.
    sys.path.insert(0, str(ROOT / 'tools'))
    import usb
    kernel, bundles = usb.reference()
    directory = OUT / 'reference'
    directory.mkdir(parents=True, exist_ok=True)
    selected = {}
    for identifier in ('com.apple.iokit.IOHIDFamily', 'com.apple.driver.AppleMultitouchSPI'):
        bundle = bundles[identifier]
        selected[identifier] = bundle
        data = kernel.read(bundle['_PrelinkExecutableSourceAddr'], bundle['_PrelinkExecutableSize'])
        (directory / (bundle['CFBundleExecutable'] + '.macho')).write_bytes(data)
    # Layout proven from the original Event object methods in the decrypted cache.
    methods = {
        'event_type_allocation': (0x804fffb4, 0x6e),
        'event_get_length': (0x805012cc, 0x0c),
        'event_recursive_length': (0x805012d8, 0x62),
        'event_read_bytes': (0x80501434, 0x1c),
        'event_append_bytes': (0x8050133c, 0x64),
        'queue_enqueue': (0x805016a8, 0xb0),
        'userclient_start': (0x80502628, 0xa4),
    }
    evidence = {}
    for name, (address, size) in methods.items():
        data = kernel.read(address, size)
        (directory / (name + '.bin')).write_bytes(data)
        evidence[name] = dict(address=hex(address), size=size, sha256=hashlib.sha256(data).hexdigest())
    # Thumb readBytes subtracts 16 from capacity and adds 16 to payload pointer.
    reader = kernel.read(0x80501434, 0x1c)
    assert reader[4:6] == bytes.fromhex('103a') and reader[0x16:0x18] == bytes.fromhex('1031')
    result = dict(reference='iPad2,5 iOS 6.1.3 10B329', kernel_sha256=usb.KERNEL_SHA,
                  frameworks=selected, methods=evidence,
                  abi=dict(queue_prefix=16, digitizer=104, options_offset=16,
                           depth_offset=20, device_id_offset=24, position_offset=32,
                           finger_type=2, hand_type=3, selectors={'open': 0, 'close': 1, 'copyEvent': 2, 'setElementValue': 3}),
                  hardware_run=False, firmware_linked=False)
    (OUT / 'analysis.json').write_text(json.dumps(result, indent=2) + '\n')
    print('PASS: pinned iOS6 IOHIDFamily/AppleMultitouchSPI analysis:', OUT / 'analysis.json')


def check():
    directory = OUT / 'tests'
    directory.mkdir(parents=True, exist_ok=True)
    headers = ('IOKit/IOTypes.h', 'IOKit/IOService.h', 'IOKit/IOWorkLoop.h',
               'IOKit/IOSharedDataQueue.h', 'IOKit/IODataQueueShared.h', 'IOKit/IOUserClient.h',
               'IOKit/IOMemoryDescriptor.h', 'IOKit/IOLib.h', 'IOKit/system.h', 'IOKit/IOReturn.h',
               'mach/mach_time.h', 'libkern/OSAtomic.h', 'libkern/c++/OSObject.h', 'libkern/c++/OSArray.h',
               'libkern/c++/OSNumber.h', 'libkern/c++/OSDictionary.h', 'libkern/c++/OSString.h')
    for name in headers:
        path = directory / 'include' / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('/* Provided by touch-iokit-stubs.h in host tests. */\n')
    compile_flags=[os.environ.get('HOST_CXX', 'clang++'), '-std=gnu++98', '-DKERNEL=1', '-g',
        '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-missing-field-initializers',
        '-Wno-overloaded-virtual', '-Wno-unused-private-field',
        '-Wno-macro-redefined', '-fsanitize=address,undefined', '-fno-sanitize=function',
        '-pthread', '-I' + str(directory / 'include')]
    env = os.environ.copy()
    env['UBSAN_OPTIONS'] = 'halt_on_error=1:print_stacktrace=1'
    env['ASAN_OPTIONS'] = 'detect_leaks=1:halt_on_error=1'
    for fast in (False,True):
        sources=[]
        if fast:sources=['-DTEGRA30_TOUCH_FAST_GPIO=1',ROOT/'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Tegra30TouchGPIO.cpp']
        suffix='-fast-gpio' if fast else ''
        for source,name,args in (('touch.cpp','touch',[directory]),('audio-i2c-gpio.cpp','touch-wire',[])):
            target=directory/(name+suffix)
            run(*compile_flags,*sources,ROOT/'tools/tests'/source,'-o',target)
            run(target,*args,env=env)
    run(sys.executable, ROOT / 'tools/tests/test-device-tree.py')
    spec = importlib.util.spec_from_file_location('touch_dt', ROOT / 'tools/build-device-tree.py')
    dt = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(dt)
    blob = dt.build(ROOT / 'boot/device-tree/nexus7.dts')
    assert b'nvidia,tegra30-elan-touch\0' in blob
    assert b'asus,grouper-elan-ktf3k\0' in blob
    files = (ROOT / 'xnu/iokit/conf/files.arm').read_text()
    for name in ('IOHIDEvent.cpp', 'IOHIDEventService.cpp', 'IOHIDEventServiceQueue.cpp', 'IOHIDEventServiceUserClient.cpp', 'Tegra30Touch.cpp'):
        line = next(line for line in files.splitlines() if '/' + name + ' ' in line)
        assert 'optional iokitcpp apple_hid_touch' in line
        if name == 'Tegra30Touch.cpp':
            assert 'tegra30_touch' in line
    line=next(line for line in files.splitlines() if '/Tegra30TouchGPIO.cpp ' in line)
    assert 'optional iokitcpp tegra30_touch tegra30_touch_fast_gpio' in line
    (OUT / 'checks.json').write_text(json.dumps(dict(hardware_run=False, sanitizer_tests=True,
        device_tree=True, conf_files=True), indent=2) + '\n')
    print('PASS: touch checks completed offline')


def build():
    check()
    env = os.environ.copy()
    env['NEXUS7_OBJROOT'] = env.get('NEXUS7_TOUCH_OBJROOT', str(ROOT / 'build/obj-nexus7-touch'))
    env['NEXUS7_BUILD_ROOT'] = str(OUT / 'kernel')
    env['NEXUS7_UART_PHYS'] = '0x70006000'
    with (OUT / 'kernel-console.log').open('w') as log:
        run(ROOT / 'tools/build-nexus7.sh', env=env, stdout=log, stderr=subprocess.STDOUT)
    target = Path(env['NEXUS7_OBJROOT']) / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7'
    listing = (target / 'link.filelist').read_text()
    for name in ('IOHIDEvent', 'IOHIDEventService', 'IOHIDEventServiceQueue', 'IOHIDEventServiceUserClient', 'Tegra30Touch'):
        assert name + '.cpo' in listing
    configuration_check(Path(env['NEXUS7_OBJROOT']))
    import usb
    image = usb.MachO((OUT / 'kernel/output/mach_kernel').read_bytes())
    assert all(not segment['size'] for segment in image.segments if segment['name'].startswith('__PRELINK_'))
    run(sys.executable, ROOT / 'tools/test-xnu-shim.py', '--kernel', OUT / 'kernel/output/mach_kernel.sys')
    (OUT / 'build.json').write_text(json.dumps(dict(kernel=str(OUT / 'kernel/output/mach_kernel'),
        hardware_run=False, source_apple_hid=True, firmware_linked=False), indent=2) + '\n')
    print('PASS: source-built offline touch kernel:', OUT / 'kernel/output/mach_kernel')


def audit():
    check()
    spec = importlib.util.spec_from_file_location('touch_native', ROOT / 'tools/tests/touch-native.py')
    native = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(native)
    native.verify(ROOT, OUT / 'tests')


def configuration_check(objroot):
    target = objroot / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7'
    original = (target / 'iokit/DEVELOPMENT/config.DEVELOPMENT_ARM').read_text()
    parser = objroot / 'SETUP/config/config'
    cases = {'enabled': (), 'transport_off': ('TEGRA30_TOUCH',),
             'family_off': ('APPLE_HID_TOUCH',), 'all_off': ('APPLE_HID_TOUCH', 'TEGRA30_TOUCH')}
    for name, remove in cases.items():
        directory = OUT / 'conf-tests' / name
        directory.mkdir(parents=True, exist_ok=True)
        text = original
        for option in remove:
            text = re.sub(r'^options\s+' + option + r'\s*\n', '', text, flags=re.M)
        text = re.sub(r'^objectdir\s+"[^"]+"', 'objectdir "' + str(directory) + '"', text, flags=re.M)
        config = directory / 'config.DEVELOPMENT_ARM'
        config.write_text(text)
        run(parser, '-c', ROOT / 'xnu/iokit/conf', config)
        makefile = (directory / 'Makefile').read_text()
        family = 'APPLE_HID_TOUCH' not in remove
        assert ('IOHIDEvent.cpo' in makefile) == family
        assert ('IOHIDEventServiceUserClient.cpo' in makefile) == family
        assert ('Tegra30Touch.cpo' in makefile) == (family and 'TEGRA30_TOUCH' not in remove)
    print('PASS: actual XNU conf parser enables/excludes Apple HID and touch objects')


def probe(kind="touch", output=OUT):
    # A link-only libSystem export image; never installed or bundled as a library.
    import usb
    directory = output / 'probe-link-only'
    directory.mkdir(parents=True, exist_ok=True)
    pack = lambda *v: struct.pack('<' + 'I' * len(v), *v)
    name16 = lambda v: v.encode().ljust(16, b'\0')
    names = ('_dlopen', '_dlsym', '_printf', '_usleep', 'dyld_stub_binder')
    strings, symbols = b'\0', b''
    for i, name in enumerate(names):
        symbols += struct.pack('<IBBHI', len(strings), 15, 1, 0, 0x1000 + i * 4)
        strings += name.encode() + b'\0'
    text = pack(1, 124) + name16('__TEXT') + pack(0, 0x2000, 0, 0x2000, 7, 5, 1, 0)
    text += name16('__text') + name16('__TEXT') + pack(0x1000, len(names) * 4, 0x1000, 2, 0, 0, 0x80000400, 0, 0)
    ident = b'/usr/lib/libSystem.B.dylib\0'
    length = usb.align(24 + len(ident), 4)
    link = pack(1, 56) + name16('__LINKEDIT') + pack(0x2000, 0x1000, 0x2000, 0x1000, 7, 1, 0, 0)
    commands = text + link + pack(13, length, 24, 0, 0, 0) + ident.ljust(length - 24, b'\0')
    commands += pack(2, 24, 0x2000, len(names), 0x2000 + len(symbols), len(strings))
    commands += pack(11, 80, 0, 0, 0, len(names), len(names), 0, *([0] * 12))
    image = (pack(0xfeedface, 12, 9, 6, 5, len(commands), 0x80) + commands).ljust(0x1000, b'\0')
    image += (bytes.fromhex('1eff2fe1') * len(names)).ljust(0x1000, b'\0') + symbols + strings
    (directory / 'libSystem.dylib').write_bytes(image)
    run(os.environ.get('NEXUS7_CLANG', 'clang'), '-target', 'armv7-apple-ios6.0', '-marm', '-Os', '-ffreestanding', '-fno-builtin',
        '-fno-stack-protector', '-Wall', '-Wextra', '-Werror', '-c',
        ROOT / ('tools/payload/nexus7-' + kind + '-probe.c'), '-o', directory / 'probe.o')
    toolchain = Path(os.environ.get('NEXUS7_CCTOOLS', '/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))
    run(toolchain / 'arm-apple-darwin11-ld', '-arch', 'armv7', '-iphoneos_version_min', '6.0',
        *(['-segalign', '0x1000', '-no_encryption'] if kind == 'buttons' else []),
        '-e', '_main', '-o', output / ('nexus7-' + kind + '-probe'), directory / 'probe.o', '-L' + str(directory), '-lSystem')
    macho = usb.MachO((output / ('nexus7-' + kind + '-probe')).read_bytes())
    assert macho.kind == 2
    dependencies = []
    for command, offset, size in macho.commands:
        if command == 12:
            start = offset + struct.unpack_from('<I', macho.data, offset + 8)[0]
            dependencies.append(macho.data[start:macho.data.index(0, start, offset + size)].decode())
    assert dependencies == ['/usr/lib/libSystem.B.dylib']
    (output / 'probe.json').write_text(json.dumps(dict(architecture='ARMv7', ios_min='6.0',
        dependencies=dependencies, installed=False, executed=False, link_stub_deployed=False), indent=2) + '\n')
    print('PASS: observational ' + kind + ' payload built; not installed/executed:', output / ('nexus7-' + kind + '-probe'))


if __name__ == '__main__':
    OUT.mkdir(parents=True, exist_ok=True)
    actions = {'touch-analyze': analyze, 'touch-check': check, 'touch-audit': audit,
               'touch-build': build, 'touch-probe-build': probe}
    if len(sys.argv) != 2 or sys.argv[1] not in actions:
        raise SystemExit('Use tools/run-nexus7.sh touch-{analyze,check,audit,build,probe-build}')
    actions[sys.argv[1]]()
