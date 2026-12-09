"""Offline power analysis/check/build helpers. Entry: run-nexus7.sh power-*.
No device transport or installation is used by any action in this module.
"""
from pathlib import Path
import argparse
import hashlib
import importlib.util
import json
import os
import re
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/power'
TEGRA = ROOT / 'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30'


def run(*arguments, **kwargs):
    return subprocess.run([str(a) for a in arguments], check=True, **kwargs)


def save(name, value):
    (OUT / name).write_text(json.dumps(value, indent=2) + '\n')


def tegra_reference():
    manifest=OUT/'reference/tegra3/manifest.json'
    if not manifest.is_file():return dict(available=False,commit='52c836f6a145e3147df3fad237354906f89dc406')
    source=json.loads(manifest.read_text())
    assert source['commit']=='52c836f6a145e3147df3fad237354906f89dc406'
    verified=[]
    for item in source['files']:
        if 'sha256' not in item:continue
        data=(manifest.parent/item['path']).read_bytes()
        assert hashlib.sha256(data).hexdigest()==item['sha256']
        verified.append(dict(path=item['path'],sha256=item['sha256']))
    table=(manifest.parent/'arch/arm/mach-tegra/tegra3_dvfs.c').read_text()
    volts=[800,825,850,875,900,912,975,1000,1025,1050,1075,1100,1125,1150,1175,1200,1212,1237]
    rows=[]
    for match in re.finditer(r'CPU_DVFS\("cpu_g",\s*\d+,\s*\d+,\s*MHZ,([^\)]+)\)',table):
        rows.append([int(v.strip()) for v in match[1].split(',')])
    assert len(rows)>=20
    opps=[]
    policy=(TEGRA/'Tegra30DVFSPolicy.h').read_text()
    for hz,uv in re.findall(r'\{(\d{9,10}),(\d{6,7})\}',policy):
        hz,uv=int(hz),int(uv);index=max(i for i,v in enumerate(volts) if v*1000<=uv)
        ceiling=(min(row[min(index,len(row)-1)] for row in rows)-50)*1000000
        assert hz<=ceiling,(hz,uv,ceiling)
        opps.append(dict(hz=hz,uv=uv,worst_bin_cold_ceiling_hz=ceiling))
    assert len(opps)==5
    return dict(available=True,commit=source['commit'],files=verified,
        cpu_g_bins=len(rows),cold_margin_mhz=50,operating_points=opps)


