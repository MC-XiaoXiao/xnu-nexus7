"""Battery offline analysis/check/build helpers. Entry: run-nexus7.sh battery-*.
No device transport, installation, image modification or probe execution.
"""
from pathlib import Path
import hashlib
import importlib.util
import json
import os
import re
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/battery'
TEGRA = ROOT / 'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30'


def run(*args, **kw):
    return subprocess.run([str(a) for a in args], check=True, **kw)


def analyze():
    import usb
    path = ROOT / 'build/ios6-reference/kernel.macho'
    if path.is_file():
        data = path.read_bytes()
        if hashlib.sha256(data).hexdigest() != usb.KERNEL_SHA:
            raise ValueError('Requires original iPad2,5 iOS6.1.3 10B329 reference')
        kernel = usb.MachO(data)
        bundles = {b['CFBundleIdentifier']: b for b in usb.prelink_info(kernel)}
    else:
        kernel, bundles = usb.reference()
    selected = {}
    for identifier in ('com.apple.driver.AppleD1946PMU', 'com.apple.driver.AppleHDQGasGaugeControl'):
        b = bundles[identifier]
        data = kernel.read(b['_PrelinkExecutableSourceAddr'], b['_PrelinkExecutableSize'])
        personalities = {}
        for name, personality in b.get('IOKitPersonalities', {}).items():
            personalities[name] = {k: v for k, v in personality.items() if k != 'battery-data'}
        strings = {}
        for m in re.finditer(rb'[ -~]{5,}\x00', data):
            text = m.group()[:-1].decode()
            if text in ('AppleD1946PMUPowerSource', 'CurrentCapacity', 'MaxCapacity',
                        'Voltage', 'Amperage', 'InstantAmperage', 'Temperature',
                        'DesignCapacity', 'CycleCount', 'FullyCharged', 'IsCharging',
                        'ExternalConnected', 'CapacityEstimated'):
                strings[text] = hex(b['_PrelinkExecutableSourceAddr'] + m.start())
        selected[identifier] = dict(sha256=hashlib.sha256(data).hexdigest(),
            libraries=b.get('OSBundleLibraries'), personalities=personalities, strings=strings)
    symbols = {name: hex(address) for name, address in kernel.symbols().items()
               if name.startswith('__ZN15IOPMPowerSource')}
    for method in ('4initEv', '12updateStatusEv', '18setCurrentCapacityEj', '14setMaxCapacityEj', '11setAmperageEi'):
        if '__ZN15IOPMPowerSource' + method not in symbols:
            raise ValueError('Missing original Apple power source method: ' + method)
    # Original ARMv7 userspace, identified independently from the kernel cache.
    sys.path.insert(0, str(TEGRA / 'Analysis'))
    from apple_graphics import Cache
    cache_path = Path(os.environ.get('NEXUS7_BATTERY_CACHE', ROOT / 'build/gpu-analysis/current-userland/dyld_shared_cache_armv7'))
    cache = Cache(cache_path, 'cdf6ac4682b6d63d3f7845db74cb823ae40002835307e05f2a0ec208a2df4154')
    images = {}
    for i in range(cache.ni):
        va, _, _, name_offset, _ = cache.unpack('<QQQII', cache.io + i * 32)
        name = cache.string(name_offset)
        if 'IOKit.framework/' in name or name.endswith('/UIKit.framework/UIKit'):
            image = cache.image(va, name)
            images['IOKit' if 'IOKit.framework/' in name else 'UIKit'] = image
    io = images['IOKit']['exports']
    required = ('_IOServiceMatching', '_IOServiceGetMatchingService', '_IOObjectConformsTo',
                '_IORegistryEntryCreateCFProperties', '_IOServiceAddMatchingNotification',
                '_IOServiceAddInterestNotification', '_IONotificationPortCreate',
                '_IONotificationPortGetRunLoopSource', '_IOPSCopyPowerSourcesInfo',
                '_IOPSCopyPowerSourcesList', '_IOPSGetPowerSourceDescription',
                '_IOPSNotificationCreateRunLoopSource')
    assert all(name in io for name in required)
    methods = [m for m in cache.objc_methods(int(images['UIKit']['exports']['_OBJC_CLASS_$_UIDevice'], 16))
               if 'battery' in m['selector'].lower()]
    assert next(m for m in methods if m['selector'] == 'setBatteryMonitoringEnabled:')['imp'] == '0x330b8f2d'
    assert cache.vstring(0x33487a36) == 'IOPMPowerSource'
    assert cache.vstring(0x33487a22) == 'IOServiceFirstMatch'
    # Confirm dyld's bound ARM stubs for the calls inspected in UIDevice's
    # monitoring setter and matching callback. Their targets are real exports.
    calls = {}
    for stub, export in ((0x333d7624, '_IONotificationPortCreate'),
                         (0x333d7644, '_IONotificationPortGetRunLoopSource'),
                         (0x333d76b4, '_IOServiceMatching'),
                         (0x333d76a4, '_IOServiceAddMatchingNotification'),
                         (0x333d7694, '_IOServiceAddInterestNotification'),
                         (0x333d7664, '_IORegistryEntryCreateCFProperties')):
        assert cache.unpack('<3I', cache.offset(stub, 12)) == (0xe59fc004, 0xe08fc00c, 0xe59cf000)
        slot = (stub + 12 + cache.word(stub + 12)) & 0xffffffff
        assert cache.word(slot) == int(io[export], 16)
        calls[export] = dict(stub=hex(stub), target=io[export], bound_slot=hex(slot))
    updater_keys = {}
    for address, key in ((0x39a41220, 'CurrentCapacity'), (0x39a41230, 'MaxCapacity'),
                         (0x39a41240, 'ExternalConnected'), (0x39a41250, 'FullyCharged')):
        assert cache.vstring(cache.word(address + 8)) == key
        updater_keys[key] = hex(address)
    directory = OUT / 'reference'
    directory.mkdir(parents=True, exist_ok=True)
    ranges = {}
    for name, address, length in (('UIDevice_enable_monitoring', 0x330b8f2c, 0x140),
                                 ('UIDevice_matching_callback', 0x330b906c, 0x74),
                                 ('UIDevice_registry_update_prefix', 0x32f7f424, 0x1ac),
                                 ('UIDevice_batteryLevel', 0x330b90e8, 0x30),
                                 ('UIDevice_batteryState', 0x32f7f744, 0x14)):
        offset = cache.offset(address, length)
        code = cache.data[offset:offset + length]
        (directory / (name + '.bin')).write_bytes(code)
        ranges[name] = dict(address=hex(address), length=length, sha256=hashlib.sha256(code).hexdigest())
    userspace = dict(reference='iPad2,5 10B329 ARMv7 shared cache', sha256=cache.digest,
        images={name: image['image'] for name, image in images.items()},
        iokit_exports={name: io[name] for name in required}, uidevice_methods=methods,
        matching_class='IOPMPowerSource', matching_notification='IOServiceFirstMatch',
        bound_calls=calls, registry_updater_keys=updater_keys, inspected_ranges=ranges,
        interpretation='UIDevice observes IOPMPowerSource via IOKit interest notifications; level uses CurrentCapacity/MaxCapacity; state uses ExternalConnected/FullyCharged',
        executed=False)
    report = dict(reference='iPad2,5 iOS 6.1.3 10B329', kernel_sha256=usb.KERNEL_SHA, userspace=userspace,
        frameworks=selected, apple_power_source_symbols=symbols,
        implementation=dict(framework='existing Apple IOPMPowerSource source',
            capacity_unit='mAh; CurrentCapacity/MaxCapacity ratio', voltage_unit='mV',
            amperage_unit='signed mA', temperature_unit='0.01 Celsius; driver convention',
            time_unit='minutes; -1 unavailable', battery_bus='I2C5 0x7000d000',
            gauge='BQ27541 7-bit 0x55', charger='SMB347 7-bit 0x6a',
            charger_configuration_writes=False, hardware_run=False,
            userland_end_to_end_verified=False, apple_pmu_binary_linked=False))
    (OUT / 'analysis.json').write_text(json.dumps(report, indent=2) + '\n')
    print('PASS: pinned iOS6 kernel power source and UIKit/IOKit matching, notifications, capacity ratio and state keys:', OUT / 'analysis.json')


