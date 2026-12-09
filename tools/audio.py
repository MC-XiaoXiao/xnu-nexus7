"""Audio workflow; public entry point: tools/run-nexus7.sh audio-*.
Analysis/check/build actions are offline. Explicit install/boot/test actions access the device.
"""
from pathlib import Path
import hashlib
import json
import os
import re
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/audio'
TEGRA = ROOT / 'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30'
CACHE_SHA = 'cdf6ac4682b6d63d3f7845db74cb823ae40002835307e05f2a0ec208a2df4154'


def run(*args, **kw):
    return subprocess.run([str(a) for a in args], check=True, **kw)


def reference():
    import usb
    sys.path.insert(0, str(TEGRA / 'Analysis'))
    from apple_graphics import Cache
    kp = Path(os.environ.get('NEXUS7_AUDIO_KERNEL', ROOT / 'build/ios6-reference/kernel.macho'))
    data = kp.read_bytes()
    if hashlib.sha256(data).hexdigest() != usb.KERNEL_SHA:
        raise ValueError('Expected original iPad2,5 iOS 6.1.3 10B329 kernel')
    cache = Cache(Path(os.environ.get('NEXUS7_AUDIO_CACHE', ROOT / 'build/gpu-analysis/current-userland/dyld_shared_cache_armv7')), CACHE_SHA)
    return usb.MachO(data), cache


def analyze():
    import usb
    kernel, cache = reference()
    directory = OUT / 'reference'
    directory.mkdir(parents=True, exist_ok=True)
    bundles = {}
    for b in usb.prelink_info(kernel):
        if not any(t in b['CFBundleIdentifier'] for t in ('Audio', 'IOStreamFamily')):
            continue
        ident = b['CFBundleIdentifier']
        bundles[ident] = b
        if ident in ('com.apple.iokit.IOAudio2Family', 'com.apple.iokit.IOStreamFamily',
                     'com.apple.iokit.AppleARMIISAudio', 'com.apple.driver.AppleEmbeddedAudio'):
            data = kernel.read(b['_PrelinkExecutableSourceAddr'], b['_PrelinkExecutableSize'])
            (directory / (b['CFBundleExecutable'] + '.macho')).write_bytes(data)
            (directory / (b['CFBundleExecutable'] + '.json')).write_text(json.dumps(b, indent=2)+'\n')
    assert 'com.apple.iokit.IOAudio2Family' in bundles
    assert 'com.apple.iokit.IOAudioFamily' not in bundles
    images = []
    for i in range(cache.ni):
        va, _, _, p, _ = cache.unpack('<QQQII', cache.io+i*32)
        name = cache.string(p)
        if any(t in name for t in ('AudioToolbox.framework/', 'CoreAudio.framework/', 'MediaToolbox.framework/', 'Celestial.framework/')):
            im = cache.image(va, name)
            for s in im['sections']:
                if s['section'] == '__cstring':
                    a, n = int(s['address'], 16), s['bytes']
                    raw = cache.data[cache.offset(a, n):cache.offset(a, n)+n]
                    im['audio_strings'] = [b.decode(errors='replace') for b in raw.split(b'\0') if b]
            images.append(im)
    (OUT / 'images.json').write_text(json.dumps(images, indent=2)+'\n')
    core = next(i for i in images if i['image'].endswith('/CoreAudio'))
    symbols = cache.local_symbols(core)
    (OUT / 'coreaudio-symbols.json').write_text(json.dumps(symbols, indent=2)+'\n')
    disassemble(cache, core, symbols)
    evidence = dict(firmware='iPad2,5 iOS 6.1.3 10B329', kernel_sha256=usb.KERNEL_SHA,
                    cache_sha256=cache.digest, bundles=bundles,
                    sources=['https://android.googlesource.com/kernel/tegra/+/android-tegra3-grouper-3.1-jb-fr1/'],
                    native_hal='HAL_IOA2PhysicalDevice', io_service_class='IOAudio2Device',
                    open_type=0, timestamp_memory=0, timestamp_layout=['uint64 sample', 'uint64 host', 'uint64 seed', 'uint64 input progress', 'uint64 output progress'],
                    output_memory=0x10000001, input_memory=0x10000002,
                    selectors={'start': 0, 'stop': 1, 'control': 2, 'reserved': 3,
                               'sample_rate': 4, 'stream_format': 5, 'multi_control': 8, 'exchange': 7},
                    limitations=['Source HAL subset, not binary-compatible Apple kext classes',
                                 'No hardware or full mediaserverd execution in offline checks'])
    (OUT / 'analysis.json').write_text(json.dumps(evidence, indent=2)+'\n')
    print('PASS: original iOS6 IOAudio2 family / CoreAudio HAL evidence:', OUT / 'analysis.json')


