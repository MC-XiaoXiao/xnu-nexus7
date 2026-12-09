"""Button tools. Public entry: tools/run-nexus7.sh buttons-*.
Analysis/check/build stay offline; explicit device actions operate the target.
"""
from pathlib import Path
import hashlib
import importlib.util
import json
import os
import re
import subprocess
import sys
import time
import importlib
import shutil
import plistlib

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/buttons'
TEGRA = ROOT / 'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30'


def run(*args, **kw):
    return subprocess.run([str(a) for a in args], check=True, **kw)


def save(name, value):
    (OUT / name).write_text(json.dumps(value, indent=2) + '\n')


def fnv32(data):
    value=2166136261
    for byte in data:value=((value^byte)*16777619)&0xffffffff
    return '%08x'%value


def analyze():
    import usb
    kernel, bundles = usb.reference()
    directory = OUT / 'reference'
    directory.mkdir(parents=True, exist_ok=True)
    selected = {}
    for identifier in ('com.apple.driver.AppleM68Buttons', 'com.apple.iokit.IOHIDFamily'):
        b = bundles[identifier]
        data = kernel.read(b['_PrelinkExecutableSourceAddr'], b['_PrelinkExecutableSize'])
        (directory / (b['CFBundleExecutable'] + '.macho')).write_bytes(data)
        selected[identifier] = dict(sha256=hashlib.sha256(data).hexdigest(),
            libraries=b.get('OSBundleLibraries'), personalities=b.get('IOKitPersonalities'))
    # AppleM68Buttons state-change dispatcher, from the pinned 10B329 cache.
    data = kernel.read(0x80bb1ae8, 0x17c)
    for instruction in ('3023', 'e923', 'ea23', '0c23'):
        assert bytes.fromhex(instruction) in data
    (directory / 'state-change.bin').write_bytes(data)
    # IOHIDEvent::initWithType Thumb TBB entry 3 (keyboard) allocates 0x28.
    target = 0x804fffc6 + 2 * kernel.read(0x804fffc6, 30)[3]
    assert kernel.read(target, 2) == bytes.fromhex('2821')
    sys.path.insert(0, str(TEGRA / 'Analysis'))
    from apple_graphics import Cache
    cache = Cache(Path(os.environ.get('NEXUS7_BUTTONS_CACHE',
        ROOT / 'build/gpu-analysis/current-userland/dyld_shared_cache_armv7')),
        'cdf6ac4682b6d63d3f7845db74cb823ae40002835307e05f2a0ec208a2df4154')
    required = ('_IOServiceMatching', '_IOServiceGetMatchingService', '_IOServiceOpen',
                '_IOServiceClose', '_IOObjectRelease', '_IOConnectMapMemory',
                '_IOConnectUnmapMemory', '_IOConnectCallScalarMethod',
                '_IODataQueueDataAvailable', '_IODataQueueDequeue')
    framework = None
    for i in range(cache.ni):
        va, _, _, name_offset, _ = cache.unpack('<QQQII', cache.io + i * 32)
        name = cache.string(name_offset)
        if '/IOKit.framework/' in name and name.endswith('/IOKit'):
            image = cache.image(va, name)
            assert all(n in image['exports'] for n in required)
            framework = dict(path=name, exports={n: image['exports'][n] for n in required})
    assert framework
    save('analysis.json', dict(reference='iPad2,5 iOS6.1.3 10B329', kernel_sha256=usb.KERNEL_SHA,
        frameworks=selected, userland=framework,
        dispatcher=dict(address='0x80bb1ae8', size=len(data), sha256=hashlib.sha256(data).hexdigest()),
        keyboard_record_bytes=40, queue_prefix_bytes=16,
        buttons=[dict(name=n, gpio=p, usage_page=12, usage=u, active_low=True)
                 for n, p, u in (('lock',168,0x30),('volume-up',130,0xe9),('volume-down',131,0xea))],
        hardware_run=False, firmware_linked=False, deep_sleep_wake=False))
    print('PASS: original iOS6 AppleM68Buttons, IOHIDFamily ABI and IOKit exports:', OUT / 'analysis.json')


