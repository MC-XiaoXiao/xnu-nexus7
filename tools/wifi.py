"""Offline WiFi analysis, payload preparation, checks and build.
Only invoked through tools/run-nexus7.sh; never opens a device transport.
"""
from pathlib import Path
import argparse
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tarfile
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/wifi'
REF = OUT / 'reference'
GENERIC = ROOT / 'xnu/iokit/Drivers/KernelBuiltIn'
CACHE_SHA = 'cdf6ac4682b6d63d3f7845db74cb823ae40002835307e05f2a0ec208a2df4154'
WIFID_SHA = '175b89ee4430fc7c89eb39735894f36937f4bf05cb1898cc02db6100ec10cd43'
CONFIGD_SHA = '79ba13d65b96a0d884abccfdfec707c49ff34ad0f032851bca43a747d0ae0e0d'
BOARD_ARCHIVE_SHA = '312364d35bdb22282064026dc69cc0ba3670c9654d9a2e3e21761a39d9c14756'
BOARD_NVRAM_SHA = '535b5c243c8257a1dd23a70ae73b62cf2585645aea5d5edd4df99fc80da7676b'
FIRMWARE_SHA = 'd3badb849723d7ae9174f833a359bdd1c9da619d0056d47154add5deec7fc045'


def run(*args, **kwargs):
    return subprocess.run([str(a) for a in args], check=True, **kwargs)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def analyze():
    import usb
    REF.mkdir(parents=True, exist_ok=True)
    path = ROOT / 'build/usb/reference/kernel.p105'
    if not path.exists():
        usb.reference()
    raw = path.read_bytes()
    if sha(raw) != usb.KERNEL_SHA:
        raise ValueError('WiFi ABI analysis requires iPad2,5 iOS 6.1.3 10B329')
    kernel = usb.MachO(raw)
    selected = {}
    for bundle in usb.prelink_info(kernel):
        name = bundle['CFBundleIdentifier']
        if name not in ('com.apple.iokit.IONetworkingFamily', 'com.apple.iokit.IO80211Family',
                        'com.apple.iokit.IOSDIOFamily', 'com.apple.driver.AppleIOPSDIO',
                        'com.apple.driver.AppleBCMWLANCore', 'com.apple.driver.AppleBCMWLANBusInterfaceSDIO'):
            continue
        data = kernel.read(bundle['_PrelinkExecutableSourceAddr'], bundle['_PrelinkExecutableSize'])
        (REF / (bundle['CFBundleExecutable'] + '.macho')).write_bytes(data)
        (REF / (bundle['CFBundleExecutable'] + '.json')).write_text(json.dumps(bundle, indent=2) + '\n')
        selected[name] = dict(version=bundle['CFBundleVersion'], sha256=sha(data),
                             address=hex(bundle['_PrelinkExecutableSourceAddr']),
                             dependencies=bundle['OSBundleLibraries'],
                             personalities=bundle['IOKitPersonalities'])
    sys.path.insert(0, str(GENERIC / 'ARM/Tegra30/Analysis'))
    from apple_graphics import Cache
    cache = Cache(Path(os.environ.get('WIFI_REFERENCE_CACHE', ROOT / 'build/gpu-analysis/firmware-ipad25/dyld_shared_cache_armv7')), CACHE_SHA)
    images = {}
    for i in range(cache.ni):
        address, _, _, offset, _ = cache.unpack('<QQQII', cache.io + i*32)
        name = cache.string(offset)
        if any(s in name for s in ('MobileWiFi.framework/', 'EAP8021X.framework/')):
            image = cache.image(address, name)
            images[name] = dict(address=image['address'], exports=image['exports'], dependencies=image['dependencies'])
    daemon = REF / 'wifid'
    if not daemon.exists():
        run(os.environ.get('NEXUS7_HFSPLUS', '/home/xxiao/Projects/Project_5C_6/build/xpwn/hfs/hfsplus'),
            ROOT / 'build/rootfs/pristine.hfs', 'extract', '/usr/sbin/wifid', daemon,
            stdout=subprocess.DEVNULL)
    if sha(daemon.read_bytes()) != WIFID_SHA:
        raise ValueError('Original 10B329 ARMv7 wifid identity mismatch')
    configd = REF/'configd'
    if not configd.exists():
        run(os.environ.get('NEXUS7_HFSPLUS', '/home/xxiao/Projects/Project_5C_6/build/xpwn/hfs/hfsplus'),
            ROOT/'build/rootfs/pristine.hfs', 'extract', '/usr/libexec/configd', configd,
            stdout=subprocess.DEVNULL)
    if sha(configd.read_bytes()) != CONFIGD_SHA:
        raise ValueError('Original 10B329 ARMv7 configd identity mismatch')
    executable = usb.MachO(daemon.read_bytes())
    symbols = executable.symbols()
    trie_reader = Cache.__new__(Cache)
    trie_reader.data = daemon.read_bytes()
    for cmd, offset, size in executable.commands:
        if cmd in (0x22, 0x80000022):
            start, length = struct.unpack_from('<2I', trie_reader.data, offset + 40)
            symbols.update(trie_reader.export_trie(start, length, executable.segment('__TEXT')['address']))
    required = ('_Apple80211Open','_Apple80211Get','_Apple80211Set',
                '_Apple80211BindToInterface','_Apple80211EventMonitoringInit')
    if any(name not in symbols for name in required):
        raise ValueError('Missing original Apple80211 implementation')
    report = dict(product='iPad2,5', build='10B329', version='6.1.3',
                  kernel_sha256=usb.KERNEL_SHA, cache_sha256=CACHE_SHA, wifid_sha256=WIFID_SHA,
                  configd_sha256=CONFIGD_SHA,
                  interface_naming=dict(service='IONetworkStack', command_key='IONetworkStackUserCommand',
                      interface_keys=['IORegistryEntryID','IOInterfaceUnit'], transport='IOConnectSetCFProperties'),
                  bundles=selected, user_frameworks=images,
                  client_entrypoints={name:(value if isinstance(value, str) else hex(value)) for name,value in symbols.items() if 'Apple80211' in name or name=='_IEEE80211iPasswordHash'},
                  ioctl_get='0xc02069c9', ioctl_set='0x802069c8', request_bytes=32,
                  event_filter=dict(vendor=1, event_class=6, subclass=1),
                  hardware=dict(chip='BCM4330', host='SDMMC3', address='0x78000400', voltage_mv=1800),
                  device_debugging_performed=False)
    (OUT / 'analysis.json').write_text(json.dumps(report, indent=2) + '\n')
    print('PASS: original 10B329 WiFi frameworks, Apple80211 ARMv7 client and SDIO matching evidence')