def config_check(objroot):
    target = objroot / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7'
    config = target / 'iokit/DEVELOPMENT/config.DEVELOPMENT_ARM'
    parser = objroot / 'SETUP/config/config'
    if not config.is_file() or not parser.is_file():
        raise ValueError('battery-build must generate the kernel conf before checking it')
    for enabled in (True, False):
        directory = OUT / 'conf-tests' / ('enabled' if enabled else 'disabled')
        directory.mkdir(parents=True, exist_ok=True)
        text = config.read_text()
        for option in ('TEGRA30_I2C5','TEGRA30_GPIO'):
            if not re.search(r'^options\s+'+option+r'\s*$',text,re.M):text+='\noptions '+option+'\n'
        text = re.sub(r'^options\s+TEGRA30_BATTERY\s*\n', '', text, flags=re.M)
        if enabled:
            text += '\noptions TEGRA30_BATTERY\n'
        text = re.sub(r'^objectdir\s+"[^"]+"', 'objectdir "' + str(directory) + '"', text, flags=re.M)
        path = directory / 'config.DEVELOPMENT_ARM'
        path.write_text(text)
        run(parser, '-c', ROOT / 'xnu/iokit/conf', path)
        makefile = (directory / 'Makefile').read_text()
        assert ('Tegra30Battery.cpo' in makefile) == enabled
        # Apple's common framework is still available when the board driver is off.
        assert 'IOPMPowerSource.cpo' in makefile
        flags = ['-DTEGRA30_BATTERY','-DTEGRA30_I2C5','-DTEGRA30_GPIO'] if enabled else []
        tables = subprocess.check_output(['clang', '-E', '-P', '-D__arm__', *flags,
            str(ROOT / 'xnu/iokit/KernelConfigTables.cpp')], text=True)
        assert ('nvidia,tegra30-grouper-battery' in tables) == enabled
    print('PASS: actual kernel conf/files includes or excludes the battery object')


