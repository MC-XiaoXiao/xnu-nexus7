#!/usr/bin/env python3
"""Watchdog workflow for run-nexus7.sh; watchdog-check/offline-build use no device."""
from pathlib import Path
import argparse, hashlib, importlib, json, os, re, subprocess, sys, time

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT/'build/watchdog'
PORT = os.environ.get('NEXUS7_PORT', '/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A5069RR4-if00-port0')

def run(*argv, **kwargs):
    subprocess.run([str(x) for x in argv], check=True, **kwargs)

def workload(action):
    run(sys.executable, ROOT/'tools/storage-workload.py', action,
        '--kind', 'watchdog', '--out', OUT/'workload', '--port', PORT)

def source_hashes():
    paths = [ROOT/'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Tegra30Watchdog.cpp',
        ROOT/'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Tegra30CPU.cpp',
        ROOT/'xnu/iokit/Kernel/IOTimerEventSource.cpp', ROOT/'xnu/osfmk/kern/thread_call.c',
        ROOT/'xnu/pexpert/arm/pe_tegra30.c']
    paths += [ROOT/'xnu/osfmk/arm'/name for name in ('smp.c', 'secondary.s', 'cpu.c',
        'locore.s', 'tegra30_cpu_early.s', 'tegra30_l2.c', 'asm_help.h', 'atomic.s', 'machine_routines_asm.s',
        'cpu_data.h', 'pcb.c', 'cswitch.s', 'traps_lo.s', 'hw_lock.s', 'pmap.c',
        'pmap_asid.c', 'etimer.c', 'rtclock.c', 'armv/cpufunc-v7.s', 'armv/cache.s')]
    paths += [ROOT/'xnu/libkern/arm/OSAtomic.s']
    paths += [ROOT/'xnu/osfmk/kern'/name for name in ('timer_call.c', 'timer_call.h',
        'call_entry.h', 'thread_call.h', 'sched_prim.c', 'thread.c')]
    paths += [ROOT/'xnu/iokit/Kernel'/name for name in ('IOWorkLoop.cpp',
        'IOInterruptController.cpp', 'IOInterruptEventSource.cpp', 'IOFilterInterruptEventSource.cpp')]
    paths += [ROOT/'xnu/pexpert/arm/tegra30_lp1_asm.s']
    paths += [ROOT/'tools'/name for name in ('run-nexus7.sh', 'watchdog.py',
        'build-nexus7.sh', 'linux/check-input-cache.py', 'tests/test-nexus7-input-cache.py',
        'tests/watchdog-smp-linked.py', 'tests/watchdog-locks-linked.py',
        'tests/watchdog-a9-linked.py', 'tests/watchdog-exclusives-linked.py', 'tests/test-arm-user-ttb.py',
        'tests/test-arm-user-ttb-linked.py', 'tests/test-arm-cache-ranges.py',
        'tests/test-arm-cache-traps-linked.py', 'tests/test-arm-pte-linked.py', 'tests/test-arm-pmap-cache-broadcast.py',
        'tests/test-arm-pmap-cache-sync.py', 'tests/test-arm-pmap-retained-root.py', 'tests/power-linked.py')]
    for component in ('iokit', 'osfmk', 'pexpert', 'libkern'):
        paths += [ROOT/'xnu'/component/'conf'/name for name in ('files.arm', 'MASTER.arm.tegra30_nexus7')]
    return {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest() for p in paths}

def historical_evidence():
    evidence = []
    for name in ('20261016T210840Z', '20261016T231249Z'):
        path = ROOT/'build/setup-userland'/name/'serial.log'
        if not path.is_file():
            evidence.append(dict(run=name, available=False))
            continue
        data = path.read_bytes()
        text = data.decode(errors='replace').replace('\r', '')
        evidence.append(dict(run=name, available=True, serial_log=str(path),
            sha256=hashlib.sha256(data).hexdigest(),
            bootargs=re.findall(r"Kernel boot args: '([^']*)'", text),
            watchdog_banners=re.findall(r'\[tegra-watchdog\] armed[^\n]*', text),
            # SMP UART output can interleave inside the beginning of a line.
            dedicated_thread_marker='dedicated-thread=1' in text,
            watchdog_resets=text.count('Reset cause: WATCHDOG'),
            software_resets=text.count('Reset cause: SW_MAIN'),
            fatal_markers=[m for m in ('panic(cpu', 'Fatal exception:', 'Debugger called:') if m in text],
            last_watchdog_counters={key: int(value) for key, value in re.findall(
                r'debug\.(tegra_watchdog_\w+): (\d+)', text)}))
    return dict(read_only_historical_logs=True, observations=evidence,
        conclusion='Available logs are historical evidence; a short later thread-feeding run is not a root-cause proof.')

