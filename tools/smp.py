#!/usr/bin/env python3
"""Internal SMP workflow. Public entry point: tools/run-nexus7.sh smp-*.

smp-check, smp-build and smp-setup-build never access a device.
"""
from pathlib import Path
import argparse, hashlib, json, os, re, subprocess, sys
ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/'build/smp'
PORT=os.environ.get('NEXUS7_PORT','/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A5069RR4-if00-port0')
ROUND_PATTERN=r'\[smp-user\] round=(\d+) single-us=(\d+) parallel-us=(\d+) checksum=(\d+) match=(\d+)'

def run(*argv,**kw):
    return subprocess.run([str(x) for x in argv],check=True,**kw)

def workload(action):
    argv=[sys.executable,ROOT/'tools/storage-workload.py',action,'--kind','smp',
          '--out',OUT/'workload','--port',PORT]
    # The Nexus7 UMS udev rule grants this user access to partition 2.
    # The installer checks that permission after gadget enumeration.
    run(*argv)

def check(kernel):
    kernel=Path(kernel).resolve()
    if not kernel.is_file():
        raise RuntimeError('Build the kernel first with tools/run-nexus7.sh smp-build')
    if not (kernel.parent/'osfmk/DEVELOPMENT/assym.s').is_file():
        # Packaged copies omit generated structure offsets used by linked
        # tests. Resolve the verified original only if its bytes still match.
        verification=json.loads((kernel.parent/'verification.json').read_text())
        original=Path(verification['kernel'])
        if hashlib.sha256(original.read_bytes()).digest()!=hashlib.sha256(kernel.read_bytes()).digest():
            raise RuntimeError('Original build objects no longer match the packaged kernel; rebuild')
        kernel=original
    python=os.environ.get('NEXUS7_SMP_PYTHON',
        str(ROOT.parent/'analysis/iphone5-7.1.2/venv/bin/python'))
    if not Path(python).is_file(): python=sys.executable
    run(python,'-c','import unicorn,capstone')
    tests=('test-smp-hfs-workload.py','test-arm-smp-pv.py','test-arm-l1-lifecycle.py','test-arm-asid-lifecycle.py',
        'test-arm-user-ttb.py','test-arm-pmap-enter.py','test-arm-pmap-refmod.py',
        'test-arm-pmap-nest.py','test-arm-pv-pool.py','test-tegra30-cpu.py',
        'test-arm-smp-linked.py','test-arm-spin-linked.py','test-arm-spin-wait-linked.py',
        'test-arm-mutex-linked.py','test-arm-rw-linked.py','test-arm-rw-slow-linked.py',
        'test-arm-preemption-linked.py','test-arm-user-ttb-linked.py')
    report=ROOT/'build/smp-offline'
    report.mkdir(parents=True,exist_ok=True)
    result=dict(passed=False,device_accessed=False,setup_boot_verified=False,
        kernel=str(kernel),kernel_sha256=hashlib.sha256(kernel.read_bytes()).hexdigest(),tests=[],
        sources={str(p.relative_to(ROOT)):hashlib.sha256(p.read_bytes()).hexdigest() for p in
            [ROOT/'xnu/osfmk/arm'/name for name in ('pmap.c','pmap_asid.c','hw_lock.s',
                'machine_routines_asm.s','cpufunc.h','armv/cpufunc-v7.s','armv/cpufunc-v6.s')]})
    (report/'results.json').write_text(json.dumps(result,indent=2)+'\n')
    with (report/'checks.log').open('w') as log:
        for name in tests:
            print('SMP offline:',name,flush=True)
            log.write('\n'+name+'\n');log.flush()
            try:
                run(python,ROOT/'tools/tests'/name,env=dict(os.environ,ARM_KERNEL=str(kernel)),
                    stdout=log,stderr=subprocess.STDOUT)
            except subprocess.CalledProcessError:
                result['failed_test']=name
                (report/'results.json').write_text(json.dumps(result,indent=2)+'\n')
                raise RuntimeError(f'{name} failed; see {report / "checks.log"}')
            result['tests'].append(name)
            (report/'results.json').write_text(json.dumps(result,indent=2)+'\n')
    result['passed']=True
    (report/'results.json').write_text(json.dumps(result,indent=2)+'\n')
    print('PASS: offline SMP regressions (iOS/Setup boot remains unverified):',report/'results.json')