def disassemble(cache, image, symbols):
    from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB, CS_MODE_ARM
    symbols = {**symbols, **image['exports']}
    names = {int(a, 16) & ~1: n for n, a in symbols.items()}
    names.update({int(a, 16): n for a, n in image['imports'].items()})
    entries = sorted(names)
    lines = []
    for name, address in symbols.items():
        if not any(t in name for t in ('HAL_IOA2PhysicalDevice','HAL_PhysicalDevice')) or name.startswith('__ZNSt'):
            continue
        va = int(address, 16); start = va & ~1
        if start >= 0x39000000:
            continue
        end = next(a for a in entries if a > start)
        md = Cs(CS_ARCH_ARM, CS_MODE_THUMB if va & 1 else CS_MODE_ARM)
        lines.append('\n'+name+' '+hex(start)); regs = {}
        for ins in md.disasm(cache.data[cache.offset(start):cache.offset(start)+end-start], start):
            extra = ''; ops = ins.op_str.split(', ')
            if ins.mnemonic in ('bl', 'blx', 'b', 'b.w') and ops[0].startswith('#'):
                extra = names.get(int(ops[0][1:], 16), '')
            if ins.mnemonic == 'movw':
                regs[ops[0]] = int(ops[1][1:], 0)
            elif ins.mnemonic == 'movt' and ops[0] in regs:
                regs[ops[0]] |= int(ops[1][1:], 0) << 16
            elif ins.mnemonic == 'add' and len(ops) in (2, 3) and ops[-1] == 'pc' and ops[0] in regs:
                a = (regs[ops[0]]+ins.address+4) & 0xffffffff
                regs[ops[0]] = a
                extra = hex(a)
                try:
                    if cache.word(a+4) in (0x7c8, 0x7d0, 0x7c9):
                        extra += ' CFString '+cache.vstring(cache.word(a+8))
                except ValueError:
                    pass
            lines.append('%08x %-9s %-32s %s' % (ins.address, ins.mnemonic, ins.op_str, extra))
    (OUT / 'CoreAudio-HAL.dis').write_text('\n'.join(lines)+'\n')


def check():
    OUT.mkdir(parents=True, exist_ok=True)
    analyze()
    run(sys.executable, ROOT / 'tools/tests/audio-native.py')
    directory = OUT / 'tests'; directory.mkdir(exist_ok=True)
    for source in ('audio-hardware.cpp', 'audio-family.cpp', 'battery.cpp', 'audio-i2c-gpio.cpp', 'gpio.cpp'):
        destination = directory / source.removesuffix('.cpp')
        extra = host_headers(directory) if source == 'audio-family.cpp' else []
        run(os.environ.get('HOST_CXX', 'clang++'), '-std=c++98', '-g', '-Wall', '-Wextra', '-Werror',
            '-Wno-missing-field-initializers', '-Wno-overloaded-virtual', '-fsanitize=address,undefined',
            *extra, ROOT / 'tools/tests' / source, '-o', destination)
        env = {**os.environ, 'ASAN_OPTIONS':'detect_leaks=1:halt_on_error=1', 'UBSAN_OPTIONS':'halt_on_error=1'}
        run(destination, env=env)
    run('bash', '-n', ROOT / 'tools/run-nexus7.sh')
    run(sys.executable, ROOT / 'tools/tests/test-device-tree.py')
    conf_check()
    (OUT / 'checks.json').write_text(json.dumps(dict(host_sanitizers=True, conf_file_switch=True,
        device_access=False, native_framework_execution=False), indent=2)+'\n')


def host_headers(directory):
    headers = ['IOKit/IOService.h','IOKit/IOUserClient.h','IOKit/IOBufferMemoryDescriptor.h',
        'IOKit/IOCommandGate.h','IOKit/IOWorkLoop.h','IOKit/IOLib.h',
        'libkern/c++/OSArray.h','libkern/c++/OSNumber.h','libkern/c++/OSBoolean.h',
        'libkern/c++/OSDictionary.h','libkern/c++/OSString.h','mach/task_info.h','kern/task.h']
    for name in headers:
        p = directory / 'include' / name;p.parent.mkdir(parents=True,exist_ok=True);p.write_text('/* Supplied by audio-iokit-stubs.h */\n')
    return ['-I'+str(directory / 'include')]


def conf_check():
    # Execute the real XNU config utility, with and without these options.
    candidates = list((ROOT / 'build').glob('obj-nexus7*/SETUP/config/config'))
    if not candidates:
        raise RuntimeError('Run audio-build once to generate the kernel config utility')
    config = max(candidates, key=lambda p:p.stat().st_mtime)
    for enabled in (False,True):
        directory = OUT / ('conf-on' if enabled else 'conf-off');directory.mkdir(parents=True,exist_ok=True)
        generated=config.parents[2]/'DEVELOPMENT_ARM_TEGRA30_NEXUS7/iokit/DEVELOPMENT/config.DEVELOPMENT_ARM'
        source=generated.read_text()
        if enabled:
            for option in ('IOAUDIO2_FAMILY','TEGRA30_AUDIO','TEGRA30_I2C5','TEGRA30_GPIO'):
                if not re.search(r'^options\s+'+option+r'\s*$',source,re.M):source+='\noptions '+option+'\n'
        if not enabled:
            source = re.sub(r'^options\s+(IOAUDIO2_FAMILY|TEGRA30_AUDIO|TEGRA30_I2C5|TEGRA30_GPIO)\s*\n','',source,flags=re.M)
        source = re.sub(r'^objectdir\s+"[^\"]+"','objectdir "'+str(directory)+'"',source,flags=re.M)
        path=directory/'config.DEVELOPMENT_ARM';path.write_text(source)
        run(config,'-c',ROOT/'xnu/iokit/conf',path,stdout=subprocess.DEVNULL)
        text=(directory/'Makefile').read_text()
        for name in ('IOAudio2Device.cpo','Tegra30Audio.cpo','Tegra30I2C5.cpo','Tegra30GPIO.cpo'):
            assert (name in text)==enabled, name
        flags=['-DTEGRA30_AUDIO','-DIOAUDIO2_FAMILY','-DTEGRA30_I2C5','-DTEGRA30_GPIO'] if enabled else []
        text=subprocess.check_output(['clang','-E','-P','-D__arm__',*flags,str(ROOT/'xnu/iokit/KernelConfigTables.cpp')],text=True)
        assert ('nvidia,tegra30-grouper-audio' in text)==enabled
        assert ('nvidia,tegra30-gpio' in text)==enabled
    for missing in ('IOAUDIO2_FAMILY','TEGRA30_I2C5','TEGRA30_GPIO'):
        directory=OUT/('conf-without-'+missing.lower());directory.mkdir(parents=True,exist_ok=True)
        source=(OUT/'conf-on/config.DEVELOPMENT_ARM').read_text()
        source=re.sub(r'^options\s+'+missing+r'\s*\n','',source,flags=re.M)
        source=re.sub(r'^objectdir\s+"[^\"]+"','objectdir "'+str(directory)+'"',source,flags=re.M)
        path=directory/'config.DEVELOPMENT_ARM';path.write_text(source)
        run(config,'-c',ROOT/'xnu/iokit/conf',path,stdout=subprocess.DEVNULL)
        makefile=(directory/'Makefile').read_text();assert 'Tegra30Audio.cpo' not in makefile
        if missing in ('TEGRA30_I2C5','TEGRA30_GPIO'):assert 'Tegra30Battery.cpo' not in makefile
        flags=['-D'+option for option in ('TEGRA30_AUDIO','IOAUDIO2_FAMILY','TEGRA30_I2C5','TEGRA30_GPIO') if option!=missing]
        text=subprocess.check_output(['clang','-E','-P','-D__arm__',*flags,str(ROOT/'xnu/iokit/KernelConfigTables.cpp')],text=True)
        assert 'nvidia,tegra30-grouper-audio' not in text
    print('PASS: actual kernel conf/files enables/excludes audio family, bus, driver and matching')