def offline_check(kernel):
    directory = ROOT/'build/watchdog-offline'
    directory.mkdir(parents=True, exist_ok=True)
    report = directory/'results.json'
    report.write_text(json.dumps(dict(passed=False, device_accessed=False))+'\n')
    kernel = Path(kernel).resolve()
    if not (kernel.parent/'osfmk/DEVELOPMENT/assym.s').is_file():
        verification = json.loads((kernel.parent/'verification.json').read_text())
        original = Path(verification['kernel'])
        if hashlib.sha256(original.read_bytes()).digest() != hashlib.sha256(kernel.read_bytes()).digest():
            raise RuntimeError('Original build objects do not match the packaged kernel; rebuild')
        kernel = original
    provenance_path = directory/'build-inputs.json'
    if not provenance_path.is_file():
        raise RuntimeError('Missing build provenance; run tools/run-nexus7.sh watchdog-offline-build')
    provenance = json.loads(provenance_path.read_text())
    current_kernel_sources = {k:v for k,v in source_hashes().items() if k.startswith('xnu/')}
    if (provenance['kernel_sha256'] != hashlib.sha256(kernel.read_bytes()).hexdigest() or
        provenance['kernel_sources'] != current_kernel_sources):
        raise RuntimeError('Kernel sources differ from verified build; run tools/run-nexus7.sh watchdog-offline-build')
    python = os.environ.get('NEXUS7_TEST_PYTHON',
        str(ROOT.parent/'analysis/iphone5-7.1.2/venv/bin/python'))
    if not Path(python).is_file(): python = sys.executable
    reference = Path(os.environ.get('NEXUS7_IOS6_KERNEL',
        ROOT.parent/'analysis/ios6-n41/mach.development.s5l8950x')).resolve()
    tests = [
        ('test-nexus7-input-cache.py', []),
        ('test-arm-user-ttb.py', []),
        ('test-arm-pmap-retained-root.py', []),
        ('test-arm-user-ttb-linked.py', []),
        ('watchdog-a9-linked.py', ['--kernel', kernel, '--output', directory/'a9-linked.json']),
        ('watchdog-exclusives-linked.py', ['--kernel', kernel, '--output', directory/'exclusives-linked.json']),
        ('test-arm-cache-ranges.py', ['--objroot', kernel.parent.parent]),
        ('test-arm-cache-traps-linked.py', ['--objroot', kernel.parent.parent] +
            (['--baseline', directory/'cache-before-fix-kernel.sys']
                if (directory/'cache-before-fix-kernel.sys').is_file() else [])),
        ('test-arm-pte-linked.py', []),
        ('test-arm-pmap-cache-broadcast.py', []),
        ('test-arm-pmap-cache-sync.py', []),
        ('power-linked.py', ['--kernel', kernel, '--report', directory/'power-linked.json']),
        ('test-arm-l1-lifecycle.py', []),
        ('test-arm-irq-linked.py', []),
        ('watchdog-locks-linked.py', ['--kernel', kernel, '--reference', reference,
            '--output', directory/'locks-linked.json']),
        ('watchdog-smp-linked.py', ['--kernel', kernel, '--output', directory/'linked.json']),
        ('test-tegra30-irq-linked.py', ['--kernel', kernel]),
        ('test-tegra30-reset.py', ['--kernel', kernel]),
        ('test-arm-event-queue-integration.py', []),
        ('test-arm-preemption-linked.py', []),
        ('test-arm-user-return-guards-linked.py', []),
        ('test-arm-smp-linked.py', []),
        ('test-arm-smp-pv.py', []),
        ('test-arm-asid-lifecycle.py', []),
    ]
    result = dict(passed=False, device_accessed=False, kernel=str(kernel), sources=source_hashes(),
        kernel_sha256=hashlib.sha256(kernel.read_bytes()).hexdigest(), tests=[],
        ios6_reference=str(reference), ios6_reference_sha256=hashlib.sha256(reference.read_bytes()).hexdigest(),
        limits=['Injected stalls prove dependency paths, not the historical hang cause.',
                'No real multicore MMU/cache/GIC timing or iOS boot is emulated.'])
    with (directory/'checks.log').open('w') as log:
        for name, arguments in tests:
            print('Watchdog offline:', name, flush=True)
            log.write('\n'+name+'\n'); log.flush()
            try:
                run(python, ROOT/'tools/tests'/name, *arguments,
                    env=dict(os.environ, ARM_KERNEL=str(kernel)), stdout=log, stderr=subprocess.STDOUT)
            except subprocess.CalledProcessError:
                result['failed_test'] = name
                report.write_text(json.dumps(result, indent=2)+'\n')
                raise RuntimeError(f'{name} failed; see {directory / "checks.log"}')
            result['tests'].append(name)
    locks = json.loads((directory/'locks-linked.json').read_text())
    if (source_hashes() != result['sources'] or
        hashlib.sha256(kernel.read_bytes()).hexdigest() != result['kernel_sha256'] or
        hashlib.sha256(reference.read_bytes()).hexdigest() != result['ios6_reference_sha256'] or
        locks['kernel_sha256'] != result['kernel_sha256'] or
        locks['high_policy'][0]['sha256'] != result['ios6_reference_sha256'] or
        json.loads((directory/'linked.json').read_text())['kernel_sha256'] != result['kernel_sha256']):
        result['error'] = 'Source or kernel changed during verification; rerun from a stable build'
        report.write_text(json.dumps(result, indent=2)+'\n')
        raise RuntimeError(result['error'])
    result['passed'] = True
    (directory/'history.json').write_text(json.dumps(historical_evidence(), indent=2)+'\n')
    report.write_text(json.dumps(result, indent=2)+'\n')
    print('PASS: watchdog/SMP offline checks:', report)

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=('watchdog-check','watchdog-offline-build',
        'watchdog-build','watchdog-test','watchdog-clean'))
    args=parser.parse_args()
    if args.action in ('watchdog-check', 'watchdog-offline-build'):
        directory = ROOT/'build/watchdog-offline'
        if args.action == 'watchdog-offline-build':
            directory.mkdir(parents=True, exist_ok=True)
            (directory/'results.json').write_text(json.dumps(dict(passed=False,
                device_accessed=False, state='building'))+'\n')
            before = source_hashes()
            with (directory/'build-console.log').open('w') as log:
                run(ROOT/'tools/build-nexus7.sh', env=dict(os.environ,
                    NEXUS7_BUILD_ROOT=str(directory), NEXUS7_OBJROOT=str(directory/'objects')),
                    stdout=log, stderr=subprocess.STDOUT)
            if source_hashes() != before:
                raise RuntimeError('Analysis sources changed during the build; rerun')
            (directory/'build-inputs.json').write_text(json.dumps(dict(
                kernel_sha256=hashlib.sha256((directory/'output/mach_kernel.sys').read_bytes()).hexdigest(),
                kernel_sources={k:v for k,v in before.items() if k.startswith('xnu/')}), indent=2)+'\n')
            offline_check(directory/'output/mach_kernel.sys')
        else:
            offline_check(os.environ.get('NEXUS7_WATCHDOG_KERNEL', directory/'output/mach_kernel.sys'))
        return
    OUT.mkdir(parents=True, exist_ok=True)
    if args.action=='watchdog-clean': workload('remove'); return
    (OUT/'results.json').unlink(missing_ok=True)
    with (OUT/'build-console.log').open('w') as log:
        run(ROOT/'tools/build-nexus7.sh', env=dict(os.environ,NEXUS7_BUILD_ROOT=str(OUT)),
            stdout=log, stderr=subprocess.STDOUT)
    kernel=OUT/'output/mach_kernel'
    test_python=os.environ.get('NEXUS7_TEST_PYTHON',str(ROOT.parent/'analysis/iphone5-7.1.2/venv/bin/python'))
    run(test_python,ROOT/'tools/tests/test-tegra30-reset.py','--kernel',OUT/'output/mach_kernel.sys')
    run(ROOT/'tools/build-xnu-shim.sh',env=dict(os.environ,SHIM_PLATFORM='nexus7',
        SHIM_UART_PHYS='0x70006000',SHIM_OUT=str(OUT/'shim')))
    workload('build')
    for name in ('normal','fault'):
        bootargs='-v debug=0x8 keepsyms=1 serial=6 rd=disk0s2 init=/usr/libexec/nexus7-init nexus7_user_darwin=13 launchctl_enforce_codesign=0'
        if name=='fault': bootargs+=' watchdog_test=1'
        run(sys.executable,ROOT/'tools/package-xnu-boot.py','--kernel',kernel,
            '--shim',OUT/'shim/xnu-shim.bin','--kernel-uart','UARTA',
            '--memory-mib','512','--bootargs',bootargs,'--out',OUT/name/'bundle')
    if args.action=='watchdog-build': return
    u=importlib.import_module('uboot-xnu')
    class TimedConsole(u.Console):
        def __init__(self,*a,**kw):
            super().__init__(*a,**kw); self.tail=b''; self.fault_time=self.reset_time=None
        def read(self,timeout):
            data=super().read(timeout)
            self.tail=(self.tail+data)[-1024:]
            if self.fault_time is None and (re.search(rb'\[tegra-watchdog\] fault=[1-4] feeds=\d+\r*\n',self.tail) or b'MACH Reboot\r' in self.tail):
                self.fault_time=time.monotonic()
            if self.fault_time is not None and self.reset_time is None and b'U-Boot ' in self.tail:
                self.reset_time=time.monotonic()
            return data
    state=OUT/'workload/workload-installed.json'
    if state.exists():
        installed=json.loads(state.read_text())
        expected=hashlib.sha256((OUT/'workload/watchdog-probe').read_bytes()).hexdigest()
        if installed['path']!='/usr/libexec/watchdog-probe' or installed['sha256']!=expected:
            workload('remove')
    if not state.exists(): workload('install')
    results=[]
    at_bootloader=True
    try:
        for name,mode in (('normal',0),('no-feed',1),('irq-off',2),('scheduler',3),('panic',4)):
            directory=OUT/name; directory.mkdir(parents=True,exist_ok=True)
            queue=directory/'commands.json'
            commands=[]
            if mode==0:
                commands=["/usr/sbin/sysctl debug.tegra_watchdog_fault; test $? -ne 0 && printf '\\n[watchdog-test] FAULT_UNAVAILABLE\\n'",
                    "printf '\\n[watchdog-test] IDLE_BEGIN\\n'; /bin/sleep 25; printf '\\n[watchdog-test] IDLE_PASS\\n'",
                    "/usr/libexec/watchdog-probe & /bin/sleep 2; printf '\\n[watchdog-test] INTERACTIVE_PASS\\n'; wait",
                    "/usr/libexec/watchdog-probe reboot"]
            else:
                commands=["/usr/libexec/watchdog-probe invalid",
                    "/usr/libexec/watchdog-probe sync && /usr/sbin/sysctl -w debug.tegra_watchdog_fault="+str(mode)]
            queue.write_text(json.dumps(commands)+'\n')
            bundle=OUT/('normal' if mode==0 else 'fault')/'bundle'
            manifest=json.loads((bundle/'manifest.json').read_text())
            logpath=directory/'serial.log'
            with logpath.open('wb') as log:
                c=TimedConsole(PORT,log)
                try:
                    c.connect(True)
                    for filename,record in manifest['files'].items():
                        assert hashlib.sha256((bundle/filename).read_bytes()).hexdigest()==record['sha256']
                    u.ensure_upload(c,bundle/'xnu-shim.bin',0x88000000)
                    # Force every case through real fastboot, not a RAM cache hit.
                    size=u.ensure_upload(c,bundle/'xnu-kernel',0x92000000,'fastboot',force=True)
                    dt_size=u.ensure_upload(c,bundle/'xnu-device-tree.adt',0x91000000)
                    fb=u.framebuffer_arguments(c,manifest)
                    u.set_boot_arguments(c,manifest['bootargs'])
                    u.watchdog_start(c,30)
                    at_bootloader=False
                    c.line(f'go 88000000 92000000 {size:x} 20000000 "${{xnu_args}}" 91000000 {dt_size:x}{fb}')
                    observed=u.wait_reboot(c,150,False,queue)
                    at_bootloader=True
                    elapsed=None if c.reset_time is None else round(c.reset_time-c.fault_time,3)
                finally: c.close()
            serial=logpath.read_text(errors='replace').replace('\r','')
            checks={'kernel_takeover':f'[tegra-watchdog] armed timeout=10s feed=1000ms test={int(mode!=0)}' in serial,
                'root_mounted':'BSD root: disk0s2' in serial,
                'shell_interaction':bool(re.search(r'(?m)^\[nexus7-console\] COMMAND_DONE id=0 status=0$',serial)),
                'no_unexpected_panic': mode==4 or not any(x in serial for x in ('panic(cpu','Fatal exception:','Debugger called:'))}
            if mode==0:
                checks.update(requested_reboot='MACH Reboot' in serial,
                    soc_reset='Reset cause: SW_MAIN' in serial,
                    quick_reboot=elapsed is not None and elapsed<5,
                    idle_survives_two_timeouts='\n[watchdog-test] IDLE_PASS\n' in serial,
                    load_survives_two_timeouts='\n[watchdog-user] LOAD_PASS\n' in serial,
                    interactive_under_load='\n[watchdog-test] INTERACTIVE_PASS\n' in serial,
                    fault_interface_absent='\n[watchdog-test] FAULT_UNAVAILABLE\n' in serial)
            else:
                checks.update(hardware_reset=observed['watchdog_reset'],
                    injected_fault=f'[tegra-watchdog] fault={mode} feeds=' in serial,
                    bounded_recovery=elapsed is not None and 5<=elapsed<=15,
                    invalid_request_rejected='\n[watchdog-test] INVALID_REJECTED\n' in serial)
                if mode==4: checks['expected_panic']='Debugger called: <panic>' in serial
            result={'name':name,'passed':all(checks.values()),'checks':checks,
                'fault_to_boot_banner_seconds':elapsed,'serial_sha256':hashlib.sha256(logpath.read_bytes()).hexdigest()}
            (directory/'result.json').write_text(json.dumps(result,indent=2)+'\n')
            results.append(result); print(json.dumps(result,indent=2),flush=True)
            if not result['passed']: raise RuntimeError('Watchdog hardware verification failed: '+name)
    except Exception as error:
        (OUT/'results.json').write_text(json.dumps({'passed':False,'cases':results,
            'error':str(error),'kernel_sha256':hashlib.sha256(kernel.read_bytes()).hexdigest()},indent=2)+'\n')
        raise
    finally:
        # Removal is attempted only from U-Boot; a timed-out kernel is retained
        # for diagnosis rather than sending bootloader commands into its shell.
        if at_bootloader:
            pending_error=sys.exc_info()[0] is not None
            try: workload('remove')
            except Exception as error:
                (OUT/'cleanup.json').write_text(json.dumps({'workload_removed':False,'error':str(error)},indent=2)+'\n')
                if not pending_error: raise
                print('Cleanup also failed: '+str(error),file=sys.stderr,flush=True)
            else:
                (OUT/'cleanup.json').write_text(json.dumps({'workload_removed':True},indent=2)+'\n')
    result={'passed':len(results)==5 and all(r['passed'] for r in results),
        'transport':'real Nexus7 fastboot stage/continue, UART observation',
        'kernel_sha256':hashlib.sha256(kernel.read_bytes()).hexdigest(),'cases':results}
    (OUT/'results.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(result,indent=2),flush=True)

if __name__=='__main__': main()
