"""Offline gyro workflow. Public entry: tools/run-nexus7.sh gyro-*.
No serial, fastboot, device access, rootfs writes, installation or execution.
"""
from pathlib import Path
import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/gyro'
TEGRA = ROOT / 'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30'
CACHE_SHA = 'cdf6ac4682b6d63d3f7845db74cb823ae40002835307e05f2a0ec208a2df4154'


def run(*args, **kw):
    return subprocess.run([str(a) for a in args], check=True, **kw)


def module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    result = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(result)
    return result


def reference():
    sys.path.insert(0, str(TEGRA / 'Analysis'))
    from apple_graphics import Cache
    path = Path(os.environ.get('NEXUS7_GYRO_CACHE', ROOT / 'build/gpu-analysis/current-userland/dyld_shared_cache_armv7'))
    cache = Cache(path, CACHE_SHA)
    images = {}
    for i in range(cache.ni):
        va, _, _, po, _ = cache.unpack('<QQQII', cache.io + i * 32)
        name = cache.string(po)
        if name.endswith(('/CoreMotion', '/IOKit')):
            image = cache.image(va, name)
            image['symbols'] = dict(cache.local_symbols(image), **image['exports'])
            images[name.split('/')[-1]] = image
    if set(images) != {'CoreMotion', 'IOKit'}:
        raise ValueError('Pinned iOS6 cache must contain CoreMotion and IOKit')
    return cache, images


def analyze():
    import usb
    kernel, bundles = usb.reference()
    cache, images = reference()
    directory = OUT / 'reference'
    directory.mkdir(parents=True, exist_ok=True)
    selected = {}
    for ident in ('com.apple.iokit.IOHIDFamily', 'com.apple.driver.AppleEmbeddedGyro'):
        info = bundles[ident]
        data = kernel.read(info['_PrelinkExecutableSourceAddr'], info['_PrelinkExecutableSize'])
        (directory / (info['CFBundleExecutable'] + '.macho')).write_bytes(data)
        selected[ident] = dict(metadata=info, sha256=hashlib.sha256(data).hexdigest())
    names = ('__ZN14CLIoHidManager24initializeHidIfNecessaryEv',
             '__ZN22CLSensorInterfaceIoHid34setGyroPropertiesAndUpdateIntervalEiRKd',
             '__ZN22CLSensorInterfaceIoHid16onGyroIohidEventEPvS0_S0_P12__IOHIDEvent',
             '__ZN22CLSensorInterfaceIoHid18getGyroTemperatureERf')
    evidence = {}
    symbols = images['CoreMotion']['symbols']
    addresses = sorted({int(v, 16) & ~1 for v in symbols.values()})
    for name in names:
        address = int(symbols[name], 16) & ~1
        end = addresses[addresses.index(address) + 1]
        data = cache.data[cache.offset(address):cache.offset(address) + end - address]
        (directory / (name + '.bin')).write_bytes(data)
        evidence[name] = dict(address=hex(address), size=len(data), sha256=hashlib.sha256(data).hexdigest())
    result = dict(reference='iPad2,5 iOS 6.1.3 10B329', kernel_sha256=usb.KERNEL_SHA,
                  cache_sha256=CACHE_SHA, kernel_bundles=selected, coremotion_methods=evidence,
                  source_hid_tag='IOHIDFamily-421.20.2', native_hid_version='IOHIDFamily-422.5',
                  contract=dict(usage_page=0xff00, usage=9, event_type=20, fixed_point='signed 16.16 radians/second',
                                queue_prefix_bytes=16, gyro_record_bytes=52, report_interval_unit='microseconds',
                                stop_interval=0, properties=['GyroProperties', 'ReportInterval', 'GyroExtLevelTriggerSync'],
                                temperature='AppleVoltageDictionary.GYRO_TEMP, signed centi-degrees C'),
                  board=dict(sensor='MPU6050', address=0x68, tegra_controller='I2C3', linux_adapter=2,
                             scl='PBB1', sda='PBB2', orientation=[[0, 1, 0], [1, 0, 0], [0, 0, -1]]),
                  hardware_tested=False, firmware_linked=False)
    (OUT / 'analysis.json').write_text(json.dumps(result, indent=2) + '\n')
    print('PASS: pinned iOS6 gyro framework evidence:', OUT / 'analysis.json')


