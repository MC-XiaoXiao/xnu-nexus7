#!/usr/bin/env python3
"""LCD analysis/build/device workload, dispatched by run-nexus7.sh lcd-* actions."""
from pathlib import Path
from zipfile import ZipFile
import hashlib
import importlib
import re
import time
import shutil
import datetime
import json
import os
import struct
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/lcd-offline'
REF = OUT / 'reference'
KERNEL_SHA = '4d9ee55163f133f53689184d58ec8d9023e61a63a025e60b65e25f552356a828'
CLCD_SHA = 'cc4a9b16961430b32641ba629b19b8c7528dfaf3c36ad39d7d7d9060d55c82c0'


def run(*args, **kwargs):
    return subprocess.run([str(a) for a in args], check=True, **kwargs)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def sections(data):
    if struct.unpack_from('<I', data)[0] != 0xfeedface:
        raise ValueError('Expected ARM32 Mach-O')
    pos = 28
    result = []
    for _ in range(struct.unpack_from('<I', data, 16)[0]):
        cmd, size = struct.unpack_from('<II', data, pos)
        if size < 8 or pos + size > len(data):
            raise ValueError('Invalid Mach-O load command')
        if cmd == 1:
            name, va, vsize, offset, length = struct.unpack_from('<16s4I', data, pos + 8)
            result.append((name.rstrip(b'\0').decode(), va, vsize, offset, length))
        pos += size
    return result


def analyze():
    from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB
    REF.mkdir(parents=True, exist_ok=True)
    kernel = REF / 'kernel.macho'
    if not kernel.exists():
        ipsw = Path(os.environ.get('NEXUS7_LCD_IPSW', ROOT.parent / 'firmwares/iPad2,5_6.1.3_10B329_Restore.ipsw'))
        with ZipFile(ipsw) as archive:
            packed = archive.read('kernelcache.release.p105')
        if digest(packed) != '2c272aa108e8ac28a935220ba56ec983cd78e26e7b2f75e575c3892654c8796e':
            raise ValueError('Requires original iPad2,5 10B329 kernelcache')
        source = REF / 'kernelcache.release.p105'
        source.write_bytes(packed)
        xpwn = os.environ.get('NEXUS7_XPWNTOOL', '/home/xxiao/Projects/Project_5C_6/build/xpwn/ipsw-patch/xpwntool')
        run(xpwn, source, kernel, '-iv', 'b560ea51f73a12079fc59f7234d3a190',
            '-k', '9f30a312c0568f439a140b19ca3201b33bf2d14fe64b7fc17b67d82f3b7add1d')
    data = kernel.read_bytes()
    if digest(data) != KERNEL_SHA:
        raise ValueError('iOS6 kernel SHA256 mismatch')
    segments = sections(data)

    def read(va, size):
        for _, base, _, off, length in segments:
            if base <= va and va + size <= base + length:
                return data[off + va - base:off + va - base + size]
        raise ValueError('Address outside kernel: %#x' % va)

    segment = next(s for s in segments if s[0] == '__PRELINK_INFO')
    xml = ET.fromstring(data[segment[3]:segment[3] + segment[4]].rstrip(b'\0'))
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

    bundles = value(xml)['_PrelinkInfoDictionary']
    drivers = {}
    for bundle in bundles:
        ident = bundle.get('CFBundleIdentifier', '')
        if ident in ('com.apple.driver.AppleH4PCLCD', 'com.apple.driver.AppleH4PDisplayPipe'):
            base, length = bundle['_PrelinkExecutableLoadAddr'], bundle['_PrelinkExecutableSize']
            content = read(base, length)
            (REF / (ident + '.macho')).write_bytes(content)
            drivers[ident] = {'load_address': hex(base), 'bytes': length,
                             'sha256': digest(content), 'personalities': bundle.get('IOKitPersonalities')}
    if drivers['com.apple.driver.AppleH4PCLCD']['sha256'] != CLCD_SHA:
        raise ValueError('Unexpected AppleH4PCLCD image')
    # Recovered from the original class initializer, assertion strings and
    # data xrefs, then checked in IDA. These are reference ranges, not symbols.
    functions = {
        'AppleCLCD_metaclass_init': (0x808e7a94, 0x34),
        'AppleDisplayPipe_metaclass_init': (0x808d956c, 0x34),
        'AppleCLCD_start_hardware': (0x808e47c0, 0x5a2),
        'AppleCLCD_stop_hardware': (0x808e5104, 0xe0),
        'AppleCLCD_createInterruptEventSource': (0x808e4e0c, 0x86),
        'AppleCLCD_interrupt_filter': (0x808e5268, 0x324),
        'AppleCLCD_do_power_state_change': (0x808e5f44, 0x39e),
        'AppleCLCD_display_enable_helper': (0x808e4ea8, 0x56),
        'AppleCLCD_disable_backlight': (0x808e7320, 0x56),
    }
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    for name, (address, size) in functions.items():
        text = '\n'.join('%08x: %-12s %-8s %s' % (i.address, i.bytes.hex(), i.mnemonic, i.op_str)
                         for i in md.disasm(read(address, size), address))
        (REF / (name + '.dis')).write_text(text + '\n')
    # The superclass metaclass and vtable pointers reside in the display-pipe image.
    parent, parent_vtable = [struct.unpack('<I', read(a, 4))[0] for a in (0x808ea0d0, 0x808ea0e4)]
    assert (parent, parent_vtable) == (0x808df5f0, 0x808deda0)
    report = {'kernel_sha256': KERNEL_SHA, 'firmware': 'iPad2,5 iOS6.1.3 10B329',
              'drivers': drivers, 'functions': {n: {'address': hex(a), 'bytes': s} for n, (a, s) in functions.items()},
              'superclass_metaclass': hex(parent), 'superclass_vtable': hex(parent_vtable),
              'key_source': 'https://theapplewiki.com/wiki/Keys:BrightonMaps_10B329_(iPad2,5)',
              'hardware_run': False}
    (REF / 'analysis.json').write_text(json.dumps(report, indent=2) + '\n')
    print('PASS: original iOS6 AppleCLCD kernel reference and disassembly', flush=True)