def payload():
    import usb
    directory=OUT/'payload';directory.mkdir(parents=True,exist_ok=True)
    link=directory/'link-only';link.mkdir(exist_ok=True)
    pack=lambda *v:struct.pack('<'+'I'*len(v),*v)
    name16=lambda v:v.encode().ljust(16,b'\0')
    names=('_dlopen','_dlsym','_printf','_usleep','dyld_stub_binder')
    strings,symbols=b'\0',b''
    for i,name in enumerate(names):
        symbols+=struct.pack('<IBBHI',len(strings),15,1,0,0x1000+i*4);strings+=name.encode()+b'\0'
    text=pack(1,124)+name16('__TEXT')+pack(0,0x2000,0,0x2000,7,5,1,0)
    text+=name16('__text')+name16('__TEXT')+pack(0x1000,len(names)*4,0x1000,2,0,0,0x80000400,0,0)
    ident=b'/usr/lib/libSystem.B.dylib\0';length=usb.align(24+len(ident),4)
    segment=pack(1,56)+name16('__LINKEDIT')+pack(0x2000,0x1000,0x2000,0x1000,7,1,0,0)
    commands=text+segment+pack(13,length,24,0,0,0)+ident.ljust(length-24,b'\0')
    commands+=pack(2,24,0x2000,len(names),0x2000+len(symbols),len(strings))
    commands+=pack(11,80,0,0,0,len(names),len(names),0,*([0]*12))
    image=(pack(0xfeedface,12,9,6,5,len(commands),0x80)+commands).ljust(0x1000,b'\0')
    image+=(bytes.fromhex('1eff2fe1')*len(names)).ljust(0x1000,b'\0')+symbols+strings
    (link/'libSystem.dylib').write_bytes(image)
    obj=directory/'audio.o'
    run(os.environ.get('NEXUS7_CLANG','clang'),'-target','armv7-apple-ios6.0','-marm','-Os',
        '-ffreestanding','-fno-builtin','-fno-stack-protector','-Wall','-Wextra','-Werror',
        '-c',ROOT/'tools/payload/nexus7-audio-probe.c','-o',obj)
    toolchain=Path(os.environ.get('NEXUS7_CCTOOLS','/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))
    executable=directory/'nexus7-audio-probe'
    run(toolchain/'arm-apple-darwin11-ld','-arch','armv7','-iphoneos_version_min','6.0','-e','_main',
        '-o',executable,obj,'-L'+str(link),'-lSystem')
    m=usb.MachO(executable.read_bytes());assert m.kind==2
    for name in ('nexus7-reboot.c','nexus7-init.S'):
        run(os.environ.get('NEXUS7_CLANG','clang'),'-target','armv7-apple-ios6.0','-marm','-Os',
            '-ffreestanding','-fno-builtin','-fno-stack-protector','-Wall','-Wextra','-Werror',
            '-c',ROOT/'tools/payload'/name,'-o',directory/(name+'.o'))
    run(toolchain/'arm-apple-darwin11-ld','-arch','armv7','-static','-e','_start',
        directory/'nexus7-reboot.c.o',directory/'nexus7-init.S.o','-o',directory/'nexus7-reboot')
    (directory/'payload.json').write_text(json.dumps(dict(architecture='ARMv7',minimum_ios='6.0',
        frameworks=['CoreAudio','AudioToolbox'],default_action='read-only device enumeration',
        playback_requires='--play',installed=False,executed=False),indent=2)+'\n')
    # The reused helper's battery executable is an intermediate, not an audio payload.
    (directory/'nexus7-battery-probe').unlink(missing_ok=True)
    (directory/'probe.json').unlink(missing_ok=True)
    print('PASS: Apple AudioQueue/CoreAudio payload built; not installed or executed:',executable)


def build():
    OUT.mkdir(parents=True,exist_ok=True)
    env={**os.environ,'NEXUS7_OBJROOT':os.environ.get('NEXUS7_AUDIO_OBJROOT',str(ROOT/'build/obj-nexus7-audio')),
         'NEXUS7_BUILD_ROOT':str(OUT/'kernel'),'NEXUS7_UART_PHYS':'0x70006000'}
    with (OUT/'build-console.log').open('w') as log:
        run(ROOT/'tools/build-nexus7.sh',env=env,stdout=log,stderr=subprocess.STDOUT)
    check();payload()
    print('PASS: offline kernel:',OUT/'kernel/output/mach_kernel')


def device_build():
    import shutil
    snapshot=OUT/'kernel-source';snapshot.mkdir(parents=True,exist_ok=True)
    for name in ('xnu','tools','boot'):
        shutil.copytree(ROOT/name,snapshot/name,dirs_exist_ok=True,
            ignore=shutil.ignore_patterns('__pycache__','*.i64'))
    conf=snapshot/'xnu/iokit/conf/MASTER.arm.tegra30_nexus7'
    excluded=('TEGRA30_GRAPHICS','TEGRA30_USB','TEGRA30_LEGACY_DISPLAY','IONETWORKING_FAMILY',
              'SDIO_FAMILY','TEGRA30_SDIO','IO80211_FAMILY','BRCM_SDIO','BRCM_WLAN_FIRMWARE')
    if os.environ.get('NEXUS7_AUDIO_ISOLATE_I2C')=='1':excluded+=('TEGRA30_BATTERY',)
    text=conf.read_text()
    for option in excluded:
        text=re.sub(r'^options '+option+r'\s*$', '# audio profile excludes '+option,text,flags=re.M)
    text=text.rstrip()+'\noptions MOBILE_FRAMEBUFFER\noptions TEGRA30_USERLAND\n'
    conf.write_text(text)
    stamp=OUT/'device-iokit-options.sha256'
    signature=hashlib.sha256(text.encode()).hexdigest()
    if not stamp.exists() or stamp.read_text()!=signature:
        component=OUT/'device-objects/DEVELOPMENT_ARM_TEGRA30_NEXUS7/iokit/DEVELOPMENT'
        for suffix in ('*.cpo','*.d','*.d~'):
            for path in component.glob(suffix):path.unlink()
        stamp.write_text(signature)
    env={**os.environ,'NEXUS7_OBJROOT':str(OUT/'device-objects'),
         'NEXUS7_BUILD_ROOT':str(OUT/'device-kernel'),'NEXUS7_UART_PHYS':'0x70006000',
         'NEXUS7_MIG':str(ROOT/'build/host-mig')}
    with (OUT/'device-build.log').open('w') as log:
        run(snapshot/'tools/build-nexus7.sh',env=env,stdout=log,stderr=subprocess.STDOUT)
    profile=OUT/'native-firmware.dts'
    board=(ROOT/'boot/device-tree/nexus7.dts').read_text()
    board=re.sub(r'\n        usb-device \{[^{}]*\n        \};','',board)
    board=board.replace('model = "Nexus 7 (2012)";','model = "iPad2,5";',1)
    route_profile=os.environ.get('NEXUS7_AUDIO_ROUTE_PROFILE','K93AP')
    if route_profile not in ('P105AP','K93AP'):raise ValueError('Unsupported Apple audio route profile')
    board=board.replace('compatible = "nvidia,tegra30";','compatible = "'+route_profile+'", "nvidia,tegra30";',1)
    profile.write_text(board)
    tree=OUT/'native-firmware.adt'
    run(sys.executable,ROOT/'tools/build-device-tree.py','--board',profile,'--uart','0x70006000','--out',tree)
    run(ROOT/'tools/build-xnu-shim.sh',env={**os.environ,'SHIM_PLATFORM':'nexus7',
        'SHIM_UART_PHYS':'0x70006000','SHIM_OUT':str(OUT/'shim'),'SHIM_BOARD':str(profile)})
    args='-v debug=0x8 keepsyms=1 serial=3 rd=disk0s2 init=/usr/libexec/nexus7-init nexus7_user_darwin=13 launchctl_enforce_codesign=0 cpus=1 n7g=0 nexus7_display=0 nexus7_lcd=1 nexus7_lcd_cold=1 nexus7_mobilefb=1 nexus7_setup_trace=1'
    if os.environ.get('NEXUS7_AUDIO_SELFTEST')=='1':args+=' nexus7_audio_selftest=1'
    run(sys.executable,ROOT/'tools/package-xnu-boot.py','--kernel',OUT/'device-kernel/output/mach_kernel',
        '--shim',OUT/'shim/xnu-shim.bin','--kernel-uart','UARTA','--device-tree',tree,
        '--memory-mib','512','--bootargs',args,'--out',OUT/'bundle')
    payload();print('Audio device bundle:',OUT/'bundle')


def current_build():
    """Build all current platform drivers, retaining the accepted four-CPU profile.

    The older audio-device-build intentionally isolates audio from GPU/USB. This
    entry point includes current pmap/GPU fixes and never replaces that bundle
    or the previously accepted production image. No device tools are invoked.
    """
    import shutil
    directory=Path(os.environ.get('NEXUS7_AUDIO_CURRENT_OUT',ROOT/'build/audio-current')).resolve()
    baseline=ROOT/'build/watchdog-live-20261018/quad-production'
    if not directory.is_relative_to(ROOT/'build') or directory in (ROOT/'build',baseline) or \
        directory.is_relative_to(ROOT/'build/watchdog-live-20261018'):
        raise ValueError('Use an independent audio output directory under build/')
    directory.mkdir(parents=True,exist_ok=True)
    def sources(base):
        return {str(p.relative_to(base)):hashlib.sha256(p.read_bytes()).hexdigest()
                for name in ('xnu','tools','boot') for p in sorted((base/name).rglob('*'))
                if p.is_file() and '__pycache__' not in p.parts and p.suffix!='.i64'}
    before=sources(ROOT)
    snapshot=directory/'source'
    for name in ('xnu','tools','boot'):
        shutil.copytree(ROOT/name,snapshot/name,dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns('__pycache__','*.i64'))
    if sources(snapshot)!=before:
        raise RuntimeError('Source snapshot changed during copy; rerun from stable sources')
    conf=snapshot/'xnu/iokit/conf/MASTER.arm.tegra30_nexus7'
    text=conf.read_text()
    if not re.search(r'^options\s+TEGRA30_USERLAND\s*$',text,re.M):
        conf.write_text(text.rstrip()+'\noptions TEGRA30_USERLAND\n')
    manifest=json.loads((baseline/'manifest.json').read_text())
    for name,item in manifest['files'].items():
        if hashlib.sha256((baseline/name).read_bytes()).hexdigest()!=item['sha256']:
            raise RuntimeError('Accepted production input changed: '+name)
    args=manifest['bootargs'].split()
    if 'cpus=4' not in args or 'n7g=1' not in args:
        raise ValueError('Expected the accepted four-CPU graphics profile')
    args=[v for v in args if not v.startswith(('nexus7_audio_trace=','nexus7_audio_selftest='))]
    args.append('nexus7_audio_trace=1')
    if os.environ.get('NEXUS7_AUDIO_SELFTEST')=='1':args.append('nexus7_audio_selftest=1')
    args=' '.join(args)
    if len(args)>255:raise ValueError('Diagnostic boot arguments exceed the shim limit')
    pinned=sources(snapshot)
    receipt=dict(state='building',device_accessed=False,hardware_boot_tested=False,
                 source_sha256=pinned,root_source_sha256=before,
                 conf_adjustment='Add TEGRA30_USERLAND only; keep all current platform options',
                 baseline_manifest=manifest,bootargs=args,memory_mib=manifest['memory_mib'])
    receipt_path=directory/'candidate.json'
    receipt_path.write_text(json.dumps(receipt,indent=2)+'\n')
    env={**os.environ,'NEXUS7_BUILD_ROOT':str(directory/'kernel'),
         'NEXUS7_OBJROOT':str(directory/'objects'),'NEXUS7_UART_PHYS':'0x70006000',
         'NEXUS7_ABI_DEFAULT':'13','NEXUS7_MIG':str(ROOT/'build/host-mig')}
    with (directory/'build-console.log').open('w') as log:
        run(snapshot/'tools/build-nexus7.sh',env=env,stdout=log,stderr=subprocess.STDOUT)
    if sources(snapshot)!=pinned or sources(ROOT)!=before:
        raise RuntimeError('Sources changed during the build; candidate is unverified')
    sys.path.insert(0,str(snapshot/'tools/gpu'))
    from firmware_board import native_board_profile
    board=directory/'native-firmware.dts'
    board.write_text(native_board_profile((snapshot/'boot/device-tree/nexus7.dts').read_text()))
    shim=directory/'shim'
    # A snapshot has no build/ host tools. Resolve the existing local Apple
    # compiler from the primary workspace, then pass its absolute path.
    dtc=os.environ.get('NEXUS7_APPLE_DTC') or subprocess.check_output(
        ['bash',str(ROOT/'tools/build-apple-dtc.sh')],text=True).strip()
    run(snapshot/'tools/build-xnu-shim.sh',env={**os.environ,'SHIM_PLATFORM':'nexus7',
        'SHIM_UART_PHYS':'0x70006000','SHIM_OUT':str(shim),'SHIM_BOARD':str(board),
        'NEXUS7_APPLE_DTC':str(Path(dtc).resolve())})
    run(sys.executable,snapshot/'tools/package-xnu-boot.py',
        '--kernel',directory/'kernel/output/mach_kernel','--shim',shim/'xnu-shim.bin',
        '--device-tree',shim/'xnu-device-tree.adt','--kernel-uart','UARTA',
        '--memory-mib',manifest['memory_mib'],'--bootargs',args,'--out',directory/'bundle')
    receipt.update(state='compiled',compiled=True,
        verification=json.loads((directory/'kernel/verification.json').read_text()),
        bundle_manifest=json.loads((directory/'bundle/manifest.json').read_text()))
    receipt_path.write_text(json.dumps(receipt,indent=2)+'\n')
    print('Built current four-CPU audio candidate; not installed or booted:',directory/'bundle')


def inspect():
    import importlib
    import time
    setup=importlib.import_module('setup-userland')
    with (OUT/'device-inspect.log').open('ab') as log:
        c=console_class(setup.Console)(setup.PORT,log)
        try:
            c.write(b'\x11\x03\r\n');data=b'';end=time.monotonic()+15
            while time.monotonic()<end:
                data+=c.read(.2)
                if setup.PROMPT.search(data):break
            if not setup.PROMPT.search(data):raise RuntimeError('Requires booted iOS bash')
            prepare_shell(c,setup)
            setup.command(c,'ps -ax | grep "/usr/sbin/mediaserverd" | grep -v grep')
            setup.command(c,'tail -60 /private/var/tmp/nexus7-setup-com.apple.mediaserverd.log')
            setup.command(c,'ps -ax | grep -E "SpringBoard|backboardd|DataMigr"')
            for name in ('com.apple.datamigrator','com.apple.backboardd','com.apple.SpringBoard'):
                setup.command(c,'tail -25 /private/var/tmp/nexus7-setup-'+name+'.log')
            setup.command(c,'ls -l /private/var/mobile/Library/Preferences/com.apple.backboardd.plist')
        finally:c.close()



def console_class(base):
    class AudioConsole(base):
        def __init__(self,*args):
            super().__init__(*args);self.pending=b'';self.userland=False
        def read(self,timeout):
            if self.pending:
                data=self.pending;self.pending=b'';return data.replace(b'\0',b'')
            return super().read(timeout).replace(b'\0',b'')
        def line(self,text):
            import time
            if not self.userland:return super().line(text)
            # Bash readline redraws long lines. Pace RX and drain TX together.
            for i,byte in enumerate(text.encode('ascii')+b'\n'):
                self.write(bytes((byte,)));time.sleep(.025)
                if i%16==15:self.pending+=super().read(0)
    return AudioConsole


def prepare_shell(c,setup):
    import time
    c.userland=True
    # Short commands avoid readline redraws before turning editing/echo off.
    for command in ('set +o emacs','set +H','stty sane -echo -ixon -ixoff'):
        c.line(command);data=b'';end=time.monotonic()+15
        while time.monotonic()<end:
            data+=c.read(.2)
            if setup.PROMPT.search(data):break
        else:raise RuntimeError('Could not prepare the native bash console')


def reboot(c,setup):
    import time
    c.write(b'\x11\x03\r\n');data=b'';end=time.monotonic()+15
    while time.monotonic()<end:
        data+=c.read(.2)
        if setup.PROMPT.search(data) or setup.U.PROMPT.search(data):break
    if setup.U.PROMPT.search(data):return
    if not setup.PROMPT.search(data):raise RuntimeError('No recognized target prompt for audio reboot')
    prepare_shell(c,setup)
    ready=setup.command(c,'if [ -x /sbin/nexus7-reboot ]; then echo N7_REBOOT_READY; fi')
    target='/sbin/nexus7-reboot'
    if not re.search(rb'(?:^|\n)N7_REBOOT_READY(?:\n|$)',ready.replace(b'\r',b'')):
        payload=OUT/'payload/nexus7-reboot'
        assert payload.is_file()
        target='/private/var/tmp/nexus7-audio-reboot'
        setup.command(c,'set +o emacs; stty sane -echo -ixon -ixoff')
        setup.command(c,': >'+target)
        contents=payload.read_bytes()
        for i in range(0,len(contents),16):
            escaped=''.join('\\%03o'%b for b in contents[i:i+16])
            reply=setup.command(c,"printf '%b' '"+escaped+"' >>"+target)
            if b'status=0' not in reply:raise RuntimeError('Could not stage audio reboot helper')
        setup.command(c,'chmod 755 '+target)
    c.line(target);data=b'';end=time.monotonic()+60
    while time.monotonic()<end:
        data+=c.read(.2)
        if setup.U.PROMPT.search(data):c.userland=False;setup.U.watchdog_stop(c);return
    raise RuntimeError('Audio reboot helper did not reach U-Boot')

def upload_kernel(c,path,address):
    import importlib
    u=importlib.import_module('uboot-xnu')
    if os.environ.get('NEXUS7_AUDIO_TRANSPORT','fastboot')!='fastboot':
        raise ValueError('Audio boot payloads require USB fastboot; serial uploads are disabled')
    return u.ensure_upload(c,path,address,'fastboot',force=True)


def device_boot():
    import importlib
    setup=importlib.import_module('setup-userland');mobile=importlib.import_module('mobilefb')
    old=mobile.OUT;mobile.OUT=OUT
    try:
        with (OUT/'device-boot.log').open('ab') as log:
            c=console_class(mobile.RecoveryConsole)(setup.PORT,log)
            try:
                reboot(c,setup)
                mobile.boot_console(c,upload_kernel,upload_kernel)
            finally:c.close()
    finally:mobile.OUT=old


def install():
    import importlib
    import plistlib
    import time
    setup=importlib.import_module('setup-userland');mobile=importlib.import_module('mobilefb')
    source=OUT/'payload/nexus7-audio-probe';assert source.is_file()
    files=[(source,'/usr/bin/nexus7-audio-probe'),(OUT/'payload/nexus7-reboot','/sbin/nexus7-reboot')]
    with (OUT/'install-reboot.log').open('ab') as log:
        c=console_class(setup.Console)(setup.PORT,log)
        try:reboot(c,setup)
        finally:c.close()
    with setup.ums() as partition:
        version=plistlib.loads(setup.volume(partition,'cat','/System/Library/CoreServices/SystemVersion.plist'))
        assert version['ProductBuildVersion']=='10B329'
        old=mobile.OUT;mobile.OUT=OUT
        try:metadata=mobile.catalog_backup(partition,[destination for _,destination in files])
        finally:mobile.OUT=old
        directory=OUT/('payload-backup-'+str(time.time_ns()));directory.mkdir()
        records={}
        for source,destination in files:
            try:before=setup.volume(partition,'cat',destination)
            except RuntimeError:before=None
            if before is not None:(directory/destination.strip('/').replace('/','_')).write_bytes(before)
            contents=source.read_bytes()
            if before!=contents:setup.volume(partition,'add',source,destination)
            setup.volume(partition,'chmod','755',destination);setup.volume(partition,'chown','0:0',destination)
            assert setup.volume(partition,'cat',destination)==contents
            records[destination]=dict(sha256=hashlib.sha256(contents).hexdigest(),readback_verified=True,changed=before!=contents)
            print('Verified installation:',destination,flush=True)
        (OUT/'installed.json').write_text(json.dumps(dict(files=records,
            previous_file_backup=str(directory),catalog_backup=metadata,rootfs_other_files_modified=False),indent=2)+'\n')


def test():
    import importlib
    import time
    setup=importlib.import_module('setup-userland')
    seconds=int(os.environ.get('NEXUS7_AUDIO_SECONDS','180'))
    assert 30<=seconds<=1800
    directory=OUT/('device-test-'+str(time.time_ns()));directory.mkdir(parents=True)
    results=[]
    with (directory/'serial.log').open('wb') as log:
        c=console_class(setup.Console)(setup.PORT,log)
        try:
            c.write(b'\x11\x03\r\n');data=b'';end=time.monotonic()+15
            while time.monotonic()<end:
                data+=c.read(.2)
                if setup.PROMPT.search(data):break
            assert setup.PROMPT.search(data),'Requires booted iOS bash'
            prepare_shell(c,setup)
            before=setup.command(c,'ps -ax | grep "/usr/sbin/mediaserverd" | grep -v grep')
            pids=re.findall(rb'(?:^|\n)\s*(\d+)\s+[^\n]*/usr/sbin/mediaserverd\s*(?:\n|$)',before.replace(b'\r',b''))
            if len(pids)!=1:raise RuntimeError('Expected one mediaserverd before playback')
            first=int(pids[0])
            # AudioHardwareGetProperty initializes a second local HAL, which
            # competes with mediaserverd for hog mode. Test the application API.
            remote='/private/var/tmp/nexus7-audio-play.log'
            activity=setup.command(c,'/usr/bin/nexus7-audio-probe --play >'+remote+' 2>&1 & n7_audio_pid=$!')
            end=time.monotonic()+45;play=b''
            while time.monotonic()<end:
                running=setup.command(c,'if kill -0 "$n7_audio_pid" 2>/dev/null; then echo N7_AUDIO_RUNNING; fi')
                activity+=running
                if b'\nN7_AUDIO_RUNNING' not in running.replace(b'\r',b''):
                    play=setup.command(c,'wait "$n7_audio_pid"; n7_audio_status=$?; cat '+remote+'; printf "\\nN7_AUDIO_EXIT=%s\\n" "$n7_audio_status"')
                    break
                activity+=c.read(.5)
            if not play:
                setup.command(c,'kill -TERM "$n7_audio_pid"; tail -20 '+remote)
                raise RuntimeError('AudioQueue probe exceeded 45 seconds; cancelled without rebooting')
            if b'[audio] AudioQueue result=0' not in play or b'N7_AUDIO_EXIT=0' not in play:
                raise RuntimeError('Apple AudioQueue playback failed; see serial log')
            dma=re.findall(rb'\[audio\] DMA fault=(-?\d+) frames=(\d+)',play)
            starts=re.findall(rb'\[audio\] DMA starts=(\d+)',play)
            new_session=len(starts)==2 and int(starts[-1])>int(starts[0])
            # The already-installed pre-counter probe remains usable: require
            # a successful hardware start (which resets completion counts),
            # followed by new completions, rather than the earlier self-test.
            legacy_session=not starts and len(dma)==2 and int(dma[-1][1])>=4096 and b'[audio] DMA start requested' in activity+play and b'[audio] start-us=' in activity+play
            if not (new_session or legacy_session):
                raise RuntimeError('AudioQueue did not start a new hardware DMA session; see serial log')
            if not dma or dma[-1][0]!=b'0' or int(dma[-1][1])<4096:
                raise RuntimeError('AudioQueue returned success without verified hardware DMA completion; see serial log')
            started=time.monotonic()
            while time.monotonic()-started<=seconds:
                output=setup.command(c,'ps -ax | grep "/usr/sbin/mediaserverd" | grep -v grep; tail -8 /private/var/tmp/nexus7-setup-com.apple.mediaserverd.log',timeout=30)
                cleaned=output.replace(b'\r',b'')
                pids=re.findall(rb'(?:^|\n)\s*(\d+)\s+[^\n]*/usr/sbin/mediaserverd\s*(?:\n|$)',cleaned)
                if len(pids)!=1:raise RuntimeError('Expected exactly one mediaserverd process')
                pid=int(pids[0])
                results.append(dict(elapsed_seconds=round(time.monotonic()-started,2),pid=pid))
                (directory/'results.json').write_text(json.dumps(dict(samples=results,initial_pid=first,
                    audioqueue_result=0,dma_before=int(dma[0][1]),dma_after=int(dma[-1][1]),
                    new_dma_session=True,start_counter_available=bool(starts),
                    stable=all(r['pid']==first for r in results)),indent=2)+'\n')
                if pid!=first:raise RuntimeError('mediaserverd restarted during observation')
                until=min(started+seconds,time.monotonic()+10)
                while time.monotonic()<until:
                    c.read(min(.5,until-time.monotonic()))
                if time.monotonic()>=started+seconds:break
            final=setup.command(c,'ps -ax | grep "/usr/sbin/mediaserverd" | grep -v grep')
            pids=re.findall(rb'(?:^|\n)\s*(\d+)\s+[^\n]*/usr/sbin/mediaserverd\s*(?:\n|$)',final.replace(b'\r',b''))
            if len(pids)!=1 or int(pids[0])!=first:
                raise RuntimeError('mediaserverd changed at the end of observation')
            result=json.loads((directory/'results.json').read_text())
            result.update(completed=True,observation_seconds=seconds,final_pid=int(pids[0]))
            (directory/'results.json').write_text(json.dumps(result,indent=2)+'\n')
            print('PASS: native Apple AudioQueue played; mediaserverd PID',first,'stable for',seconds,'seconds:',directory)
        finally:c.close()


def hardware_read():
    import importlib
    setup=importlib.import_module('setup-userland')
    with (OUT/'uboot-audio-read.log').open('wb') as log:
        c=console_class(setup.Console)(setup.PORT,log)
        try:
            reboot(c,setup)
            c.connect(True)
            for command in ('i2c bus','i2c dev 0','i2c md 1c ff.1 2','i2c md 55 00.1 2',
                            'md.l 700032b4 2','md.l 6000d604 1','md.l 7000d000 1','md.l 60006128 1','md.l 7000d06c 1','md.l 7000d000 1c'):
                print(c.command(command).decode(errors='replace'),flush=True)
        finally:c.close()


def volume_check():
    import importlib
    setup=importlib.import_module('setup-userland')
    # UMS exposes an unmounted volume. This action only diagnoses it; the
    # kernel reported allocation-bitmap errors while loading the framework.
    with (OUT/'volume-check-reboot.log').open('ab') as log:
        c=console_class(setup.Console)(setup.PORT,log)
        try:reboot(c,setup)
        finally:c.close()
    setup.check_volume(repair=False)
    for name in ('volume-check.log','volume-check.json'):
        (OUT/name).write_bytes((setup.OUT/name).read_bytes())


def reflash():
    """Recreate System after the user's explicit authorization to discard it."""
    import importlib
    import errno
    setup=importlib.import_module('setup-userland')
    rootfs=importlib.import_module('rootfs-nexus7')
    old=json.loads((rootfs.OUT/'manifest.json').read_text())
    configuration=json.loads((setup.OUT/'service-configuration.json').read_text())
    assert configuration['default_firmware_startup']
    records=json.loads((setup.OUT/'installed.json').read_text())
    files=[]
    for destination,record in records.items():
        source=Path(record['source'])
        assert source.is_file() and setup.sha(source.read_bytes())==record['sha256'],destination
        files.append((source,destination,'644' if destination.endswith('.plist') or destination=='/private/etc/launchd.conf' else '755'))
    payload()
    files.extend((OUT/'payload'/name,destination,'755') for name,destination in
        (('nexus7-audio-probe','/usr/bin/nexus7-audio-probe'),('nexus7-reboot','/sbin/nexus7-reboot')))
    rootfs.prepare(Path(old['ipsw']))
    image=rootfs.OUT/'nexus7-root.hfs'
    for source,destination,mode in files:
        rootfs.run(rootfs.HFS,image,'add',source,destination)
        rootfs.run(rootfs.HFS,image,'chmod',mode,destination)
        rootfs.run(rootfs.HFS,image,'chown','0:0',destination)
        assert rootfs.run(rootfs.HFS,image,'cat',destination)==source.read_bytes(),destination
    checker=setup.OUT/'reference/hfsprogs/sbin/fsck.hfsplus'
    with (OUT/'reflash-image-check.log').open('wb') as log:
        fixed=subprocess.run([str(checker),'-fy',str(image)],stdout=log,stderr=subprocess.STDOUT)
        assert fixed.returncode in (0,1), 'Fresh image filesystem repair failed'
        run(checker,'-fn',image,stdout=log,stderr=subprocess.STDOUT)
    manifest=json.loads((rootfs.OUT/'manifest.json').read_text())
    extents=[];allocated=hashlib.sha256()
    with image.open('rb') as f:
        pos=0
        while pos<rootfs.SIZE:
            try:begin=os.lseek(f.fileno(),pos,os.SEEK_DATA)
            except OSError as error:
                if error.errno==errno.ENXIO:break
                raise
            end=min(rootfs.SIZE,os.lseek(f.fileno(),begin,os.SEEK_HOLE))
            assert begin%512==end%512==0
            extents.append([begin,end-begin]);f.seek(begin)
            while f.tell()<end:allocated.update(f.read(min(4*1024**2,end-f.tell())))
            pos=end
    manifest.update(allocated_extents=extents,allocated_bytes=sum(n for _,n in extents),
        allocated_sha256=allocated.hexdigest(),sha256=rootfs.digest(image),
        audio_service_configuration='Original default firmware services with diagnostic log redirection',
        audio_payloads={destination:setup.sha(source.read_bytes()) for source,destination,_ in files[-2:]})
    (rootfs.OUT/'manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
    print('PASS: fresh System image and native payloads checked; flashing verified data extents',flush=True)
    rootfs.install_fastboot(setup.PORT)
    setup.check_volume(repair=False)
    assert json.loads((setup.OUT/'volume-check.json').read_text())['returncode']==0
    (OUT/'installed.json').write_text(json.dumps(dict(files={destination:dict(
        sha256=setup.sha(source.read_bytes()),readback_verified=True) for source,destination,_ in files[-2:]},
        installed_with_fresh_system=True,image_readback_verified=True),indent=2)+'\n')
    (OUT/'reflash.json').write_text(json.dumps(dict(system_recreated=True,
        filesystem_check_passed=True,boot_partition_preserved=True,
        image_sha256=manifest['sha256']),indent=2)+'\n')
    print('PASS: fresh System flashed, read back and filesystem checked',flush=True)


if __name__=='__main__':
    actions={'audio-analyze':analyze,'audio-check':check,'audio-build':build,'audio-payload':payload,'audio-device-build':device_build,'audio-current-build':current_build,'audio-inspect':inspect,'audio-boot':device_boot,'audio-install':install,'audio-test':test,'audio-hardware-read':hardware_read,'audio-volume-check':volume_check,'audio-reflash':reflash}
    if len(sys.argv)!=2 or sys.argv[1] not in actions:
        raise SystemExit('Use tools/run-nexus7.sh audio-{analyze,check,build,payload}')
    actions[sys.argv[1]]()