def analyze():
    import usb
    path = Path(os.environ.get('NEXUS7_POWER_REFERENCE', ROOT / 'build/ios6-reference/kernel.macho'))
    data = path.read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    if digest != usb.KERNEL_SHA:
        raise ValueError('Expected original iPad2,5 iOS 6.1.3 10B329 kernel')
    kernel = usb.MachO(data)
    bundles = {b['CFBundleIdentifier']: b for b in usb.prelink_info(kernel)}
    selected = {}
    classes = ('AppleARMPE', 'AppleS5L8940XPerformanceController', 'AppleD1946PMU',
               'AppleD1946PMUPowerSource')
    for identifier in ('com.apple.driver.AppleARMPlatform', 'com.apple.driver.AppleS5L8940X',
                       'com.apple.driver.AppleD1946PMU'):
        bundle = bundles[identifier]
        image = kernel.read(bundle['_PrelinkExecutableSourceAddr'], bundle['_PrelinkExecutableSize'])
        observed = {}
        wanted = (
            'AppleARMPerformanceController', 'AppleARMPerformanceControllerFunctionClockGate',
            'AppleARMPerformanceControllerFunctionPowerGate', 'AppleARMPerformanceControllerFunctionAssertReset',
            'AppleARMPerformanceControllerFunctionCPUIdle', 'clock-gates', 'clock-ids',
            '#performance-domains', 'performance-domain-features',
            'device-clocks', 'clock-frequencies', 'function-clock_gate', 'no-clock-gate')
        for match in re.finditer(rb'[ -~]{5,}\x00', image):
            name = match.group()[:-1].decode()
            if name in wanted:
                observed[name] = dict(image_offset=hex(match.start()),
                    prelinked_source_address=hex(bundle['_PrelinkExecutableSourceAddr'] + match.start()))
        selected[identifier] = dict(
            sha256=hashlib.sha256(image).hexdigest(), libraries=bundle['OSBundleLibraries'],
            personalities={name: p for name, p in bundle['IOKitPersonalities'].items()
                           if p.get('IOClass') in classes}, observed_strings=observed)
    arm_strings = selected['com.apple.driver.AppleARMPlatform']['observed_strings']
    assert all('AppleARMPerformanceControllerFunction' + name in arm_strings
               for name in ('ClockGate', 'PowerGate', 'AssertReset', 'CPUIdle'))
    assert 'function-clock_gate' in selected['com.apple.driver.AppleS5L8940X']['observed_strings']
    symbols = kernel.symbols()
    names = ('__ZN9IOService6PMinitEv', '__ZN9IOService6PMstopEv',
             '__ZN9IOService10joinPMtreeEPS_', '__ZN9IOService13addPowerChildEPS_',
             '__ZN9IOService19registerPowerDriverEPS_P14IOPMPowerStatem')
    if not all(name in symbols for name in names):
        raise ValueError('Missing original Apple IOService PM exports')
    # These are observable personalities and exported interfaces, not inferred
    # private C++ object layouts. The Tegra implementation uses source IOKit.
    profile = selected['com.apple.driver.AppleARMPlatform']['personalities']['AppleARMPE']
    assert profile['SystemPowerProfileOverrideDict']['System Sleep Timer'] == 0x7fffffff
    save('analysis.json', dict(
        reference='iPad2,5 iOS 6.1.3 10B329', kernel_sha256=digest,
        current_source_version=(ROOT / 'xnu/config/MasterVersion').read_text().splitlines()[0],
        apple_frameworks=selected, apple_pm_exports={n: hex(symbols[n]) for n in names},
        implementation=dict(
            framework='source IOService/IOPMPowerState/IOPowerConnection/IOPMrootDomain',
            power_tree='IOPMrootDomain -> Tegra30Clock -> Tegra30LCD',
            battery='existing Apple IOPMPowerSource -> Nexus7Battery',
            car='0x60006000 + 0x1000; exclusive DISPLAY1 reset/gate',
            pmc='0x7000e400 + 0x400; runtime diagnostics and optional LP1 backend',
            shared_roots='retain PLLD, PWM and host1x; refuse conflicting PLLD retune',
            system_suspend='LP1 IRAM/DDR self-refresh + RTC alarm wake; default DT disabled',
            dvfs='CPU-G 300/408/600/800/1000 MHz, fixed core/EMC rail',
            pmic_poweroff=['MAX77663 Grouper SFT_RST','TPS65911 sequenced DEV_OFF'],
            pmic_default='grouper-straps; documented input straps select the board model',lp0=False,
            private_function_abi_reconstructed=False, private_apple_binary_linked=False, hardware_run=False),
        tegra_reference=tegra_reference(),
        sources=[
            'https://developer.apple.com/library/archive/documentation/DeviceDrivers/Conceptual/IOKitFundamentals/PowerMgmt/PowerMgmt.html',
            'https://developer.nvidia.com/embedded/tegra-3-reference',
            'https://github.com/torvalds/linux/blob/v6.12/drivers/soc/tegra/pmc.c',
            'https://android.googlesource.com/kernel/tegra/+/android-7.1.1_r0.13/drivers/platform/tegra/pm-irq.c']))
    print('PASS: pinned iOS6 PM personalities and kernel exports:', OUT / 'analysis.json')


def objroot():
    return Path(os.environ.get('NEXUS7_POWER_OBJROOT',
                os.environ.get('NEXUS7_OBJROOT', ROOT / 'build/obj-nexus7-uarta'))).resolve()


def linked_check():
    (OUT/'linked-checks.json').unlink(missing_ok=True)
    python = Path(os.environ.get('NEXUS7_POWER_PYTHON',
        ROOT.parent / 'analysis/iphone5-7.1.2/venv/bin/python')).absolute()
    if not python.is_file():
        raise ValueError('Set NEXUS7_POWER_PYTHON to a Python with Unicorn and Capstone')
    run(python, ROOT / 'tools/tests/power-linked.py', '--kernel',
        objroot() / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7/mach_kernel.sys',
        '--report', OUT / 'linked-checks.json')
    run(python,ROOT/'tools/tests/test-tegra30-reset.py','--kernel',
        objroot()/'DEVELOPMENT_ARM_TEGRA30_NEXUS7/mach_kernel.sys')