def check():
    directory = OUT / 'tests'
    directory.mkdir(parents=True, exist_ok=True)
    run(os.environ.get('HOST_CXX', 'clang++'), '-std=c++98', '-g', '-Wall', '-Wextra', '-Werror',
        '-fsanitize=address,undefined', ROOT / 'tools/tests/battery.cpp', '-o', directory / 'battery')
    env = os.environ.copy()
    env.update(ASAN_OPTIONS='detect_leaks=1:halt_on_error=1', UBSAN_OPTIONS='halt_on_error=1')
    run(directory / 'battery', env=env)
    # Compile the actual Apple framework and service against host lifecycle services.
    headers = ('IOKit/IOTypes.h', 'IOKit/IOReturn.h', 'IOKit/IOService.h', 'IOKit/IOLib.h',
               'IOKit/IOWorkLoop.h', 'IOKit/IOTimerEventSource.h', 'IOKit/IOCommandGate.h',
               'IOKit/IOMemoryDescriptor.h', 'IOKit/IOMessage.h',
               'libkern/c++/OSData.h', 'libkern/c++/OSNumber.h', 'libkern/c++/OSObject.h')
    for name in headers:
        path = directory / 'include' / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('/* Types supplied by battery-iokit-stubs.h. */\n')
    pm = (ROOT / 'xnu/iokit/IOKit/pwr_mgt/IOPM.h').read_text()
    keys = re.findall(r'^#define\s+kIOPMPS\w+\s+"[^"]+"', pm, re.M)
    path = directory / 'include/IOKit/pwr_mgt/IOPM.h'
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text('\n'.join(keys) + '\n#define kIOPMMessageBatteryStatusHasChanged 0x1234\n')
    run(os.environ.get('HOST_CXX', 'clang++'), '-std=c++98', '-g', '-Wall', '-Wextra', '-Werror',
        '-Wno-overloaded-virtual', '-Wno-missing-field-initializers',
        '-fsanitize=address,undefined', '-I' + str(directory / 'include'), '-I' + str(ROOT / 'xnu/iokit'),
        ROOT / 'tools/tests/battery-service.cpp', '-o', directory / 'battery-service')
    run(directory / 'battery-service', env=env)
    run(sys.executable, ROOT / 'tools/tests/test-device-tree.py')
    spec = importlib.util.spec_from_file_location('battery_dt', ROOT / 'tools/build-device-tree.py')
    dt = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(dt)
    blob = dt.build(ROOT / 'boot/device-tree/nexus7.dts')
    # Parse Apple DT independently; verify the provider's exact binary resource property.
    def node(offset):
        props, children = struct.unpack_from('<II', blob, offset)
        offset += 8
        result = {}
        for _ in range(props):
            name, length = struct.unpack_from('<32sI', blob, offset)
            offset += 36
            result[name.rstrip(b'\0').decode()] = blob[offset:offset + length]
            offset += (length + 3) & ~3
        sub = []
        for _ in range(children):
            child, offset = node(offset)
            sub.append(child)
        return (result, sub), offset
    tree, end = node(0)
    assert end == len(blob)
    armio = next(c for c in tree[1] if c[0]['name'] == b'arm-io\0')
    battery = next(c for c in armio[1] if c[0]['name'] == b'battery\0')[0]
    assert battery['BatteryProfile'] == b'asus,grouper-bq27541-smb347\0'
    assert battery['compatible'] == b'nvidia,tegra30-grouper-battery\0'
    assert battery['reg'] == struct.pack('<8I', 0x7000d000, 0x100, 0x60006000, 0x1000, 0x6000d000, 0x1000, 0x70003000, 0x400)
    objroot = Path(os.environ.get('NEXUS7_BATTERY_OBJROOT', ROOT / 'build/obj-nexus7-battery'))
    if (objroot / 'SETUP/config/config').is_file():
        config_check(objroot)
    (OUT / 'checks.json').write_text(json.dumps(dict(sanitizers=True, apple_framework=True, service_lifecycle=True, device_tree=True,
        conf_checked=(objroot / 'SETUP/config/config').is_file(), hardware_run=False), indent=2) + '\n')