def check():
    directory = OUT / 'tests'
    include = directory / 'include'
    headers = ('IOKit/IOTypes.h', 'IOKit/IOService.h', 'IOKit/IOWorkLoop.h',
        'IOKit/IOSharedDataQueue.h', 'IOKit/IODataQueueShared.h', 'IOKit/IOUserClient.h',
        'IOKit/IOMemoryDescriptor.h', 'IOKit/IOLib.h', 'IOKit/system.h', 'IOKit/IOReturn.h',
        'IOKit/IOLocks.h', 'IOKit/IOTimerEventSource.h', 'IOKit/IOCommandGate.h', 'IOKit/IODeviceTreeSupport.h',
        'IOKit/pwr_mgt/IOPM.h', 'kern/clock.h', 'libkern/OSAtomic.h',
        'libkern/c++/OSObject.h', 'libkern/c++/OSArray.h', 'libkern/c++/OSNumber.h',
        'libkern/c++/OSDictionary.h', 'libkern/c++/OSString.h', 'libkern/c++/OSData.h')
    for name in headers:
        path = include / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('/* Provided by the host IOKit model. */\n')
    # Run the actual GPIO source on the host, substituting only its ARM barrier.
    gpio = (TEGRA / 'Tegra30GPIO.cpp').read_text()
    barrier = '__asm__ volatile("dsb sy" ::: "memory")'
    assert gpio.count(barrier) == 1
    (directory / 'gpio-host.cpp').write_text(gpio.replace(barrier, '__sync_synchronize()'))
    run(os.environ.get('HOST_CXX', 'clang++'), '-std=gnu++98', '-DKERNEL=1', '-g',
        '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-missing-field-initializers',
        '-Wno-overloaded-virtual', '-Wno-unused-private-field', '-Wno-macro-redefined',
        '-fsanitize=address,undefined', '-fno-sanitize=function', '-pthread',
        '-I' + str(include), '-I' + str(directory), '-I' + str(TEGRA),
        ROOT / 'tools/tests/buttons.cpp', '-o', directory / 'buttons')
    env = os.environ.copy()
    env['UBSAN_OPTIONS'] = 'halt_on_error=1:print_stacktrace=1'
    env['ASAN_OPTIONS'] = 'detect_leaks=1:halt_on_error=1'
    run(directory / 'buttons', env=env)
    import touch
    touch.check()  # Shared Apple event/queue/client and digitizer regression.
    run(os.environ.get('HOST_CXX', 'clang++'), '-std=c++98', '-Wall', '-Wextra', '-Werror',
        ROOT / 'tools/tests/gpio.cpp', '-o', directory / 'gpio-leases')
    run(directory / 'gpio-leases')
    spec = importlib.util.spec_from_file_location('buttons_dt', ROOT / 'tools/build-device-tree.py')
    dt = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(dt)
    assert b'nvidia,tegra30-grouper-buttons\0' in dt.build(ROOT / 'boot/device-tree/nexus7.dts')
    save('checks.json', dict(sanitizers=True, production_driver=True, shared_hid_regression=True,
        gpio_leases=True, device_tree=True, hardware_run=False))
    print('PASS: offline button checks')


def configuration_check(objroot):
    target = objroot / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7'
    original = (target / 'iokit/DEVELOPMENT/config.DEVELOPMENT_ARM').read_text()
    cases = {'enabled': (), 'buttons_off': ('TEGRA30_BUTTONS',), 'gpio_off': ('TEGRA30_GPIO',),
             'hid_off': ('APPLE_HID_TOUCH',), 'touch_off': ('TEGRA30_TOUCH',)}
    for name, removed in cases.items():
        directory = OUT / 'conf-tests' / name
        directory.mkdir(parents=True, exist_ok=True)
        config = original
        for option in removed:
            config = re.sub(r'^options\s+' + option + r'\s*\n', '', config, flags=re.M)
        config = re.sub(r'^objectdir\s+"[^"]+"', 'objectdir "' + str(directory) + '"', config, flags=re.M)
        path = directory / 'config.DEVELOPMENT_ARM'
        path.write_text(config)
        run(objroot / 'SETUP/config/config', '-c', ROOT / 'xnu/iokit/conf', path)
        makefile = (directory / 'Makefile').read_text()
        enabled = not set(removed).intersection(('TEGRA30_BUTTONS','TEGRA30_GPIO','APPLE_HID_TOUCH'))
        assert ('Tegra30Buttons.cpo' in makefile) == enabled
        # Matching personalities must agree with conf/files selection.
        options = re.findall(r'^options\s+(\w+)', config, re.M)
        result = run(os.environ.get('HOST_CXX','clang++'), '-E', '-P', '-D__arm__=1',
            '-DBOARD_CONFIG_TEGRA30_NEXUS7=1', *('-D' + o + '=1' for o in options),
            ROOT / 'xnu/iokit/KernelConfigTables.cpp', capture_output=True, text=True)
        assert ('IOClass\' = Tegra30Buttons' in result.stdout) == enabled
    print('PASS: XNU conf/files and personalities: enabled, buttons/GPIO/HID off, touch independent')