def compile_conf_object(directory, component, name):
    toolchain = Path(os.environ.get('NEXUS7_CCTOOLS',
        '/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))
    deps = Path(os.environ.get('NEXUS7_DEPS', '/home/xxiao/Projects/Project_iOS2ARM/build'))
    arguments = dict(SRCROOT=ROOT/'xnu', SOURCE=str(ROOT/'xnu'/component)+'/', OBJROOT=objroot(),
        COMPONENT=component,COMPONENT_IMPORT_LIST=' '.join(c for c in
            ('osfmk','bsd','libkern','iokit','pexpert','libsa','security') if c!=component),
        INCFLAGS_LOCAL='-I. -I'+str(objroot()/'DEVELOPMENT_ARM_TEGRA30_NEXUS7'/component/'DEVELOPMENT'),
        TARGET_CONFIGS='DEVELOPMENT ARM TEGRA30_NEXUS7', ARCH_CONFIG='ARM',
        KERNEL_CONFIG='DEVELOPMENT', MACHINE_CONFIG='TEGRA30_NEXUS7',
        XCRUN=ROOT/'tools/linux/xcrun', SDKROOT='/', SDKROOT_RESOLVED='/', HOST_SDKROOT='/',
        CC=ROOT/'tools/linux/clang-armv7', CXX=ROOT/'tools/linux/clang-armv7',
        MIG=ROOT/'build/host-mig/bin/mig', UNIFDEF=deps/'deps/unifdef/usr/bin/unifdef',
        BUILD_LTO=0, BUILD_WERROR=0)
    for variable, executable in (('STRIP','strip'),('LIPO','lipo'),('LIBTOOL','libtool'),('NM','nm'),('NMEDIT','nmedit')):
        arguments[variable]=toolchain/('arm-apple-darwin11-'+executable)
    stem=Path(name).stem
    for suffix in ('.cpo','.o','.d','.d~'):(directory/(stem+suffix)).unlink(missing_ok=True)
    with (directory/(stem+'-compile.log')).open('w') as log:
        run('make','-C',directory,name,*(k+'='+str(v) for k,v in arguments.items()),
            env=dict(os.environ,PATH=str(ROOT/'tools/linux')+os.pathsep+os.environ['PATH']),
            stdout=log,stderr=subprocess.STDOUT)
    return subprocess.check_output([toolchain/'arm-apple-darwin11-nm','-u',directory/name],text=True)


def deep_config_check():
    parser=objroot()/'SETUP/config/config';target=objroot()/'DEVELOPMENT_ARM_TEGRA30_NEXUS7'
    for component,name in (('pexpert','tegra30_lp1_asm.o'),('osfmk','tegra30_lp1.o')):
        source=(target/component/'DEVELOPMENT/config.DEVELOPMENT_ARM').read_text()
        source=re.sub(r'^options\s+TEGRA30_LP1\s*\n','',source,flags=re.M)
        for enabled in (False,True):
            directory=OUT/'conf-tests'/(component+('-lp1-on' if enabled else '-lp1-off'))
            directory.mkdir(parents=True,exist_ok=True)
            text=source+('\noptions TEGRA30_LP1\n' if enabled else '')
            text=re.sub(r'^objectdir\s+"[^"]+"','objectdir "'+str(directory)+'"',text,flags=re.M)
            path=directory/'config.DEVELOPMENT_ARM';path.write_text(text)
            run(parser,'-c',ROOT/'xnu'/component/'conf',path,stdout=subprocess.DEVNULL)
            assert (name in (directory/'Makefile').read_text())==enabled
            if enabled:compile_conf_object(directory,component,name)
            if component=='pexpert':
                undefined=compile_conf_object(directory,component,'pe_tegra30.o')
                assert ('_tegra30_lp1_enter' in undefined)==enabled
    source=(target/'iokit/DEVELOPMENT/config.DEVELOPMENT_ARM').read_text()
    for missing in ('TEGRA30_PMIC','TEGRA30_I2C5','TEGRA30_GPIO'):
        directory=OUT/'conf-tests'/('without-'+missing.lower());directory.mkdir(parents=True,exist_ok=True)
        text=re.sub(r'^options\s+'+missing+r'\s*\n','',source,flags=re.M)
        text=re.sub(r'^objectdir\s+"[^"]+"','objectdir "'+str(directory)+'"',text,flags=re.M)
        path=directory/'config.DEVELOPMENT_ARM';path.write_text(text)
        run(parser,'-c',ROOT/'xnu/iokit/conf',path,stdout=subprocess.DEVNULL)
        assert 'Tegra30PMIC.cpo' not in (directory/'Makefile').read_text()
        undefined=compile_conf_object(directory,'iokit','Tegra30PowerManagement.cpo')
        assert '__ZN11Tegra30PMIC' not in undefined
    print('PASS: real LP1 on/off ARM objects, pexpert fallback links, and PMIC/I2C/GPIO conf dependencies')


def config_check(compile_lcd=False):
    target = objroot() / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7'
    config = target / 'iokit/DEVELOPMENT/config.DEVELOPMENT_ARM'
    parser = objroot() / 'SETUP/config/config'
    if not config.is_file() or not parser.is_file():
        raise ValueError('Run power-build to generate the kernel conf before power-check')
    source = re.sub(r'^options\s+TEGRA30_POWER\s*\n', '', config.read_text(), flags=re.M)
    for enabled in (False, True):
        directory = OUT / 'conf-tests' / ('enabled' if enabled else 'disabled')
        directory.mkdir(parents=True, exist_ok=True)
        text = source + ('\noptions TEGRA30_POWER\n' if enabled else '')
        text = re.sub(r'^objectdir\s+"[^"]+"', 'objectdir "' + str(directory) + '"', text, flags=re.M)
        path = directory / 'config.DEVELOPMENT_ARM'; path.write_text(text)
        run(parser, '-c', ROOT / 'xnu/iokit/conf', path, stdout=subprocess.DEVNULL)
        makefile = (directory / 'Makefile').read_text()
        assert ('Tegra30PowerManagement.cpo' in makefile) == enabled
        assert all(name + '.cpo' in makefile for name in ('IOPMrootDomain', 'IOServicePM', 'IOPMPowerSource'))
        flags = ['-DTEGRA30_POWER=1'] if enabled else []
        tables = subprocess.check_output(['clang', '-E', '-P', '-D__arm__',
            '-DBOARD_CONFIG_TEGRA30_NEXUS7=1', *flags,
            str(ROOT / 'xnu/iokit/KernelConfigTables.cpp')], text=True)
        assert ('IOClass\' = Tegra30Clock' in tables) == enabled
        assert ('IOClass\' = Tegra30PowerManagement' in tables) == enabled
        if compile_lcd:
            # Compile the real board consumer from each generated Makefile.
            # IDENT comes from conf; no manual -D/-U feature override is used.
            toolchain = Path(os.environ.get('NEXUS7_CCTOOLS',
                '/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))
            deps = Path(os.environ.get('NEXUS7_DEPS', '/home/xxiao/Projects/Project_iOS2ARM/build'))
            arguments = dict(SRCROOT=ROOT / 'xnu', SOURCE=ROOT / 'xnu/iokit', OBJROOT=objroot(),
                TARGET_CONFIGS='DEVELOPMENT ARM TEGRA30_NEXUS7', ARCH_CONFIG='ARM',
                KERNEL_CONFIG='DEVELOPMENT', MACHINE_CONFIG='TEGRA30_NEXUS7',
                XCRUN=ROOT / 'tools/linux/xcrun', SDKROOT='/', SDKROOT_RESOLVED='/', HOST_SDKROOT='/',
                CC=ROOT / 'tools/linux/clang-armv7', CXX=ROOT / 'tools/linux/clang-armv7',
                MIG=ROOT / 'build/host-mig/bin/mig',
                UNIFDEF=deps / 'deps/unifdef/usr/bin/unifdef', BUILD_LTO=0, BUILD_WERROR=0)
            for variable, name in (('STRIP', 'strip'), ('LIPO', 'lipo'), ('LIBTOOL', 'libtool'),
                                   ('NM', 'nm'), ('NMEDIT', 'nmedit')):
                arguments[variable] = toolchain / ('arm-apple-darwin11-' + name)
            for suffix in ('.cpo', '.d', '.d~'):
                (directory / ('Tegra30LCD' + suffix)).unlink(missing_ok=True)
            with (directory / 'compile.log').open('w') as log:
                run('make', '-C', directory, 'Tegra30LCD.cpo',
                    *(key + '=' + str(value) for key, value in arguments.items()),
                    env=dict(os.environ, PATH=str(ROOT / 'tools/linux') + os.pathsep + os.environ['PATH']),
                    stdout=log, stderr=subprocess.STDOUT)
            undefined = subprocess.check_output([str(toolchain / 'arm-apple-darwin11-nm'),
                '-u', str(directory / 'Tegra30LCD.cpo')], text=True)
            assert ('__ZN12Tegra30Clock' in undefined) == enabled
    print('PASS: real conf/files switch selects both power services and preserves Apple PM')


def device_tree_check():
    spec = importlib.util.spec_from_file_location('power_dt', ROOT / 'tools/build-device-tree.py')
    dt = importlib.util.module_from_spec(spec); spec.loader.exec_module(dt)
    blob = dt.build(ROOT / 'boot/device-tree/nexus7.dts')
    (OUT / 'nexus7.adt').write_bytes(blob)

    def node(offset):
        count, children = struct.unpack_from('<II', blob, offset); offset += 8
        properties = {}
        for _ in range(count):
            key, length = struct.unpack_from('<32sI', blob, offset); offset += 36
            properties[key.rstrip(b'\0').decode()] = blob[offset:offset + length]
            offset += (length + 3) & ~3
        nodes = []
        for _ in range(children):
            child, offset = node(offset); nodes.append(child)
        return (properties, nodes), offset

    tree, end = node(0); assert end == len(blob)
    armio = next(c for c in tree[1] if c[0]['name'] == b'arm-io\0')
    clock = next(c[0] for c in armio[1] if c[0]['name'] == b'clock-controller\0')
    pmc = next(c[0] for c in armio[1] if c[0]['name'] == b'pmc\0')
    assert clock['reg'] == struct.pack('<II', 0x60006000, 0x1000)
    assert clock['ClockProfile'] == b'nvidia,tegra30-car-runtime\0'
    assert clock['compatible'] == b'nvidia,tegra30-car\0'
    assert pmc['reg'] == struct.pack('<II', 0x7000e400, 0x400)
    assert pmc['PowerProfile'] == b'asus,grouper-runtime\0'
    assert pmc['SuspendProfile']==b'asus,grouper-lp1\0' and pmc['enable-lp1']==struct.pack('<I',0)
    pmic=next(c[0] for c in armio[1] if c[0]['name']==b'power-management\0')
    assert pmic['PMICModel']==b'grouper-straps\0' and pmic['PMICProfile']==b'asus,grouper-pmic\0'
    assert pmic['reg']==struct.pack('<12I',0x7000d000,0x100,0x60006000,0x1000,
        0x6000d000,0x1000,0x70003000,0x400,0x60007000,0x1000,0x60005000,0x1000)
    run(sys.executable, ROOT / 'tools/tests/test-device-tree.py')


def check():
    (OUT / 'checks.json').unlink(missing_ok=True)
    directory = OUT / 'tests'; directory.mkdir(parents=True, exist_ok=True)
    run(os.environ.get('HOST_CXX', 'clang++'), '-std=c++98', '-g', '-Wall', '-Wextra', '-Werror',
        '-fno-omit-frame-pointer', '-fsanitize=address,undefined',
        ROOT / 'tools/tests/power-policy.cpp', '-o', directory / 'power-policy')
    run(directory / 'power-policy')
    run(os.environ.get('HOST_CXX','clang++'),'-std=c++98','-g','-Wall','-Wextra','-Werror',
        '-fsanitize=address,undefined',ROOT/'tools/tests/audio-i2c-gpio.cpp','-o',directory/'power-i2c-gpio')
    run(directory/'power-i2c-gpio')
    with tempfile.TemporaryDirectory(prefix='power-headers-', dir=directory) as temporary:
        include = Path(temporary)
        for name in ('IOKit/IOService.h', 'IOKit/IOLocks.h', 'IOKit/IOLib.h',
                     'IOKit/IOMemoryDescriptor.h', 'IOKit/pwr_mgt/RootDomain.h',
                     'libkern/c++/OSData.h','libkern/OSAtomic.h','IOKit/IOMessage.h',
                     'IOKit/pwr_mgt/IOPM.h'):
            path = include / name; path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('#include "power-iokit-stubs.h"\n')
        run(os.environ.get('HOST_CXX', 'clang++'), '-std=c++98', '-g', '-Wall', '-Wextra', '-Werror',
            '-fno-omit-frame-pointer', '-fsanitize=address,undefined', '-pthread',
            '-I' + str(include), '-I' + str(ROOT / 'tools/tests'),
            ROOT / 'tools/tests/power.cpp', '-o', directory / 'power')
        run(directory / 'power', env=dict(os.environ,
            ASAN_OPTIONS='detect_leaks=1:halt_on_error=1', UBSAN_OPTIONS='halt_on_error=1'))
        header=include/'pexpert/arm/tegra30_power.h';header.parent.mkdir(parents=True,exist_ok=True)
        header.write_text('#include "'+str(ROOT/'xnu/pexpert/pexpert/arm/tegra30_power.h')+'"\n')
        run(os.environ.get('HOST_CXX','clang++'),'-std=c++98','-g','-Wall','-Wextra','-Werror',
            '-fno-omit-frame-pointer','-fsanitize=address,undefined','-pthread',
            '-I'+str(include),'-I'+str(ROOT/'tools/tests'),
            ROOT/'tools/tests/power-pmic-service.cpp','-o',directory/'power-pmic-service')
        run(directory/'power-pmic-service')
    config_check(compile_lcd=True)
    deep_config_check()
    device_tree_check()
    linked_check()
    run(sys.executable, ROOT / 'tools/tests/test-lcd.py')
    save('checks.json', dict(passed=True, sanitizers=['ASan', 'UBSan'],
        production_power_service=True, fault_injection=True,
        production_pmic_service=True, dvfs_rail_order=True, byte_i2c_packet_and_gpio=True,
        lp1_linked_arm=True, lp1_c_bridge=True, secondary_powergate=True,
        linked=json.loads((OUT/'linked-checks.json').read_text()),
        apple_dt_parser=True, conf_switch=True, lcd_regression=True,
        hardware_run=False, pm_scheduler='modeled', mmio='modeled'))


def build():
    (OUT / 'build-result.json').unlink(missing_ok=True)
    env = dict(os.environ, NEXUS7_OBJROOT=str(objroot()),
               NEXUS7_BUILD_ROOT=str(OUT), NEXUS7_UART_PHYS='0x70006000')
    with (OUT / 'build-console.log').open('w') as log:
        run(ROOT / 'tools/build-nexus7.sh', env=env, stdout=log, stderr=subprocess.STDOUT)
    config_check(compile_lcd=True)
    deep_config_check()
    target = objroot() / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7'
    linked = (target / 'link.filelist').read_text()
    for name in ('Tegra30PowerManagement','Tegra30PMIC','Tegra30LCD','IOServicePM','IOPMrootDomain','IOPMPowerSource'):
        assert name + '.cpo' in linked, name
    for name in ('tegra30_lp1','tegra30_lp1_asm'):assert name+'.o' in linked,name
    toolchain = Path(os.environ.get('NEXUS7_CCTOOLS',
        '/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))
    symbols = subprocess.check_output([str(toolchain / 'arm-apple-darwin11-nm'),
                                      str(target / 'mach_kernel.sys')], text=True)
    for name in ('__ZN12Tegra30Clock5startEP9IOService',
                 '__ZN22Tegra30PowerManagement5startEP9IOService',
                 '__ZN11Tegra30PMIC5startEP9IOService','_tegra30_lp1_enter',
                 '_tegra30_lp1_context_enter','_clock_account_platform_sleep'):
        assert re.search(r'\b[Tt] ' + re.escape(name) + r'$', symbols, re.M), name
    kernel = OUT / 'output/mach_kernel'
    linked_check()
    save('build-result.json', dict(passed=True, kernel=str(kernel),
        kernel_sha256=hashlib.sha256(kernel.read_bytes()).hexdigest(),
        conf_switch=True, apple_power_framework=True, hardware_run=False))
    print('PASS: ARMv7 kernel linked with Apple PM and Tegra power/clock backend:', kernel)


def probe():
    # Reuse the existing generic freestanding ARMv7 probe linker. Its libSystem
    # export image is link-only; neither the stub nor the probe is installed.
    import touch
    touch.probe(kind='power', output=OUT)


if __name__ == '__main__':
    actions = {'power-analyze': analyze, 'power-check': check, 'power-linked-check': linked_check,
               'power-build': build, 'power-probe-build': probe}
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=actions)
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    actions[args.action]()