def check():
    analyze()
    run(sys.executable, ROOT / 'tools/tests/test-lcd.py')
    run(sys.executable, ROOT / 'tools/tests/test-tegra30-irq.py')
    run(sys.executable, ROOT / 'tools/tests/test-device-tree.py')


def build():
    check()
    env = dict(os.environ)
    obj = Path(env.get('NEXUS7_LCD_OBJROOT', ROOT / 'build/obj-nexus7-lcd'))
    env.update(NEXUS7_OBJROOT=str(obj), NEXUS7_BUILD_ROOT=str(OUT))
    with (OUT / 'build-console.log').open('w') as log:
        run(ROOT / 'tools/build-nexus7.sh', env=env, stdout=log, stderr=subprocess.STDOUT)
    kernel = obj / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7/mach_kernel'
    syskernel = kernel.with_name('mach_kernel.sys')
    nm = Path(env.get('NEXUS7_CCTOOLS', '/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin')) / 'arm-apple-darwin11-nm'
    names = subprocess.check_output([str(nm), str(syskernel)], text=True)
    for name in ('IOLCDController', 'Tegra30LCD', 'Tegra30InterruptController', '_tegra30_configure_io_irq'):
        if name not in names:
            raise ValueError('Missing linked LCD/interrupt implementation: ' + name)
    imports = {}
    for name in ('IOLCDController', 'LCDPowerSequence', 'LCDDiagnostics', 'Tegra30LCD', 'Tegra30InterruptController'):
        objfile = obj / ('DEVELOPMENT_ARM_TEGRA30_NEXUS7/iokit/DEVELOPMENT/' + name + '.cpo')
        undefined = subprocess.check_output([str(nm), '-u', str(objfile)], text=True)
        if any(n in undefined for n in ('TegraDisplay', 'Tegra30Surface', 'IOSurface', 'IOMobileFramebuffer', 'GR3D')):
            raise ValueError('LCD acquired a surface/framebuffer/GPU dependency: ' + name)
        imports[name] = undefined.splitlines()
    (OUT / 'lcd-imports.json').write_text(json.dumps(imports, indent=2) + '\n')
    run(sys.executable, ROOT / 'tools/tests/test-tegra30-irq-linked.py', '--kernel', syskernel)
    shim = OUT / 'shim'
    env.update(SHIM_PLATFORM='nexus7', SHIM_UART_PHYS=env['NEXUS7_UART_PHYS'], SHIM_OUT=str(shim))
    run(ROOT / 'tools/build-xnu-shim.sh', env=env)
    run(sys.executable, ROOT / 'tools/package-xnu-boot.py', '--kernel', kernel,
        '--shim', shim / 'xnu-shim.bin', '--kernel-uart', 'UARTA', '--bootargs',
        'debug=0x8 keepsyms=1 serial=1 rd=disk0s2 init=/usr/libexec/nexus7-init nexus7_lcd=1 nexus7_display=0 n7g=0',
        '--out', OUT / 'bundle')
    run(sys.executable, ROOT / 'tools/package-xnu-boot.py', '--kernel', kernel,
        '--shim', shim / 'xnu-shim.bin', '--kernel-uart', 'UARTA', '--memory-mib', '512',
        '--bootargs', '-v debug=0x8 keepsyms=1 serial=6 rd=disk0s2 init=/usr/libexec/nexus7-init nexus7_user_darwin=13 nexus7_lcd=1 nexus7_lcd_cold=1 nexus7_lcd_test=1 nexus7_display=0 n7g=0',
        '--out', OUT / 'test-bundle')
    (OUT / 'results.json').write_text(json.dumps({'passed': True, 'hardware_run': False,
        'kernel': str(kernel), 'kernel_sha256': digest(kernel.read_bytes()),
        'bundle': str(OUT / 'bundle'), 'checks': ['ios6-kernel-reference', 'lcd-lifecycle', 'lcd-cold-power-rollback', 'lcd-diagnostic-workload',
        'tegra-dc-mode', 'irq-dispatch', 'linked-arm-irq', 'lcd-import-isolation',
        'device-tree', 'asan-ubsan', 'full-kernel-link']}, indent=2) + '\n')
    print('Offline LCD bundle:', OUT / 'bundle', flush=True)