def check():
    OUT.mkdir(parents=True, exist_ok=True)
    result = OUT / 'checks.json'
    result.unlink(missing_ok=True)
    (OUT / 'native-client.json').unlink(missing_ok=True)
    files = [OUT/'payload/firmware.bin', OUT/'payload/nvram.bin']
    if not (GENERIC/'BrcmWLAN/BrcmFirmwarePayload.cpp').exists() or not all(p.exists() for p in files):
        raise ValueError('Prepare the payload first: tools/run-nexus7.sh wifi-payload')
    analyze()
    run(sys.executable, ROOT/'tools/tests/test-device-tree.py')
    binary = OUT / 'protocol-tests'
    run('clang++', '-std=c++98', '-g', '-Wall', '-Wextra', '-Werror',
        '-fsanitize=address,undefined', ROOT / 'tools/tests/wifi-protocol.cpp', '-o', binary)
    run(binary)
    vm_source = (ROOT/'xnu/osfmk/vm/vm_map.c').read_text()
    begin = vm_source.index('static kern_return_t\nvm_map_copyout_kernel_buffer(')
    end = vm_source.index('\n/*', begin)
    (OUT/'vm-copyout-function.c').write_text(vm_source[begin:end])
    vm_test = OUT/'vm-copyout-tests'
    run('clang', '-std=c99', '-g', '-Wall', '-Wextra', '-Werror',
        '-fsanitize=address,undefined', '-I'+str(OUT),
        ROOT/'tools/tests/wifi-vm-copyout.c', '-o', vm_test)
    run(vm_test)
    headers = OUT / 'tests/headers/IOKit'
    headers.mkdir(parents=True, exist_ok=True)
    for name in ('IOService.h', 'IOLib.h'):
        (headers / name).write_text('')
    bus = OUT / 'bus-tests'
    run('clang++', '-std=c++98', '-g', '-Wall', '-Wextra', '-Werror',
        '-fsanitize=address,undefined', '-include', ROOT/'tools/tests/wifi-iokit-stubs.h',
        '-I'+str(headers.parent), ROOT/'tools/tests/wifi-bus.cpp', '-o', bus)
    capture = json.loads((ROOT/'tools/tests/fixtures/wifi-grouper-erom.json').read_text())
    words = [int(capture['chip_id'],16), int(capture['erom_address'],16)]
    words += [int(word,16) for word in capture['words']]
    erom = OUT/'tests/grouper-erom.bin'
    erom.write_bytes(struct.pack('<'+'I'*len(words), *words))
    run(bus, *files, erom)
    if (GENERIC/'BrcmWLAN/BrcmFirmwarePayload.cpp').exists():
        empty = ('IOKit/network/IOEthernetInterface.h', 'IOKit/network/IOGatedOutputQueue.h',
                 'IOKit/network/IONetworkMedium.h', 'IOKit/IOTimerEventSource.h',
                 'IOKit/IOCommandGate.h', 'sys/systm.h', 'sys/kern_event.h', 'sys/kpi_mbuf.h', 'kern/clock.h')
        for name in empty:
            path = headers.parent/name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('')
        common = ('clang++', '-std=c++98', '-g', '-Wall', '-Wextra', '-Werror',
                  '-include', ROOT/'tools/tests/wifi-controller-stubs.h', '-I'+str(headers.parent),
                  '-DBRCM_WLAN_FIRMWARE=1', ROOT/'tools/tests/wifi-controller.cpp',
                  GENERIC/'BrcmWLAN/BrcmFirmwarePayload.cpp')
        controller = OUT/'controller-tests'
        run(*common, '-DWIFI_CONTROLLER_MAIN=1', '-fsanitize=address,undefined', '-o', controller)
        run(controller)
        run(*common, '-shared', '-fPIC', '-o', OUT/'controller-bridge.so')
        run(sys.executable, ROOT/'tools/tests/wifi-native.py')
    (OUT / 'checks.json').write_text(json.dumps(dict(protocol=True, production_vm_copy=True, production_bus=True,
        production_controller=True, original_arm_client=True,
        device_debugging_performed=False), indent=2)+'\n')