def build():
    env = os.environ.copy()
    objroot = Path(os.environ.get('NEXUS7_BATTERY_OBJROOT', ROOT / 'build/obj-nexus7-battery'))
    env.update(NEXUS7_OBJROOT=str(objroot), NEXUS7_BUILD_ROOT=str(OUT), NEXUS7_UART_PHYS='0x70006000')
    with (OUT / 'build-console.log').open('w') as log:
        run(ROOT / 'tools/build-nexus7.sh', env=env, stdout=log, stderr=subprocess.STDOUT)
    config_check(objroot)
    target = objroot / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7'
    linked = (target / 'link.filelist').read_text()
    assert 'Tegra30Battery.cpo' in linked and 'IOPMPowerSource.cpo' in linked
    print('PASS: ARMv7 kernel linked with Apple power framework and battery driver:', OUT / 'output/mach_kernel')


def probe():
    import usb
    directory = OUT / 'probe-link-only'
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
    run(os.environ.get('NEXUS7_CLANG', 'clang'), '-target', 'armv7-apple-ios6.0', '-marm', '-Os',
        '-ffreestanding', '-fno-builtin', '-fno-stack-protector', '-Wall', '-Wextra', '-Werror',
        '-c', ROOT / 'tools/payload/nexus7-battery-probe.c', '-o', directory / 'probe.o')
    toolchain = Path(os.environ.get('NEXUS7_CCTOOLS', '/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))
    output = OUT / 'nexus7-battery-probe'
    run(toolchain / 'arm-apple-darwin11-ld', '-arch', 'armv7', '-iphoneos_version_min', '6.0',
        '-e', '_main', '-o', output, directory / 'probe.o', '-L' + str(directory), '-lSystem')
    macho = usb.MachO(output.read_bytes())
    dependencies = []
    for cmd, pos, size in macho.commands:
        if cmd == 12:
            start = pos + struct.unpack_from('<I', macho.data, pos + 8)[0]
            dependencies.append(macho.data[start:macho.data.index(0, start, pos + size)].decode())
    assert macho.kind == 2 and dependencies == ['/usr/lib/libSystem.B.dylib']
    assert any(cmd == 0x25 and struct.unpack_from('<I', macho.data, pos + 8)[0] == 0x60000
               for cmd, pos, size in macho.commands)
    (OUT / 'probe.json').write_text(json.dumps(dict(architecture='ARMv7', ios_min='6.0',
        frameworks=['IOKit', 'CoreFoundation'], dependencies=dependencies,
        installed=False, executed=False, link_stub_deployed=False), indent=2) + '\n')
    print('PASS: read-only battery payload linked for iOS6; not installed/executed:', output)


if __name__ == '__main__':
    actions = {'battery-analyze': analyze, 'battery-check': check, 'battery-build': build, 'battery-probe-build': probe}
    if len(sys.argv) != 2 or sys.argv[1] not in actions:
        raise SystemExit('Use tools/run-nexus7.sh battery-{analyze,check,build,probe-build}')
    OUT.mkdir(parents=True, exist_ok=True)
    actions[sys.argv[1]]()