def verify(name,cpus,attempts,status):
    directory=OUT/name
    serial=(directory/'serial.log').read_text(errors='replace').replace('\r','')
    hardware=(directory/'hardware.log').read_text(errors='replace')
    records=re.findall(ROUND_PATTERN,serial)
    # Each completed boot must independently satisfy the matrix. Aggregated
    # counts alone could hide a missing CPU or a slow boot behind another boot.
    boots=serial.split('Reset cause: WATCHDOG')[:-1]
    def boot_ok(boot):
        rows=re.findall(ROUND_PATTERN,boot)
        return (len(rows)==3 and [int(r[0]) for r in rows]==[0,1,2] and
            all(int(r[1])>0 and int(r[2])>0 and r[3]=='1164773380' and r[4]=='1' for r in rows) and
            boot.count('BSD root: disk0s2')==1 and
            all(boot.count(f'[smp-user] {key}={value}\n')==1 for key,value in (
                ('active',cpus),('max',cpus),('commpage-active',cpus),
                ('user-mask',(1<<cpus)-1),('tick-mask',(1<<cpus)-1),('physical-mask',(1<<cpus)-1))) and
            boot.count('[smp-user] SMP_PASS\n')==1)
    checks=dict(transport_completed=status==0,
        fastboot_uploaded='through fastboot to RAM only' in hardware,
        watchdog_recovered=serial.count('Reset cause: WATCHDOG')==attempts,
        root_mounted=serial.count('BSD root: disk0s2')==attempts,
        no_panic=not any(x in serial for x in ('panic(cpu','Fatal exception:','Debugger called:')),
        active=serial.count(f'[smp-user] active={cpus}\n')==attempts,
        maximum=serial.count(f'[smp-user] max={cpus}\n')==attempts,
        commpage=serial.count(f'[smp-user] commpage-active={cpus}\n')==attempts,
        user_execution=serial.count(f'[smp-user] user-mask={(1<<cpus)-1}\n')==attempts,
        timers=serial.count(f'[smp-user] tick-mask={(1<<cpus)-1}\n')==attempts,
        pass_marker=serial.count('[smp-user] SMP_PASS\n')==attempts and '[smp-user] SMP_FAIL' not in serial,
        checksums=len(records)==3*attempts and all(r[3]=='1164773380' and r[4]=='1' for r in records),
        individual_boots=len(boots)==attempts and all(boot_ok(boot) for boot in boots))
    # Boot-time kprintf/IOLog can interleave across CPUs. Check the runtime
    # physical mask alongside logical execution/timer masks instead.
    checks['cpu_binding']=serial.count(f'[smp-user] physical-mask={(1<<cpus)-1}\n')==attempts
    rounds=[dict(round=int(r[0]),single_us=int(r[1]),parallel_us=int(r[2]),checksum=int(r[3]),
                 speedup=round(int(r[1])/int(r[2]),3)) for r in records if int(r[2])]
    if cpus>1:
        checks['parallel_scaling']=len(rounds)==3*attempts and all(
            len(rows:=re.findall(ROUND_PATTERN,boot))==3 and all(int(r[2])>0 for r in rows) and
            sorted(int(r[1])/int(r[2]) for r in rows)[1]>1.25 for boot in boots)
        ipis=[int(v) for v in re.findall(r'\[smp-user\] ipi-mask=(\d+)',serial)]
        checks['scheduler_ipis']=len(ipis)==attempts and all(
            len(values:=re.findall(r'\[smp-user\] ipi-mask=(\d+)\n',boot))==1 and
            int(values[0]) & ((1<<cpus)-2) == (1<<cpus)-2 for boot in boots)
    manifest=json.loads((directory/'bundle/manifest.json').read_text())
    result=dict(case=name,cpus=cpus,attempts=attempts,passed=all(checks.values()),checks=checks,
        rounds=rounds,files=manifest['files'],serial_sha256=hashlib.sha256((directory/'serial.log').read_bytes()).hexdigest())
    (directory/'results.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(result,indent=2),flush=True)
    if not result['passed']: raise RuntimeError(f'SMP validation failed: {name}')
    return result

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action',choices=('smp-check','smp-build','smp-setup-build','smp-test','smp-clean'))
    args=parser.parse_args()
    OUT.mkdir(parents=True,exist_ok=True)
    if args.action=='smp-check':
        check(os.environ.get('NEXUS7_SMP_KERNEL',OUT/'output/mach_kernel.sys'));return
    if args.action=='smp-setup-build':
        run(sys.executable,ROOT/'tools/setup-userland.py','setup-build',env=dict(os.environ,
            NEXUS7_SETUP_REBUILD='1',NEXUS7_SETUP_CPUS=os.environ.get('NEXUS7_SETUP_CPUS','4')))
        check(ROOT/'build/setup-userland/kernel-build/output/mach_kernel.sys');return
    if args.action=='smp-clean': workload('remove');return
    if (OUT/'workload/workload-installed.json').exists():
        raise RuntimeError('A workload is still installed; run tools/run-nexus7.sh smp-clean before rebuilding')
    (OUT/'results.json').unlink(missing_ok=True)
    with (OUT/'build-console.log').open('w') as log:
        run(ROOT/'tools/build-nexus7.sh',env=dict(os.environ,NEXUS7_BUILD_ROOT=str(OUT),
            NEXUS7_OBJROOT=os.environ.get('NEXUS7_SMP_OBJROOT',str(ROOT/'build/obj-smp-userland'))),
            stdout=log,stderr=subprocess.STDOUT)
    check(OUT/'output/mach_kernel.sys')
    run(ROOT/'tools/build-xnu-shim.sh',env=dict(os.environ,SHIM_PLATFORM='nexus7',SHIM_UART_PHYS='0x70006000',SHIM_OUT=str(OUT/'shim')))
    workload('build')
    cases={'single':1,'dual':2,'quad':4}
    selected=os.environ.get('NEXUS7_SMP_CASES','single,dual,quad').split(',')
    if not selected or len(set(selected))!=len(selected) or set(selected)-cases.keys(): raise ValueError('Invalid NEXUS7_SMP_CASES')
    for name in selected:
        cpus=cases[name]
        (OUT/name/'results.json').unlink(missing_ok=True)
        bootargs=f'debug=0x8 keepsyms=1 serial=6 rd=disk0s2 init=/usr/libexec/nexus7-smp-bench n7g=0 watchdog_test=1 cpus={cpus}'
        run(sys.executable,ROOT/'tools/package-xnu-boot.py','--kernel',OUT/'output/mach_kernel',
            '--shim',OUT/'shim/xnu-shim.bin','--kernel-uart','UARTA','--memory-mib','128',
            '--bootargs',bootargs,'--out',OUT/name/'bundle')
    if args.action=='smp-build':return
    attempts=int(os.environ.get('NEXUS7_ATTEMPTS','1'))
    if not 1<=attempts<=10:raise ValueError('Invalid NEXUS7_ATTEMPTS')
    results=[]
    try:
        workload('install')
        for name in selected:
            directory=OUT/name
            (directory/'serial.log').write_text('')
            (directory/'results.json').unlink(missing_ok=True)
            with (directory/'hardware.log').open('w') as log:
                completed=subprocess.run([sys.executable,str(ROOT/'tools/uboot-xnu.py'),'debug','--bundle',str(directory/'bundle'),
                    '--port',PORT,'--interrupt','--transport','fastboot','--force-upload','--attempts',str(attempts),
                    '--watchdog-seconds','30','--recovery-timeout','100','--log',str(directory/'serial.log')],stdout=log,stderr=subprocess.STDOUT)
            results.append(verify(name,cases[name],attempts,completed.returncode))
    finally:
        workload('remove')
    result=dict(passed=all(r['passed'] for r in results),transport='real Nexus7 / fastboot stage+continue / UART',
                workload_sha256=hashlib.sha256((OUT/'workload/nexus7-smp-bench').read_bytes()).hexdigest(),
                results=results,workload_removed=not (OUT/'workload/workload-installed.json').exists())
    (OUT/'results.json').write_text(json.dumps(result,indent=2)+'\n')
    print('PASS: SMP real hardware matrix; workload removed:',OUT/'results.json')

if __name__=='__main__':main()
