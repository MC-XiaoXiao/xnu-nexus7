#!/usr/bin/env python3
"""Internal CPU build/fixture/fastboot workflow for run-nexus7.sh."""
from pathlib import Path
import argparse, hashlib, json, os, re, subprocess, sys
ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/'build/cpu-platform'
PORT=os.environ.get('NEXUS7_PORT','/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A5069RR4-if00-port0')

def run(*argv, **kwargs):
    subprocess.run([str(x) for x in argv],check=True,**kwargs)

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def fixtures():
    source=(ROOT/'boot/device-tree/nexus7.dts').read_text()
    configurations=[('quad',4,4,[0,1,2,3],None),('dual',2,2,[0,1],None),
                    ('single',1,1,[0],None),('disabled',3,3,[0,2,3],None),
                    ('capped',4,2,[0,1],None),('duplicate',0,0,[], 'duplicate reg')]
    selected=os.environ.get('NEXUS7_CPU_CASES',','.join(c[0] for c in configurations)).split(',')
    if not selected or len(set(selected))!=len(selected) or set(selected)-{c[0] for c in configurations}:
        raise ValueError('NEXUS7_CPU_CASES must name distinct CPU fixtures')
    result=[]
    for name,discovered,configured,ids,error in configurations:
        if name not in selected: continue
        text=source
        if name in ('single','dual'):
            for i in range(discovered,4):
                text,n=re.subn(r'        cpu'+str(i)+r' \{.*?        \};\n','',text,flags=re.S)
                assert n==1
        if name=='disabled': text=text.replace('        cpu1 {','        cpu1 {\n            status = "disabled";',1)
        if name=='duplicate': text=text.replace('reg = <0x1>;','reg = <0x0>;',1)
        directory=OUT/name; directory.mkdir(parents=True,exist_ok=True)
        board=directory/'board.dts'; board.write_text(text)
        tree=directory/'device-tree.adt'
        run(sys.executable,ROOT/'tools/build-device-tree.py','--board',board,'--uart','0x70006000','--out',tree)
        case=dict(name=name,discovered=discovered,configured=configured,ids=ids,error=error,
                  tree_sha256=digest(tree),bootargs='cpus=2' if name=='capped' else '')
        (directory/'case.json').write_text(json.dumps(case,indent=2)+'\n')
        result.append(case)
    return result