def build():
    if not (GENERIC / 'BrcmWLAN/BrcmFirmwarePayload.cpp').exists():
        fetch()
        payload(REF / 'fw_bcm4330_bg.bin', REF / 'nvram.txt')
    check()
    env = dict(os.environ, NEXUS7_OBJROOT=str(OUT / 'obj'), NEXUS7_BUILD_ROOT=str(OUT / 'kernel'))
    with (OUT / 'build-console.log').open('w') as log:
        run(ROOT / 'tools/build-nexus7.sh', env=env, stdout=log, stderr=subprocess.STDOUT)
    run(sys.executable, ROOT/'tools/build-device-tree.py', '--out', OUT/'kernel/output/wlan.adt')
    print('Offline WiFi kernel:', OUT / 'kernel/output/mach_kernel')


def device_build():
    """Freeze current sources and package the full four-CPU iOS6 profile."""
    directory = Path(os.environ.get('NEXUS7_WIFI_CURRENT_OUT', ROOT/'build/wifi-current')).resolve()
    if not directory.is_relative_to(ROOT/'build') or directory == ROOT/'build':
        raise ValueError('WiFi candidate must have its own directory under build/')
    baseline = Path(os.environ.get('NEXUS7_WIFI_BASELINE', ROOT/'build/audio-current/bundle')).resolve()
    if directory==baseline or directory in baseline.parents or baseline in directory.parents:
        raise ValueError('WiFi candidate output must not overlap its baseline package')
    manifest = json.loads((baseline/'manifest.json').read_text())
    for name, item in manifest['files'].items():
        if sha((baseline/name).read_bytes()) != item['sha256']:
            raise ValueError('Baseline boot input changed: '+name)
    if 'cpus=4' not in manifest['bootargs'].split() or 'n7g=1' not in manifest['bootargs'].split():
        raise ValueError('Expected the current four-CPU graphics profile')
    def sources(base):
        return {str(p.relative_to(base)):sha(p.read_bytes())
                for name in ('xnu','tools','boot') for p in sorted((base/name).rglob('*'))
                if p.is_file() and '__pycache__' not in p.parts and p.suffix != '.i64'}
    directory.mkdir(parents=True, exist_ok=True)
    before = sources(ROOT)
    snapshot = directory/'source'
    for relative in set(sources(snapshot))-set(before):
        (snapshot/relative).unlink()
    for name in ('xnu','tools','boot'):
        shutil.copytree(ROOT/name, snapshot/name, dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns('__pycache__','*.i64'))
    if sources(snapshot) != before:
        raise RuntimeError('Source changed during snapshot')
    conf = snapshot/'xnu/iokit/conf/MASTER.arm.tegra30_nexus7'
    text = conf.read_text()
    if 'options TEGRA30_USERLAND' not in text.splitlines():
        conf.write_text(text.rstrip()+'\noptions TEGRA30_USERLAND\n')
    pinned = sources(snapshot)
    receipt = dict(state='building', source_sha256=pinned, root_source_sha256=before,
                   baseline_manifest=manifest, device_accessed=False, hardware_boot_tested=False)
    (directory/'candidate.json').write_text(json.dumps(receipt,indent=2)+'\n')
    env = dict(os.environ, NEXUS7_BUILD_ROOT=str(directory/'kernel'),
               NEXUS7_OBJROOT=str(directory/'objects'), NEXUS7_UART_PHYS='0x70006000',
               NEXUS7_ABI_DEFAULT='13', NEXUS7_MIG=str(ROOT/'build/host-mig'))
    with (directory/'build-console.log').open('w') as log:
        run(snapshot/'tools/build-nexus7.sh',env=env,stdout=log,stderr=subprocess.STDOUT)
    if sources(snapshot) != pinned or sources(ROOT) != before:
        raise RuntimeError('Source changed during build')
    sys.path.insert(0,str(snapshot/'tools/gpu'))
    from firmware_board import native_board_profile
    board = directory/'native-firmware.dts'
    board.write_text(native_board_profile((snapshot/'boot/device-tree/nexus7.dts').read_text()))
    dtc = os.environ.get('NEXUS7_APPLE_DTC') or subprocess.check_output(
        ['bash',str(ROOT/'tools/build-apple-dtc.sh')],text=True).strip()
    shim = directory/'shim'
    run(snapshot/'tools/build-xnu-shim.sh',env=dict(os.environ,SHIM_PLATFORM='nexus7',
        SHIM_UART_PHYS='0x70006000',SHIM_OUT=str(shim),SHIM_BOARD=str(board),
        NEXUS7_APPLE_DTC=str(Path(dtc).resolve())))
    run(sys.executable,snapshot/'tools/package-xnu-boot.py',
        '--kernel',directory/'kernel/output/mach_kernel','--shim',shim/'xnu-shim.bin',
        '--device-tree',shim/'xnu-device-tree.adt','--kernel-uart','UARTA',
        '--memory-mib',manifest['memory_mib'],'--bootargs',manifest['bootargs'],
        '--out',directory/'bundle')
    receipt.update(state='compiled',compiled=True,
        verification=json.loads((directory/'kernel/verification.json').read_text()),
        bundle_manifest=json.loads((directory/'bundle/manifest.json').read_text()))
    (directory/'candidate.json').write_text(json.dumps(receipt,indent=2)+'\n')
    print('Full four-CPU WiFi candidate:', directory/'bundle')


