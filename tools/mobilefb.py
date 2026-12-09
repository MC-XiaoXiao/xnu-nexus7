#!/usr/bin/env python3
"""LCD-backed iOS6 framebuffer and serial recovery; use run-nexus7.sh."""
from pathlib import Path
import hashlib
import importlib
import json
import os
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import termios
import time

ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/'build/mobilefb'
OUT.mkdir(parents=True,exist_ok=True)
TOOLS=Path(os.environ.get('NEXUS7_CCTOOLS','/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))
PORT=os.environ.get('NEXUS7_PORT','/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A5069RR4-if00-port0')
REFERENCE=ROOT/'build/lcd-offline/reference'
KERNEL_SHA='4d9ee55163f133f53689184d58ec8d9023e61a63a025e60b65e25f552356a828'
U=importlib.import_module('uboot-xnu')
SETUP=importlib.import_module('setup-userland')
ARGS='-v debug=0x8 keepsyms=1 serial=6 rd=disk0s2 init=/usr/libexec/nexus7-init nexus7_user_darwin=13 launchctl_enforce_codesign=0 cpus=1 nexus7_lcd=1 nexus7_lcd_cold=1 nexus7_mobilefb=1 nexus7_display=0 n7g=0'

class RecoveryConsole(U.Console):
    def close(self):
        # This dedicated UART must remain raw at 115200 between sessions.
        # Restoring the host's initial cooked/echo 9600 mode reflects target
        # output back into bash and can replay its previous command line.
        self.old=termios.tcgetattr(self.fd)
        super().close()

def run(*args,**kwargs):
    return subprocess.run(list(map(str,args)),check=True,**kwargs)

def sha(data):return hashlib.sha256(data).hexdigest()
def save(name,data):
    (OUT/name).write_text(json.dumps(data,indent=2,ensure_ascii=False)+'\n')

def payload():
    stage=OUT/'payload';stage.mkdir(exist_ok=True)
    for name in ('nexus7-init.S','nexus7-console-shell.c','nexus7-reboot.c','nexus7-mobilefb-probe.c'):
        run('clang','-target','armv7-apple-ios6.0','-marm','-Os','-ffreestanding','-fno-builtin',
            '-fno-stack-protector','-Wall','-Wextra','-Werror','-c',ROOT/'tools/payload'/name,'-o',stage/(name+'.o'))
    for name in ('nexus7-console-shell','nexus7-reboot'):
        run(TOOLS/'arm-apple-darwin11-ld','-arch','armv7','-static','-e','_start',
            stage/(name+'.c.o'),stage/'nexus7-init.S.o','-o',stage/name)
    # This dylib is a link-only export stub, never a device payload.
    (stage/'System.S').write_text('.syntax unified\n.arm\n.text\n'+''.join(
        '.globl '+n+'\n'+n+':\n bx lr\n' for n in ('_dlopen','_dlsym','_printf','_sleep','dyld_stub_binder')))
    run('clang','-target','armv7-apple-ios6.0','-c',stage/'System.S','-o',stage/'System.o')
    run(TOOLS/'arm-apple-darwin11-ld','-arch','armv7','-dylib','-undefined','dynamic_lookup','-iphoneos_version_min','6.0',
        '-install_name','/usr/lib/libSystem.B.dylib',stage/'System.o','-o',stage/'System.dylib')
    run(TOOLS/'arm-apple-darwin11-ld','-arch','armv7','-iphoneos_version_min','6.0','-e','_main',
        stage/'nexus7-mobilefb-probe.c.o',stage/'System.dylib','-o',stage/'nexus7-mobilefb-probe')
    shell={'Label':'org.nexus7.console-shell','ProgramArguments':['/usr/libexec/nexus7-console-shell'],
           'RunAtLoad':True,'KeepAlive':True,'ThrottleInterval':10,'ExitTimeOut':2,'StandardInPath':'/dev/console',
           'StandardOutPath':'/dev/console','StandardErrorPath':'/dev/console','WorkingDirectory':'/var/root'}
    (stage/'org.nexus7.console-shell.plist').write_bytes(plistlib.dumps(shell))
    save('payload.json',{'byte_equality_headers':{str(p.relative_to(ROOT)):sha(p.read_bytes()) for p in
        (ROOT/'tools/payload/nexus7-byte-equality-bench.h',ROOT/'userland/tegra30-gpu/Tegra30ByteEquality.h')},
        'files':{n:sha((stage/n).read_bytes()) for n in
        ('nexus7-console-shell','nexus7-reboot','nexus7-mobilefb-probe','org.nexus7.console-shell.plist')},
        'source_sha256':{n:sha((ROOT/'tools/payload'/n).read_bytes()) for n in
        ('nexus7-init.S','nexus7-console-shell.c','nexus7-console.bashrc','nexus7-reboot.c','nexus7-mobilefb-probe.c')},'link_stub_deployed':False})

def check():
    assert sha((REFERENCE/'kernel.macho').read_bytes())==KERNEL_SHA,'Original iOS6 kernel reference changed'
    evidence=json.loads((REFERENCE/'ios6-console-client-lifecycle-evidence.json').read_text())
    assert evidence['reference']['kernel_sha256']==KERNEL_SHA
    equality=OUT/'byte-equality-test'
    run(os.environ.get('HOST_CXX','clang++'),'-std=c++98','-O2','-g','-Wall','-Wextra','-Werror',
        '-fsanitize=address,undefined',ROOT/'tools/tests/byte-equality.cpp','-o',equality)
    run(equality)
    run(sys.executable,ROOT/'tools/tests/test-mobilefb.py')
    run(sys.executable,ROOT/'tools/tests/test-lcd.py')
    payload()

def build():
    check()
    # Freeze inputs and select the adapter only in an isolated kernel conf.
    # Default legacy display remains available to the concurrent GPU task.
    source=OUT/'source';source.mkdir(exist_ok=True)
    for name in ('xnu','tools'):
        shutil.copytree(ROOT/name,source/name,dirs_exist_ok=True,ignore=shutil.ignore_patterns('__pycache__'))
    conf=source/'xnu/iokit/conf/MASTER.arm.tegra30_nexus7'
    text=conf.read_text().replace('options TEGRA30_LEGACY_DISPLAY','options MOBILE_FRAMEBUFFER')
    assert 'options MOBILE_FRAMEBUFFER' in text and 'options TEGRA30_LEGACY_DISPLAY' not in text
    conf.write_text(text)
    env=dict(os.environ,NEXUS7_OBJROOT=str(OUT/'obj'),NEXUS7_BUILD_ROOT=str(OUT/'kernel'),
             NEXUS7_MIG=str(ROOT/'build/host-mig'),NEXUS7_UART_PHYS='0x70006000')
    with (OUT/'build-console.log').open('w') as log:
        run(source/'tools/build-nexus7.sh',env=env,stdout=log,stderr=subprocess.STDOUT)
    target=OUT/'obj/DEVELOPMENT_ARM_TEGRA30_NEXUS7'
    linked=(target/'link.filelist').read_text()
    for name in ('IOMobileFramebuffer','Tegra30MobileFramebuffer','Tegra30LCD','Tegra30Surface'):
        assert name+'.cpo' in linked,name
    assert not re.search(r'/Tegra30Display\.cpo',linked)
    names=subprocess.check_output([str(TOOLS/'arm-apple-darwin11-nm'),str(target/'mach_kernel.sys')],text=True)
    assert 'IOMobileFramebuffer' in names and 'Tegra30CLCDFramebuffer' in names
    for name in ('IOLCDController','LCDPowerSequence','LCDDiagnostics','Tegra30LCD'):
        imports=subprocess.check_output([str(TOOLS/'arm-apple-darwin11-nm'),'-u',
            str(target/'iokit/DEVELOPMENT'/ (name+'.cpo'))],text=True)
        assert not any(s in imports for s in ('IOSurface','TegraDisplay','GR3D','IOMobileFramebuffer')),name
    shim=OUT/'shim'
    run(ROOT/'tools/build-xnu-shim.sh',env=dict(env,SHIM_PLATFORM='nexus7',SHIM_UART_PHYS='0x70006000',SHIM_OUT=str(shim)))
    run(sys.executable,ROOT/'tools/package-xnu-boot.py','--kernel',target/'mach_kernel','--shim',shim/'xnu-shim.bin',
        '--kernel-uart','UARTA','--memory-mib','512','--bootargs',ARGS,'--out',OUT/'bundle')
    save('build.json',{'passed':True,'hardware_run':False,'kernel_sha256':sha((target/'mach_kernel').read_bytes()),
                      'legacy_display_excluded':True,'lcd_import_isolation':True,'bootargs':ARGS,
                      'reference':{'firmware':'iPad2,5 iOS6.1.3 10B329','kernel_sha256':KERNEL_SHA},
                      'limits':['ARM32 type0 user-client subset; full native layer0 swap only',
                                'CPU BGRA/RGBA to RGB565 conversion; single owned scanout buffer',
                                'single-CPU userland device validation; full SpringBoard ABI not implemented']})
    print('PASS: isolated LCD-backed IOMobileFramebuffer kernel',flush=True)

def catalog_backup(partition,destinations):
    backup=OUT/('catalog-'+str(time.time_ns())+'.hfs');trial=backup.with_suffix('.trial.hfs')
    with partition.open('rb',buffering=0) as disk,backup.open('w+b') as saved,trial.open('w+b') as test:
        disk.seek(1024);header=disk.read(512);assert header[:2] in (b'H+',b'HX')
        block,total=struct.unpack_from('>II',header,40);size=block*total
        ranges=[(0,4096),(size-4096,4096)]
        for fork in (112,192,272,352,432):
            for n in range(8):
                begin,count=struct.unpack_from('>II',header,fork+16+n*8)
                if count:ranges.append((begin*block,count*block))
        assert sum(n for _,n in ranges)<256*1024**2
        for f in (saved,test):f.truncate(size)
        for begin,count in ranges:
            assert 0<=begin<=size-count;disk.seek(begin)
            for f in (saved,test):f.seek(begin)
            # Bound userspace reads over U-Boot UMS, including large catalog
            # extents. Do not run the repair helper after an incomplete backup.
            remaining=count
            while remaining:
                data=disk.read(min(remaining,65536))
                if not data:raise RuntimeError('Incomplete HFS metadata backup')
                for f in (saved,test):f.write(data)
                remaining-=len(data)
        for f in (saved,test):f.flush();os.fsync(f.fileno())
    helper=ROOT/'build/rootfs/hfs-overlay-catalog'
    predicted=subprocess.check_output(list(map(str,[helper,trial,*destinations])))
    repaired=subprocess.check_output(list(map(str,[helper,partition,*destinations])))
    assert predicted==repaired;trial.unlink()
    return {'backup':str(backup),'result':repaired.decode()}

def install():
    payload();stage=OUT/'payload'
    # Retain existing launchd/GPU setup and install only the requested shell,
    # reboot command and manual display workload. Verify every written file.
    with SETUP.ums() as partition:
        vol=lambda *a:SETUP.volume(partition,*a)
        version=plistlib.loads(vol('cat','/System/Library/CoreServices/SystemVersion.plist'))
        assert version['ProductBuildVersion']=='10B329'
        original=vol('cat','/private/etc/launchd.conf')
        line=b'load /System/Library/LaunchDaemons/org.nexus7.console-shell.plist'
        config=original if line in original.splitlines() else original.rstrip(b'\n')+b'\n'+line+b'\n'
        (stage/'launchd.conf').write_bytes(config)
        files=[(stage/'nexus7-console-shell','/usr/libexec/nexus7-console-shell','755'),
               (ROOT/'tools/payload/nexus7-console.bashrc','/usr/libexec/nexus7-console.bashrc','644'),
               (stage/'nexus7-reboot','/sbin/nexus7-reboot','755'),
               (stage/'nexus7-mobilefb-probe','/usr/bin/nexus7-mobilefb-probe','755'),
               (stage/'org.nexus7.console-shell.plist','/System/Library/LaunchDaemons/org.nexus7.console-shell.plist','644'),
               (stage/'launchd.conf','/private/etc/launchd.conf','644')]
        bash=ROOT/'build/rootfs/debug-tools/bin/bash'
        assert bash.is_file(),'Prepare the native iOS6 debug-tools first'
        files.append((bash,'/bin/bash','755'))
        metadata=catalog_backup(partition,[p for _,p,_ in files]);records={}
        backup=OUT/('files-'+str(time.time_ns()));backup.mkdir()
        for source,path,mode in files:
            try:before=vol('cat',path)
            except RuntimeError:before=None
            if before is not None:(backup/path.strip('/').replace('/','_')).write_bytes(before)
            data=source.read_bytes()
            if before!=data:vol('add',source,path)
            vol('chmod',mode,path);vol('chown','0:0',path)
            assert vol('cat',path)==data,path
            records[path]={'sha256':sha(data),'changed':before!=data,'readback_verified':True}
            print('Verified '+path,flush=True)
        save('installed.json',{'files':records,'file_backup':str(backup),'catalog':metadata,
                              'previous_launchd_conf_sha256':sha(original),'other_launchd_commands_preserved':True})

def boot_console(c,kernel_upload=None,payload_upload=None):
    bundle=OUT/'bundle';manifest=json.loads((bundle/'manifest.json').read_text())
    c.connect(True)
    for name,record in manifest['files'].items():
        data=(bundle/name).read_bytes();assert sha(data)==record['sha256'] and len(data)==record['size']
    if payload_upload:payload_upload(c,bundle/'xnu-shim.bin',0x88000000)
    else:U.ensure_upload(c,bundle/'xnu-shim.bin',0x88000000)
    size=kernel_upload(c,bundle/'xnu-kernel',0x92000000) if kernel_upload else U.ensure_upload(c,bundle/'xnu-kernel',0x92000000,'fastboot',force=True)
    dtsize=payload_upload(c,bundle/'xnu-device-tree.adt',0x91000000) if payload_upload else U.ensure_upload(c,bundle/'xnu-device-tree.adt',0x91000000)
    fb=U.framebuffer_arguments(c,manifest);U.set_boot_arguments(c,manifest['bootargs']);U.watchdog_start(c,30)
    c.line(f'go 88000000 92000000 {size:x} 20000000 "${{xnu_args}}" 91000000 {dtsize:x}{fb}')
    data=b'';end=time.monotonic()+180;last=time.monotonic()
    while time.monotonic()<end:
        chunk=c.read(.2);data+=chunk
        if chunk:print(chunk.decode(errors='replace'),end='',flush=True)
        if re.search(rb'panic\(cpu|Fatal exception:|Debugger called:',data):raise RuntimeError('Kernel failed; see serial log')
        if b'shim: jumping to XNU' in data and U.PROMPT.search(data):
            U.watchdog_stop(c)
            raise RuntimeError('Kernel reset to U-Boot before the userland shell; see serial log')
        if SETUP.PROMPT.search(data):
            assert b'[mobilefb] online' in data,'LCD adapter did not match'
            return data
        if time.monotonic()-last>20:c.write(b'\r');last=time.monotonic()
    raise TimeoutError('No serial bash prompt within 180s')

def reboot_console(c):
    c.line('exec /sbin/nexus7-reboot');data=b'';end=time.monotonic()+120
    while time.monotonic()<end:
        chunk=c.read(.2);data+=chunk
        if chunk:print(chunk.decode(errors='replace'),end='',flush=True)
        if U.PROMPT.search(data):
            U.watchdog_stop(c);return data
    raise TimeoutError('Bash reboot command did not return to U-Boot')

def boot():
    with (OUT/'boot-serial.log').open('wb') as log:
        c=RecoveryConsole(PORT,log)
        try:boot_console(c)
        finally:c.close()

def reboot():
    with (OUT/'reboot-serial.log').open('wb') as log:
        c=RecoveryConsole(PORT,log)
        try:
            c.write(b'\r');data=b''
            for _ in range(50):
                data+=c.read(.2)
                if SETUP.PROMPT.search(data):break
            else:raise RuntimeError('Bash is not ready')
            reboot_console(c)
        finally:c.close()
    save('reboot.json',{'passed':True,'from':'serial bash','to':'U-Boot'})

def stop_display_jobs(c):
    # Stock launchd also starts backboardd/SpringBoard. Temporarily stop these
    # display consumers so first/last-client restoration can be observed.
    listing=SETUP.command(c,'ps -ax').replace(b'\r',b'').decode(errors='replace')
    pids=[]
    for line in listing.splitlines():
        m=re.match(r'^\s*(\d+)\s+\S+\s+\S+\s+(\S+)\s*$',line)
        if m and m[2] in ('/usr/libexec/backboardd','/System/Library/CoreServices/SpringBoard.app/SpringBoard'):
            pids.append(int(m[1]))
    for label in ('com.apple.SpringBoard','com.apple.backboardd'):
        SETUP.command(c,'/bin/launchctl unload /System/Library/LaunchDaemons/'+label+'.plist',10)
    listing=SETUP.command(c,'sleep 2; ps -ax',10).replace(b'\r',b'').decode(errors='replace')
    for path in ('/usr/libexec/backboardd','/System/Library/CoreServices/SpringBoard.app/SpringBoard'):
        assert not re.search(r'^\s*\d+\s+\S+\s+\S+\s+'+re.escape(path)+r'\s*$',listing,re.M),'Display job remained running: '+path
    return pids

def test():
    # Separate build/install actions allow the same verified artifacts to be
    # rerun without rebuilding or changing the rootfs again.
    assert (OUT/'build.json').exists() and (OUT/'installed.json').exists()
    if (OUT/'test-serial.log').exists():
        archive=OUT/('attempt-'+str(time.time_ns()));archive.mkdir()
        shutil.copy2(OUT/'test-serial.log',archive/'serial.log')
        if (OUT/'test.json').exists():shutil.copy2(OUT/'test.json',archive/'results.json')
    with (OUT/'test-serial.log').open('wb') as log:
        c=RecoveryConsole(PORT,log)
        try:
            boot_console(c)
            stopped=stop_display_jobs(c)
            result=SETUP.command(c,'printf "BASH_READY=%s\\n" "$BASH_VERSION"; /usr/bin/nexus7-mobilefb-probe',30)
            assert b'BASH_READY=' in result and b'[mobilefb-probe] PASS' in result
            assert result.count(b'console released first-client')==1
            assert result.count(b'console acquired last-client')==1
            assert b'remaining-client-size=00000000' in result and b'result=0' in result
            c.line('exit');respawn=b'';end=time.monotonic()+25
            while time.monotonic()<end:
                respawn+=c.read(.2)
                if SETUP.PROMPT.search(respawn) and b'[nexus7-shell] exec /bin/bash' in respawn:break
            else:raise TimeoutError('launchd did not respawn bash')
            print(respawn.decode(errors='replace'),flush=True)
            reboot_console(c)
            save('test.json',{'passed':True,'hardware_run':True,'native_ios6_framework_swap':True,
                'two_client_console_lifecycle':True,'bash_keepalive_respawn':True,
                'bash_reboot_to_uboot':True,'temporarily_stopped_display_pids':stopped,
                'visual_confirmation':'pending-user','bootargs':ARGS,
                'kernel_sha256':json.loads((OUT/'build.json').read_text())['kernel_sha256'],
                'serial_sha256':sha((OUT/'test-serial.log').read_bytes())})
        except Exception as e:
            save('test.json',{'passed':False,'error':str(e),'serial_log':str(OUT/'test-serial.log')})
            raise
        finally:c.close()

if __name__=='__main__':
    actions={'mobilefb-check':check,'mobilefb-build':build,'mobilefb-install':install,'mobilefb-test':test,
             'mobilefb-boot':boot,'mobilefb-reboot':reboot}
    if len(sys.argv)!=2 or sys.argv[1] not in actions:raise SystemExit('Use tools/run-nexus7.sh mobilefb-*')
    actions[sys.argv[1]]()