def build():
    check()
    env = os.environ.copy()
    env['NEXUS7_OBJROOT'] = str(Path(env.get('NEXUS7_BUTTONS_OBJROOT', ROOT / 'build/obj-nexus7-buttons')).resolve())
    env['NEXUS7_BUILD_ROOT'] = str(OUT / 'kernel')
    env['NEXUS7_UART_PHYS'] = '0x70006000'
    with (OUT / 'kernel-console.log').open('w') as log:
        run(ROOT / 'tools/build-nexus7.sh', env=env, stdout=log, stderr=subprocess.STDOUT)
    objroot = Path(env['NEXUS7_OBJROOT'])
    listing = (objroot / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7/link.filelist').read_text()
    for name in ('Tegra30Buttons', 'Tegra30GPIO', 'IOHIDEvent', 'IOHIDEventServiceUserClient'):
        assert name + '.cpo' in listing
    configuration_check(objroot)
    run(sys.executable, ROOT / 'tools/test-xnu-shim.py', '--kernel', OUT / 'kernel/output/mach_kernel.sys')
    save('build.json', dict(kernel=str(OUT / 'kernel/output/mach_kernel'), conf_matrix=True,
        hardware_run=False, firmware_linked=False))
    print('PASS: source-built offline buttons kernel:', OUT / 'kernel/output/mach_kernel')


def probe():
    import touch
    touch.probe('buttons', OUT)


def inspect():
    setup = importlib.import_module('setup-userland')
    with (OUT / 'device-inspect.log').open('ab') as log:
        c = setup.Console(setup.PORT, log)
        try:
            c.write(b'\r');data=b'';end=time.monotonic()+10
            while time.monotonic()<end:
                data+=c.read(.2)
                if setup.PROMPT.search(data) or setup.U.PROMPT.search(data):break
            print(data.decode(errors='replace'),flush=True)
            if setup.PROMPT.search(data):
                c.prepare_shell()
                for command in ('sysctl hw.machine kern.osrelease',
                                'ps -ax | grep -E "SpringBoard|backboardd|mediaserverd"',
                                'ls -l /sbin/nexus7-reboot'):
                    setup.command(c,command)
                mode='userland'
            elif setup.U.PROMPT.search(data):
                print(c.checked('version').decode(errors='replace'),flush=True)
                mode='uboot'
            else:raise RuntimeError('No recognized console prompt; inspect device-inspect.log')
            save('device-inspect.json',dict(mode=mode,hardware_run=True))
        finally:c.close()


def device_build():
    snapshot=OUT/'device-source'
    for name in ('xnu','tools'):
        shutil.copytree(ROOT/name,snapshot/name,dirs_exist_ok=True,ignore=shutil.ignore_patterns('__pycache__'))
    conf=snapshot/'xnu/iokit/conf/MASTER.arm.tegra30_nexus7'
    text=conf.read_text()
    for option in ('TEGRA30_GRAPHICS','TEGRA30_USB','IONETWORKING_FAMILY','SDIO_FAMILY','TEGRA30_SDIO'):
        text=re.sub(r'^options '+option+r'\s*$', '# buttons native-service profile excludes '+option,text,flags=re.M)
    if not re.search(r'^options TEGRA30_USERLAND\s*$',text,re.M):text+='\noptions TEGRA30_USERLAND\n'
    conf.write_text(text)
    env={**os.environ,'NEXUS7_OBJROOT':str(OUT/'device-objects'),
         'NEXUS7_BUILD_ROOT':str(OUT/'device-kernel'),'NEXUS7_MIG':str(ROOT/'build/host-mig'),
         'NEXUS7_UART_PHYS':'0x70006000'}
    with (OUT/'device-build.log').open('w') as log:
        run(snapshot/'tools/build-nexus7.sh',env=env,stdout=log,stderr=subprocess.STDOUT)
    listing=(OUT/'device-objects/DEVELOPMENT_ARM_TEGRA30_NEXUS7/link.filelist').read_text()
    assert 'Tegra30Buttons.cpo' in listing and 'Tegra30GPIO.cpo' in listing
    board=(ROOT/'boot/device-tree/nexus7.dts').read_text()
    board=re.sub(r'\n        usb-device \{[^{}]*\n        \};','',board)
    board=board.replace('model = "Nexus 7 (2012)";','model = "iPad2,5";',1)
    board=board.replace('compatible = "nvidia,tegra30";','compatible = "K93AP", "nvidia,tegra30";',1)
    profile=OUT/'native-firmware.dts';profile.write_text(board)
    run(ROOT/'tools/build-xnu-shim.sh',env={**os.environ,'SHIM_PLATFORM':'nexus7',
        'SHIM_UART_PHYS':'0x70006000','SHIM_OUT':str(OUT/'shim'),'SHIM_BOARD':str(profile)})
    args=json.loads((ROOT/'build/setup-userland/bundle/manifest.json').read_text())['bootargs']
    run(sys.executable,ROOT/'tools/package-xnu-boot.py','--kernel',OUT/'device-kernel/output/mach_kernel',
        '--shim',OUT/'shim/xnu-shim.bin','--kernel-uart','UARTA','--memory-mib','512',
        '--bootargs',args,'--out',OUT/'bundle')
    probe()
    save('device-build.json',dict(kernel_sha256=hashlib.sha256((OUT/'bundle/xnu-kernel').read_bytes()).hexdigest(),
        bootargs=args,hardware_run=False,ram_boot_only=True))


def install():
    setup=importlib.import_module('setup-userland')
    mobile=importlib.import_module('mobilefb')
    source=OUT/'nexus7-buttons-probe';contents=source.read_bytes()
    destination='/usr/bin/nexus7-buttons-probe-'+str(time.time_ns())
    with setup.ums() as partition:
        version=plistlib.loads(setup.volume(partition,'cat','/System/Library/CoreServices/SystemVersion.plist'))
        assert version['ProductBuildVersion']=='10B329'
        old=mobile.OUT;mobile.OUT=OUT
        try:catalog=mobile.catalog_backup(partition,[destination])
        finally:mobile.OUT=old
        # hfsplus can return status 0 for a missing cat path; inspect the
        # parent catalog before creating our unique temporary filename.
        listing=setup.volume(partition,'ls','/usr/bin')
        assert destination.rsplit('/',1)[1].encode() not in listing,'Temporary destination exists'
        setup.volume(partition,'add',source,destination)
        setup.volume(partition,'chmod','755',destination);setup.volume(partition,'chown','0:0',destination)
        assert setup.volume(partition,'cat',destination)==contents
    save('device-payload.json',dict(path=destination,sha256=hashlib.sha256(contents).hexdigest(),
        bytes=len(contents),fnv32=fnv32(contents),readback_verified=True,temporary=True,catalog_backup=catalog))
    print('Verified temporary button payload:',destination,flush=True)


def boot():
    setup=importlib.import_module('setup-userland');mobile=importlib.import_module('mobilefb')
    def upload(c,path,address):return setup.U.ensure_upload(c,path,address,'fastboot',force=True)
    old=mobile.OUT;mobile.OUT=OUT
    if (OUT/'device-boot.log').exists():
        archive=OUT/('boot-attempt-'+str(time.time_ns()));archive.mkdir()
        shutil.copy2(OUT/'device-boot.log',archive/'serial.log')
    try:
        with (OUT/'device-boot.log').open('wb') as log:
            c=setup.Console(setup.PORT,log)
            try:
                data=mobile.boot_console(c,upload,upload)
                assert b'[buttons] matching board GPIO keys' in data,'Button driver did not match'
                c.prepare_shell()
                for command in ('sysctl hw.machine kern.osrelease',
                                'ps -ax | grep -E "SpringBoard|backboardd|mediaserverd"'):
                    setup.command(c,command)
                save('device-boot.json',dict(hardware_run=True,buttons_started=True,
                    online_log_seen=b'[buttons] PV0/PQ2/PQ3 online' in data,ram_boot_only=True))
            finally:c.close()
    finally:mobile.OUT=old


def shell(c,setup):
    c.write(b'\x11\x03\r\n');data=b'';end=time.monotonic()+15
    while time.monotonic()<end:
        data+=c.read(.2)
        if setup.PROMPT.search(data):break
    if not setup.PROMPT.search(data):raise RuntimeError('Requires booted iOS bash')
    c.prepare_shell()


def test_start():
    setup=importlib.import_module('setup-userland')
    payload=json.loads((OUT/'device-payload.json').read_text())
    path=payload['path'];assert re.fullmatch('(?:/private/var/tmp|/usr/bin)/nexus7-buttons-probe-[0-9]+',path)
    remote='/private/var/tmp/nexus7-buttons-events-'+str(time.time_ns())+'.log'
    with (OUT/'device-test-console.log').open('ab') as log:
        c=setup.Console(setup.PORT,log)
        try:
            shell(c,setup)
            before=setup.command(c,'ps -ax | grep -E "SpringBoard|backboardd|mediaserverd"')
            setup.command(c,path+' 180 >'+remote+' 2>&1 & n7_buttons_pid=$!')
            ready=setup.command(c,'sleep 1; cat '+remote,10)
            image=re.search(rb'\[buttons-probe\] image bytes=(\d+) fnv=([0-9a-f]{8})',ready)
            if payload.get('fnv32'):
                assert image and int(image[1])==payload['bytes'] and image[2].decode()==payload['fnv32'],'Installed payload checksum mismatch'
            save('device-test-active.json',dict(path=path,log=remote,started=time.time(),
                before=before.decode(errors='replace'),ready=b'[buttons-probe] READY' in ready))
            if b'[buttons-probe] READY' not in ready:raise RuntimeError('Native HID observation payload did not become ready')
        finally:c.close()


def test_read():
    setup=importlib.import_module('setup-userland');active=json.loads((OUT/'device-test-active.json').read_text())
    with (OUT/'device-test-console.log').open('ab') as log:
        c=setup.Console(setup.PORT,log)
        try:
            shell(c,setup)
            data=setup.command(c,'cat '+active['log'])
            after=setup.command(c,'ps -ax | grep -E "SpringBoard|backboardd|mediaserverd"')
            events=[dict(index=int(i),key=key.decode(),down=int(d)) for i,key,d in
                re.findall(rb'\[buttons-probe\] event=(\d+) key=(lock|volume-up|volume-down) down=([01])',data)]
            held={k:False for k in ('lock','volume-up','volume-down')};counts={k:0 for k in held};valid=True
            for e in events:
                if held[e['key']]==bool(e['down']):valid=False
                held[e['key']]=bool(e['down']);counts[e['key']]+=1
            result=dict(hardware_run=True,events=events,counts=counts,balanced=not any(held.values()),
                alternating=valid,all_keys_observed=all(counts.values()),
                completed=b'[buttons-probe] observed=' in data,
                before=active['before'],after=after.decode(errors='replace'),
                user_visual_confirmation='pending',serial_log=str(OUT/'device-test-console.log'))
            save('device-test.json',result)
            print(json.dumps({k:v for k,v in result.items() if k not in ('events','before','after')},indent=2),flush=True)
        finally:c.close()


def clean():
    # Capture the final observation before deleting only this test's files.
    active=json.loads((OUT/'device-test-active.json').read_text())
    previous=OUT/'device-clean.json'
    if previous.exists() and active['log'] in json.loads(previous.read_text())['removed']:
        print('This capture was already cleaned; local evidence retained.')
        return
    test_read()
    setup=importlib.import_module('setup-userland')
    payload=json.loads((OUT/'device-payload.json').read_text())
    paths={payload['path'],active['log']}
    pattern=r'/(?:usr/bin|private/var/tmp)/nexus7-buttons-(?:probe-[0-9]+|events-[0-9]+\.log)'
    for artifact in OUT.glob('device-*'):
        if artifact.is_file() and artifact.suffix in ('.json','.log'):
            paths.update(re.findall(pattern,artifact.read_text(errors='replace')))
    assert all(re.fullmatch(pattern,p) for p in paths)
    with (OUT/'device-clean-console.log').open('ab') as log:
        c=setup.Console(setup.PORT,log)
        try:
            shell(c,setup)
            processes=setup.command(c,'ps -ax').decode(errors='replace')
            for line in processes.splitlines():
                fields=line.split()
                if fields and fields[0].isdigit() and any(
                    re.search(r'\s'+re.escape(p)+r'(?:\s|$)',line) for p in paths if 'probe-' in p):
                    setup.command(c,'kill '+fields[0])
            removed=[]
            for path in sorted(paths):
                response=setup.command(c,'rm -f '+path+'; if [ ! -e '+path+' ]; then printf "N7_BUTTONS_REMOVED\\n"; fi')
                if b'N7_BUTTONS_REMOVED' not in response:raise RuntimeError('Cleanup failed: '+path)
                removed.append(path)
            save('device-clean.json',dict(removed=removed,hardware_run=True,rebooted=False))
        finally:c.close()


if __name__ == '__main__':
    OUT.mkdir(parents=True, exist_ok=True)
    actions = {'buttons-analyze': analyze, 'buttons-check': check,
               'buttons-build': build, 'buttons-probe-build': probe, 'buttons-inspect': inspect,
               'buttons-device-build': device_build,'buttons-install': install,'buttons-boot': boot,
               'buttons-test': test_start,'buttons-read': test_read,'buttons-clean': clean}
    if len(sys.argv) != 2 or sys.argv[1] not in actions:
        raise SystemExit('Use tools/run-nexus7.sh ' + '|'.join(actions))
    actions[sys.argv[1]]()