def check():
    directory = OUT / 'tests'
    directory.mkdir(parents=True, exist_ok=True)
    headers = ('IOKit/IOTypes.h', 'IOKit/IOService.h', 'IOKit/IOWorkLoop.h', 'IOKit/IOLocks.h',
               'IOKit/IOSharedDataQueue.h', 'IOKit/IODataQueueShared.h', 'IOKit/IOUserClient.h',
               'IOKit/IOMemoryDescriptor.h', 'IOKit/IODeviceTreeSupport.h', 'IOKit/IOLib.h',
               'IOKit/system.h', 'IOKit/IOReturn.h', 'IOKit/IOCommandGate.h',
               'IOKit/IOTimerEventSource.h', 'IOKit/pwr_mgt/IOPM.h', 'kern/clock.h',
               'libkern/OSAtomic.h', 'libkern/c++/OSObject.h', 'libkern/c++/OSArray.h',
               'libkern/c++/OSNumber.h', 'libkern/c++/OSDictionary.h', 'libkern/c++/OSString.h',
               'libkern/c++/OSData.h')
    for name in headers:
        path = directory / 'include' / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('/* Supplied by the host IOKit model. */\n')
    # The real GPIO implementation with its ARM-only barrier changed for x86.
    gpio = (TEGRA / 'Tegra30GPIO.cpp').read_text()
    assert gpio.count('__asm__ volatile("dsb sy" ::: "memory")') == 1
    gpio = gpio.replace('#include "Tegra30GPIO.h"', '#include "' + str(TEGRA / 'Tegra30GPIO.h') + '"')
    (directory / 'gpio-host.cpp').write_text(gpio.replace('__asm__ volatile("dsb sy" ::: "memory")', '__sync_synchronize()'))
    flags = ('-std=gnu++98', '-DKERNEL=1', '-g', '-O1', '-Wall', '-Wextra', '-Werror',
             '-Wno-unused-parameter', '-Wno-missing-field-initializers', '-Wno-overloaded-virtual',
             '-Wno-unused-private-field', '-Wno-macro-redefined', '-fsanitize=address,undefined',
             '-fno-sanitize=function', '-pthread', '-I' + str(directory / 'include'), '-I' + str(directory))
    env = dict(os.environ, UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1', ASAN_OPTIONS='detect_leaks=1:halt_on_error=1')
    for name in ('gyro', 'gyro-service'):
        run(os.environ.get('HOST_CXX', 'clang++'), *flags, ROOT / ('tools/tests/' + name + '.cpp'), '-o', directory / name)
        run(directory / name, directory, env=env)
    dt = module('gyro_dt', ROOT / 'tools/build-device-tree.py')
    blob = dt.build(ROOT / 'boot/device-tree/nexus7.dts')
    assert b'asus,grouper-mpu6050\0' in blob
    (OUT / 'nexus7.adt').write_bytes(blob)
    run(sys.executable, ROOT / 'tools/tests/test-device-tree.py')
    (OUT / 'checks.json').write_text(json.dumps(dict(host_sanitizers=True, production_packet_engine=True,
        production_service=True, native_apple_executed=False, apple_dt_bytes=len(blob), hardware_tested=False), indent=2) + '\n')
    print('PASS: gyro source and Apple device tree checks')


def audit():
    check()
    analyze()
    native = module('gyro_native', ROOT / 'tools/tests/gyro-native.py')
    native.verify(ROOT, OUT, *reference())


def configuration_check(objroot, source):
    target = objroot / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7'
    original = (target / 'iokit/DEVELOPMENT/config.DEVELOPMENT_ARM').read_text()
    parser = objroot / 'SETUP/config/config'
    cases = dict(enabled=(), gyro_off=('TEGRA30_GYRO',), hid_off=('APPLE_HID_TOUCH',),
                 gpio_off=('TEGRA30_GPIO',), touch_off=('TEGRA30_TOUCH',))
    results = {}
    for name, removed in cases.items():
        directory = OUT / 'conf-tests' / name
        directory.mkdir(parents=True, exist_ok=True)
        text = original
        for option in removed:
            text = re.sub(r'^options\s+' + option + r'\s*\n', '', text, flags=re.M)
        text = re.sub(r'^objectdir\s+"[^"]+"', 'objectdir "' + str(directory) + '"', text, flags=re.M)
        config = directory / 'config.DEVELOPMENT_ARM'
        config.write_text(text)
        run(parser, '-c', source / 'xnu/iokit/conf', config, stdout=subprocess.DEVNULL)
        makefile = (directory / 'Makefile').read_text()
        expected = not set(removed) & {'TEGRA30_GYRO', 'APPLE_HID_TOUCH', 'TEGRA30_GPIO'}
        assert ('Tegra30Gyro.cpo' in makefile) == expected
        assert ('IOHIDEvent.cpo' in makefile) == ('APPLE_HID_TOUCH' not in removed)
        macros = ['-D' + n for n in ('TEGRA30_GYRO', 'APPLE_HID_TOUCH', 'TEGRA30_GPIO') if n not in removed]
        personalities = subprocess.check_output(['clang++', '-E', '-P', '-D__arm__=1',
            '-DBOARD_CONFIG_TEGRA30_NEXUS7=1', *macros, str(source / 'xnu/iokit/KernelConfigTables.cpp')], text=True)
        assert ("'IOClass' = Tegra30Gyro" in personalities) == expected
        results[name] = bool(expected)
    (OUT / 'configuration.json').write_text(json.dumps(results, indent=2) + '\n')
    print('PASS: actual XNU conf parser and personality dependencies; touch is independent')


def build():
    audit()
    # Other chats may be editing the shared checkout. Compile an owned source
    # copy, record its inputs, and select the iOS6 conf profile explicitly.
    # All source selection still goes through XNU conf/files and MASTER.
    source = OUT / 'source'
    if source.exists():
        shutil.rmtree(source)
    for name in ('xnu', 'tools', 'network-port', 'nokextd'):
        shutil.copytree(ROOT / name, source / name, symlinks=True,
                        ignore=shutil.ignore_patterns('__pycache__', '*.pyc'))
    for config in (source / 'xnu').glob('*/conf/MASTER.arm.tegra30_nexus7'):
        text = config.read_text()
        text = re.sub(r'^options[ \t]+IOS7_ABI[ \t]*$', '# IOS7_ABI disabled for the offline iOS6 gyro profile', text, flags=re.M)
        config.write_text(text.rstrip('\n') + '\n')
    run('bash', '-n', source / 'tools/build-nexus7.sh')
    inputs = {p.relative_to(source).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
              for p in sorted(source.rglob('*')) if p.is_file() and not p.is_symlink()}
    (OUT / 'source-inputs.json').write_text(json.dumps(inputs, indent=2) + '\n')
    env = os.environ.copy()
    env['NEXUS7_OBJROOT'] = os.environ.get('NEXUS7_GYRO_OBJROOT', str(OUT / 'objects'))
    env['NEXUS7_BUILD_ROOT'] = str(OUT / 'kernel')
    env.setdefault('NEXUS7_MIG', str(ROOT / 'build/host-mig'))
    with (OUT / 'build-console.log').open('w') as log:
        run(source / 'tools/build-nexus7.sh', env=env, stdout=log, stderr=subprocess.STDOUT)
    target = Path(env['NEXUS7_OBJROOT']) / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7'
    listing = (target / 'link.filelist').read_text()
    for name in ('Tegra30Gyro', 'Tegra30GPIO', 'IOHIDEvent', 'IOHIDEventServiceQueue', 'IOHIDEventServiceUserClient'):
        assert name + '.cpo' in listing
    configuration_check(Path(env['NEXUS7_OBJROOT']), source)
    import usb
    path = OUT / 'kernel/output/mach_kernel'
    image = usb.MachO(path.read_bytes())
    assert all(not s['size'] for s in image.segments if s['name'].startswith('__PRELINK_'))
    run(sys.executable, ROOT / 'tools/test-xnu-shim.py', '--kernel', OUT / 'kernel/output/mach_kernel.sys')
    (OUT / 'build.json').write_text(json.dumps(dict(kernel=str(path), kernel_sha256=hashlib.sha256(path.read_bytes()).hexdigest(),
        source_snapshot=str(source), source_inputs=str(OUT / 'source-inputs.json'), disabled_conf_options=['IOS7_ABI'],
        source_apple_hid=True, firmware_linked=False, hardware_tested=False), indent=2) + '\n')
    print('PASS: offline ARMv7 gyro kernel:', path)


def probe():
    import touch
    touch.probe('gyro', OUT)


if __name__ == '__main__':
    OUT.mkdir(parents=True, exist_ok=True)
    actions = {'gyro-analyze': analyze, 'gyro-check': check, 'gyro-audit': audit, 'gyro-build': build, 'gyro-probe-build': probe}
    if len(sys.argv) != 2 or sys.argv[1] not in actions:
        raise SystemExit('Use tools/run-nexus7.sh gyro-{analyze,check,audit,build,probe-build}')
    actions[sys.argv[1]]()