def inspect():
    u=importlib.import_module('uboot-xnu')
    OUT.mkdir(parents=True,exist_ok=True)
    with (OUT/'inspect.log').open('wb') as log:
        c=u.Console(os.environ.get('NEXUS7_PORT','/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A5069RR4-if00-port0'),log)
        try:
            c.connect(True)
            for command in ('bdinfo','md.l 60006000 20','md.l 600060d0 4',
                            'md.l 60006110 12','md.l 542000c8 13','md.l 54201018 5',
                            'md.l 542010b8 5','md.l 54201c00 12','md.l 54202000 9',
                            'md.l 7000a000 1'):
                print(c.command(command).decode(errors='replace'),flush=True)
        finally:c.close()

def failure_reason(serial):
    serial=serial.replace('\r','')
    match=re.search(r'\[lcd-test\] FAIL[^\n]*|\[lcd\] hardware preparation failed|'
                    r'\[lcd\] (?:transition|power request) [^\n]*failed[^\n]*|'
                    r'panic\(cpu[^\n]*|Fatal exception:[^\n]*|Debugger called:[^\n]*',serial)
    return match.group(0) if match else None


def assess(serial):
    serial=serial.replace('\r','')
    events=re.findall(r'(?m)^\[lcd-test\] (BEGIN|ON|BACKLIGHT|PANEL_OFF|OFF|SCANOUT_RESTORED|RESUME|PASS)(?: seq=(\d+))?(?: cold=([01]))?$',serial)
    stages=[e[0] for e in events]
    sequence={n:int(v) for n,v,_ in events if v}
    return {'stage_order':stages==['BEGIN','ON','BACKLIGHT','PANEL_OFF','OFF','SCANOUT_RESTORED','RESUME','PASS'],
            'cold_path':any(n=='RESUME' and cold=='1' for n,_,cold in events),
            'hardware_irq':sequence.get('ON',0)>0,
            'panel_off_keeps_scanning':sequence.get('PANEL_OFF',0)>sequence.get('ON',0),
            'off_stops_events':sequence.get('OFF',-1)==sequence.get('PANEL_OFF',-2),
            'resume_restores_scanout':sequence.get('RESUME',0)>sequence.get('OFF',0),
            'no_failure':failure_reason(serial) is None}