def verify(case,attempts,status):
    directory=OUT/case['name']
    serial=(directory/'serial.log').read_text(errors='replace')
    hardware=(directory/'hardware.log').read_text(errors='replace')
    checks=dict(transport_completed=status==0,
                fastboot_uploaded='through fastboot to RAM only' in hardware,
                watchdog_recovered=serial.count('Reset cause: WATCHDOG')==attempts)
    if case['error']:
        checks.update(expected_panic=serial.count('Tegra30 CPU: '+case['error'])==attempts,
                      no_usermode='[cpu-user]' not in serial,
                      no_root_mount='BSD root:' not in serial)
    else:
        checks.update(no_panic=not any(s in serial for s in ('panic(cpu','Fatal exception:','Debugger called:')),
                      topology=serial.count('[tegra-cpu] discovered=%d configured=%d boot=0 online=1'%(case['discovered'],case['configured']))==attempts,
                      boot_binding=serial.count('[tegra-cpu] cpu=0 state=running mach=1')==attempts,
                      user_pass=serial.count('[cpu-user] CPU_PASS')==attempts and '[cpu-user] CPU_FAIL' not in serial,
                      root_mount=serial.count('BSD root: disk0s2')==attempts,
                      user_load=serial.count('[cpu-user] load=1')==attempts,
                      repeated_queries=serial.count('[cpu-user] queries=512')==attempts)
        found=re.findall(r'\[tegra-cpu\] cpu=(\d+) state=([^ ]+) mach=(\d+)',serial)
        expected=[(str(i),'unregistered' if i else 'running','0' if i else '1') for i in case['ids']]*attempts
        checks['cpu_services']=sorted(found)==sorted(expected)
        for field in ('max','physical_max','logical_max','active','physical','logical','commpage_active','commpage_physical','commpage_logical','commpage_up'):
            expected_value=case['configured'] if field in ('max','physical_max','logical_max') else (int(case['configured']==1) if field=='commpage_up' else 1)
            checks[field]=serial.count('[cpu-user] %s=%d\n'%(field,expected_value))==attempts
    result=dict(case=case,attempts=attempts,passed=all(checks.values()),checks=checks,
                kernel=json.loads((directory/'bundle/manifest.json').read_text())['files']['xnu-kernel'],
                transport='fastboot stage/continue')
    (directory/'results.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(result,indent=2),flush=True)
    if not result['passed']: raise RuntimeError('CPU verification failed: '+case['name'])
    return result

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action',choices=('cpu-check','cpu-build','cpu-test','cpu-clean'))
    args=parser.parse_args()
    OUT.mkdir(parents=True,exist_ok=True)
    installer=[sys.executable,ROOT/'tools/storage-workload.py']
    if os.environ.get('NEXUS7_CPU_ADMIN')=='1': installer=['pkexec',sys.executable,ROOT/'tools/storage-workload.py']
    def workload(action):
        run(*installer,action,'--kind','cpu','--out',OUT/'workload','--port',PORT)
    if args.action=='cpu-clean': workload('remove'); return
    (OUT/'results.json').unlink(missing_ok=True)
    run(sys.executable,ROOT/'tools/tests/test-tegra30-cpu.py')
    run(sys.executable,ROOT/'tools/tests/test-arm-cpu-platform.py')
    run(sys.executable,ROOT/'tools/tests/test-device-tree.py')
    if args.action=='cpu-check': return
    env=dict(os.environ,NEXUS7_BUILD_ROOT=str(OUT))
    with (OUT/'build-console.log').open('w') as log:
        run(ROOT/'tools/build-nexus7.sh',env=env,stdout=log,stderr=subprocess.STDOUT)
    kernel=Path(os.environ['NEXUS7_OBJROOT'])/'DEVELOPMENT_ARM_TEGRA30_NEXUS7/mach_kernel'
    env=dict(os.environ,SHIM_PLATFORM='nexus7',SHIM_UART_PHYS='0x70006000',SHIM_OUT=str(OUT/'shim'))
    run(ROOT/'tools/build-xnu-shim.sh',env=env)
    run(sys.executable,ROOT/'tools/storage-workload.py','build','--kind','cpu','--out',OUT/'workload')
    cases=fixtures()
    for case in cases:
        directory=OUT/case['name']
        (directory/'results.json').unlink(missing_ok=True)
        bootargs='debug=0x8 keepsyms=1 serial=1 rd=disk0s2 init=/usr/libexec/nexus7-cpu-probe n7g=0 '+case['bootargs']
        run(sys.executable,ROOT/'tools/package-xnu-boot.py','--kernel',kernel,
            '--shim',OUT/'shim/xnu-shim.bin','--device-tree',directory/'device-tree.adt',
            '--kernel-uart','UARTA','--memory-mib','128','--bootargs',bootargs,'--out',directory/'bundle')
    if args.action=='cpu-build': print('CPU bundles:',OUT); return
    if not (ROOT/'build/rootfs/installed.json').is_file(): raise RuntimeError('CPU test requires an installed rootfs')
    attempts=int(os.environ.get('NEXUS7_ATTEMPTS','1'))
    watchdog=int(os.environ.get('NEXUS7_WATCHDOG_SECONDS','30'))
    if not 1<=attempts<=10 or not 1<=watchdog<=255: raise ValueError('invalid attempts/watchdog')
    results=[]
    try:
        workload('install')
        for case in cases:
            directory=OUT/case['name']; (directory/'serial.log').write_text('')
            with (directory/'hardware.log').open('w') as log:
                completed=subprocess.run([sys.executable,str(ROOT/'tools/uboot-xnu.py'),'debug',
                    '--bundle',str(directory/'bundle'),'--port',PORT,'--interrupt',
                    '--transport','fastboot','--force-upload','--attempts',str(attempts),
                    '--watchdog-seconds',str(watchdog),'--log',str(directory/'serial.log')],stdout=log,stderr=subprocess.STDOUT)
            results.append(verify(case,attempts,completed.returncode))
    finally:
        workload('remove')
    result=dict(passed=all(r['passed'] for r in results),results=results,
                workload_removed=not (OUT/'workload/workload-installed.json').exists())
    (OUT/'results.json').write_text(json.dumps(result,indent=2)+'\n')
    print('PASS: CPU fastboot matrix; workload removed:',OUT/'results.json')

if __name__=='__main__': main()