def probe():
    """Build a native MobileWiFi scan client, without accessing a device."""
    import usb
    (OUT/'nexus7-wifi-probe').unlink(missing_ok=True)
    directory = OUT/'probe-link-only'
    directory.mkdir(parents=True,exist_ok=True)
    pack = lambda *v: struct.pack('<'+'I'*len(v),*v)
    name16 = lambda v: v.encode().ljust(16,b'\0')
    names = ('_dlopen','_dlsym','_printf','_usleep','_memset','dyld_stub_binder')
    strings, symbols = b'\0', b''
    for i, name in enumerate(names):
        symbols += struct.pack('<IBBHI',len(strings),15,1,0,0x1000+i*4)
        strings += name.encode()+b'\0'
    text = pack(1,124)+name16('__TEXT')+pack(0,0x2000,0,0x2000,7,5,1,0)
    text += name16('__text')+name16('__TEXT')+pack(0x1000,len(names)*4,0x1000,2,0,0,0x80000400,0,0)
    ident = b'/usr/lib/libSystem.B.dylib\0'
    length = usb.align(24+len(ident),4)
    commands = text+pack(1,56)+name16('__LINKEDIT')+pack(0x2000,0x1000,0x2000,0x1000,7,1,0,0)
    commands += pack(13,length,24,0,0,0)+ident.ljust(length-24,b'\0')
    commands += pack(2,24,0x2000,len(names),0x2000+len(symbols),len(strings))
    commands += pack(11,80,0,0,0,len(names),len(names),0,*([0]*12))
    image = (pack(0xfeedface,12,9,6,5,len(commands),0x80)+commands).ljust(0x1000,b'\0')
    image += (bytes.fromhex('1eff2fe1')*len(names)).ljust(0x1000,b'\0')+symbols+strings
    (directory/'libSystem.dylib').write_bytes(image)
    run(os.environ.get('NEXUS7_CLANG','clang'),'-target','armv7-apple-ios6.0','-marm','-Os',
        '-ffreestanding','-fno-builtin','-fno-stack-protector','-Wall','-Wextra','-Werror',
        '-c',ROOT/'tools/payload/nexus7-wifi-probe.c','-o',directory/'probe.o')
    tools = Path(os.environ.get('NEXUS7_CCTOOLS','/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))
    executable = OUT/'nexus7-wifi-probe'
    run(tools/'arm-apple-darwin11-ld','-arch','armv7','-iphoneos_version_min','6.0',
        '-e','_main','-o',executable,directory/'probe.o','-L'+str(directory),'-lSystem')
    sys.path.insert(0,str(ROOT/'tools/gpu'))
    from ui_layout import signed
    entitlements={'com.apple.wifi.manager-access':True}
    data, signature = signed(executable.read_bytes(),'org.nexus7.wifi-probe',entitlements=entitlements)
    executable.write_bytes(data)
    macho = usb.MachO(executable.read_bytes())
    if macho.kind != 2 or not any(cmd==0x25 and struct.unpack_from('<I',macho.data,pos+8)[0]==0x60000
                                  for cmd,pos,size in macho.commands):
        raise ValueError('Probe is not an iOS6 executable')
    import plistlib
    sigoff = next(struct.unpack_from('<I',macho.data,pos+8)[0]
                  for cmd,pos,size in macho.commands if cmd==0x1d)
    slots={}
    for i in range(struct.unpack_from('>I',macho.data,sigoff+8)[0]):
        slot, offset=struct.unpack_from('>II',macho.data,sigoff+12+8*i)
        length=struct.unpack_from('>I',macho.data,sigoff+offset+4)[0]
        slots[slot]=bytes(macho.data[sigoff+offset:sigoff+offset+length])
    if (struct.unpack_from('>I',slots[5])[0]!=0xfade7171 or
            plistlib.loads(slots[5][8:])!=entitlements):
        raise ValueError('WiFi probe entitlement mismatch')
    hash_offset=struct.unpack_from('>I',slots[0],16)[0]
    if slots[0][hash_offset-100:hash_offset-80]!=hashlib.sha1(slots[5]).digest():
        raise ValueError('WiFi probe entitlement hash mismatch')
    signature['entitlements_verified']=True
    (OUT/'probe.json').write_text(json.dumps(dict(architecture='ARMv7',minimum_ios='6.0',
        sha256=sha(executable.read_bytes()),framework='original MobileWiFi.framework',
        default_action='enumerate interfaces',scan_argument='--scan',
        entitlements=entitlements,signature=signature,
        installed=False,executed=False,link_stub_deployed=False),indent=2)+'\n')
    print('Native MobileWiFi probe:',executable)


def download(url, path, expected):
    if not path.exists():
        data = urllib.request.urlopen(url, timeout=30).read()
        if sha(data) != expected:
            raise ValueError('Downloaded reference SHA-256 mismatch: ' + url)
        path.write_bytes(data)
    data = path.read_bytes()
    if sha(data) != expected:
        raise ValueError('Reference changed: ' + str(path))
    return data


def fetch():
    import base64
    REF.mkdir(parents=True, exist_ok=True)
    board_url = 'https://archive.ubuntu.com/ubuntu/pool/multiverse/l/linux-firmware-nexus7/linux-firmware-nexus7_0.2.tar.gz'
    archive = REF / 'linux-firmware-nexus7_0.2.tar.gz'
    download(board_url, archive, BOARD_ARCHIVE_SHA)
    with tarfile.open(archive) as package:
        member = package.extractfile('linux-firmware-nexus7-0.2/firmware/nvram.txt')
        nvram = member.read()
        if sha(nvram) != BOARD_NVRAM_SHA:
            raise ValueError('Board calibration identity mismatch')
        (REF / 'nvram.txt').write_bytes(nvram)
        (REF / 'board-license.txt').write_bytes(package.extractfile('linux-firmware-nexus7-0.2/debian/copyright').read())
    base = 'https://android.googlesource.com/platform/hardware/broadcom/wlan/+/android-4.2.2_r1/bcmdhd/firmware/'
    firmware_path = REF / 'fw_bcm4330_bg.bin'
    if not firmware_path.exists():
        data = base64.b64decode(urllib.request.urlopen(base+'bcm4330/fw_bcm4330_bg.bin?format=TEXT', timeout=30).read())
        if sha(data) != FIRMWARE_SHA:
            raise ValueError('BCM4330 firmware identity mismatch')
        firmware_path.write_bytes(data)
    if sha(firmware_path.read_bytes()) != FIRMWARE_SHA:
        raise ValueError('BCM4330 firmware changed')
    license_path = REF / 'LICENSE.TXT'
    if not license_path.exists():
        license_path.write_bytes(base64.b64decode(urllib.request.urlopen(base+'LICENSE.TXT?format=TEXT', timeout=30).read()))
    (OUT / 'sources.json').write_text(json.dumps(dict(
        firmware=dict(url=base+'bcm4330/fw_bcm4330_bg.bin', sha256=FIRMWARE_SHA, license=str(license_path)),
        nvram=dict(url=board_url, archive_sha256=BOARD_ARCHIVE_SHA, sha256=BOARD_NVRAM_SHA,
                   license=str(REF/'board-license.txt')), device_debugging_performed=False), indent=2)+'\n')
    print('PASS: pinned public BCM4330 firmware and original NH665/Grouper NVRAM reference')


def payload(firmware, nvram):
    OUT.mkdir(parents=True, exist_ok=True)
    fw, text = firmware.read_bytes(), nvram.read_bytes()
    if not 1 <= len(fw) <= 1024*1024:
        raise ValueError('Invalid firmware size')
    encode = OUT / 'nvram-encode'
    run('clang++', '-std=c++98', '-Wall', '-Wextra', '-Werror',
        ROOT / 'tools/payload/wifi-encode.cpp', '-o', encode)
    variables = subprocess.check_output([str(encode), str(nvram)])
    directory = OUT / 'payload'
    directory.mkdir(exist_ok=True)
    (directory / 'firmware.bin').write_bytes(fw)
    (directory / 'nvram.bin').write_bytes(variables)
    def array(name, data):
        lines = [','.join('0x%02x' % b for b in data[i:i+24]) for i in range(0,len(data),24)]
        return 'static const uint8_t %s[]={\n'%name + ',\n'.join(lines) + '\n};\n'
    source = '// Generated by the unified run script; binary provenance is in build/wifi/payload.\n#include "BrcmFirmware.h"\nnamespace BrcmWLAN {\n'
    source += array('firmwareBytes', fw) + array('nvramBytes', variables)
    source += 'const Firmware firmware={firmwareBytes,nvramBytes,sizeof(firmwareBytes),sizeof(nvramBytes)};\n}\n'
    generated = GENERIC / 'BrcmWLAN/BrcmFirmwarePayload.cpp'
    generated.write_text(source)
    configuration = ROOT / 'xnu/iokit/conf/MASTER.arm.tegra30_nexus7'
    conf = configuration.read_text()
    if 'options BRCM_WLAN_FIRMWARE' not in conf:
        configuration.write_text(conf+'options BRCM_WLAN_FIRMWARE\n')
    (directory / 'manifest.json').write_text(json.dumps(dict(firmware_path=str(firmware.resolve()),
        nvram_path=str(nvram.resolve()), firmware_sha256=sha(fw), nvram_text_sha256=sha(text),
        nvram_wire_sha256=sha(variables), generated_sha256=sha(source.encode()),
        calibration_parameters_modified=False, device_debugging_performed=False), indent=2)+'\n')
    print('Firmware payload prepared:', directory)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('action', choices=('wifi-analyze', 'wifi-fetch', 'wifi-payload', 'wifi-check', 'wifi-build', 'wifi-device-build', 'wifi-probe-build'))
    p.add_argument('--firmware', type=Path)
    p.add_argument('--nvram', type=Path)
    args = p.parse_args()
    if args.action == 'wifi-payload':
        if not args.firmware and not args.nvram:
            fetch()
        payload(args.firmware or REF/'fw_bcm4330_bg.bin', args.nvram or REF/'nvram.txt')
    else:
        {'wifi-analyze':analyze, 'wifi-fetch':fetch, 'wifi-check':check, 'wifi-build':build,
         'wifi-device-build':device_build, 'wifi-probe-build':probe}[args.action]()


if __name__ == '__main__':
    main()