def test():
    build()
    u=importlib.import_module('uboot-xnu')
    port=os.environ.get('NEXUS7_PORT','/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A5069RR4-if00-port0')
    directory=OUT/'device';directory.mkdir(parents=True,exist_ok=True)
    if (directory/'results.json').exists():
        archive=OUT/'device-attempts'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')
        archive.mkdir(parents=True)
        for name in ('serial.log','results.json'):
            if (directory/name).exists():shutil.copy2(directory/name,archive/name)
    bundle=OUT/'test-bundle';manifest=json.loads((bundle/'manifest.json').read_text())
    serial=b'';started=False;error=None
    try:
        with (directory/'serial.log').open('wb') as log:
            c=u.Console(port,log)
            try:
                c.connect(True)
                for name,record in manifest['files'].items():
                    data=(bundle/name).read_bytes()
                    if digest(data)!=record['sha256'] or len(data)!=record['size']:
                        raise ValueError('Bundle hash mismatch: '+name)
                u.ensure_upload(c,bundle/'xnu-shim.bin',0x88000000)
                size=u.ensure_upload(c,bundle/'xnu-kernel',0x92000000,os.environ.get('NEXUS7_LCD_TRANSPORT','fastboot'),force=True)
                dt_size=u.ensure_upload(c,bundle/'xnu-device-tree.adt',0x91000000)
                fb=u.framebuffer_arguments(c,manifest)
                u.set_boot_arguments(c,manifest['bootargs'])
                u.watchdog_start(c,30)
                c.line(f'go 88000000 92000000 {size:x} 20000000 "${{xnu_args}}" 91000000 {dt_size:x}{fb}')
                started=True;end=time.monotonic()+90
                while time.monotonic()<end:
                    data=c.read(.5);serial+=data
                    if data:print(data.decode(errors='replace'),end='',flush=True)
                    normalized=serial.replace(b'\r',b'')
                    failure=failure_reason(normalized.decode(errors='replace'))
                    if failure:raise RuntimeError('LCD device failure: '+failure)
                    if re.search(rb'(?m)^\[lcd-test\] PASS\n',normalized):break
                    if b'U-Boot ' in serial:break
                else:raise TimeoutError('LCD workload did not finish in 90 seconds')
            finally:c.close()
    except Exception as e:error=str(e)
    checks=assess(serial.decode(errors='replace'))
    result={'passed':not error and all(checks.values()),'hardware_run':started,'checks':checks,
            'error':error,'visual_confirmation':'pending-user',
            'serial_sha256':digest((directory/'serial.log').read_bytes()) if (directory/'serial.log').exists() else None,
            'kernel_sha256':manifest['files']['xnu-kernel']['sha256'],
            'bootargs':manifest['bootargs'],'transport':'RAM fastboot stage/continue; UART',
            'device_left_running_test_kernel':(b'U-Boot ' not in serial) if started else None}
    (directory/'results.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(result,indent=2),flush=True)
    if not result['passed']:raise RuntimeError('LCD hardware workload failed; see '+str(directory/'serial.log'))


if __name__ == '__main__':
    actions = {'lcd-analyze': analyze, 'lcd-check': check, 'lcd-build': build, 'lcd-test': test, 'lcd-inspect': inspect}
    if len(sys.argv) != 2 or sys.argv[1] not in actions:
        raise SystemExit('Use tools/run-nexus7.sh lcd-analyze|lcd-check|lcd-build|lcd-test')
    actions[sys.argv[1]]()
