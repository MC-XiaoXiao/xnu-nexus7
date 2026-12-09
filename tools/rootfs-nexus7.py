#!/usr/bin/env python3
"""Rootfs preparation and verified U-Boot installation for run-nexus7.sh."""
from pathlib import Path
import argparse, hashlib, importlib, json, mmap, os, re, shutil, struct, subprocess, sys, time, zipfile, zlib
ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/'build/rootfs'
HFS=Path(os.environ.get('NEXUS7_HFSPLUS','/home/xxiao/Projects/Project_5C_6/build/xpwn/hfs/hfsplus'))
DMG=Path(os.environ.get('NEXUS7_DMG','/home/xxiao/Projects/Project_5C_6/build/xpwn/dmg/dmg'))
KEY='b5fae2d8574262151e3f26ef61fa7527df9e8958455b90b4ef76d2a7e21a53944576926a'
KEY_SOURCE='https://theapplewiki.com/wiki/Keys:BrightonMaps_10B329_(iPad2,5)'
PAYLOAD_SOURCES=('nexus7-init.c','nexus7-init.S','nexus7-services.c','nexus7-console-shell.c','nexus7-xpc-activate.c')
RETAINED_SERVICES=('com.apple.notifyd.plist','com.apple.syslogd.plist','com.apple.xpcd.plist')
SIZE=int(os.environ.get('NEXUS7_ROOT_SECTORS',str(61079552-524288)))*512
assert SIZE%4096==0 and 2*1024**3<=SIZE<=(61079552-524288)*512

def run(*args):
    try:return subprocess.check_output([str(x) for x in args],stderr=subprocess.STDOUT)
    except subprocess.CalledProcessError as e:
        sys.stderr.buffer.write(e.output);raise

def digest(path):
    h=hashlib.sha256()
    with Path(path).open('rb') as f:
        for b in iter(lambda:f.read(4*1024**2),b''): h.update(b)
    return h.hexdigest()

def build_payload():
    objects=[]
    for name in PAYLOAD_SOURCES:
        assert Path(name).suffix in ('.c','.S') and (ROOT/'tools/payload'/name).is_file(),name
        target=OUT/(name+'.o');objects.append(target)
        run('clang','-target','armv7-apple-darwin11','-marm','-Os','-ffreestanding','-fno-stack-protector','-fno-builtin','-c',ROOT/'tools/payload'/name,'-o',target)
    tools=Path(os.environ.get('NEXUS7_CCTOOLS','/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))
    for program in ('nexus7-init','nexus7-services','nexus7-console-shell'):
        run(tools/'arm-apple-darwin11-ld','-arch','armv7','-static','-e','_start','-o',OUT/program,
            OUT/(program+'.c.o'),OUT/'nexus7-init.S.o')
    # Link-only export stub: it is never installed on the device. dyld binds
    # these imports to the original firmware's shared-cache libSystem.
    names=('bootstrap_look_up3','printf','sleep','open','dup2','_exit','mach_msg')
    assembly='.syntax unified\n.arm\n.text\n'+''.join('.globl _'+n+'\n_'+n+':\n bx lr\n' for n in names)
    assembly+='\n.globl dyld_stub_binder\ndyld_stub_binder:\n bx lr\n.data\n.align 2\n.globl _bootstrap_port\n_bootstrap_port:\n.long 0\n'
    (OUT/'link-System.S').write_text(assembly)
    run('clang','-target','armv7-apple-ios6.0','-c',OUT/'link-System.S','-o',OUT/'link-System.o')
    run(tools/'arm-apple-darwin11-ld','-arch','armv7','-dylib','-undefined','dynamic_lookup','-iphoneos_version_min','6.0',
        '-install_name','/usr/lib/libSystem.B.dylib',OUT/'link-System.o','-o',OUT/'link-System.dylib')
    run(tools/'arm-apple-darwin11-ld','-arch','armv7','-iphoneos_version_min','6.0','-e','_start',
        OUT/'nexus7-xpc-activate.c.o',OUT/'nexus7-init.S.o',OUT/'link-System.dylib','-o',OUT/'nexus7-xpc-activate')
    (OUT/'fstab').write_text('/dev/disk0s2 / hfs rw 0 1\n')
    import plistlib
    daemon={'Label':'org.nexus7.user-probe','ProgramArguments':['/usr/libexec/nexus7-init'],'RunAtLoad':True,'StandardOutPath':'/dev/console','StandardErrorPath':'/dev/console','LaunchOnlyOnce':True}
    (OUT/'org.nexus7.user-probe.plist').write_bytes(plistlib.dumps(daemon))
    monitor=dict(daemon,Label='org.nexus7.services',ProgramArguments=['/usr/libexec/nexus7-services'])
    (OUT/'org.nexus7.services.plist').write_bytes(plistlib.dumps(monitor))
    commands=['load /System/Library/LaunchDaemons/'+name for name in RETAINED_SERVICES]
    commands+=['start com.apple.'+name for name in ('notifyd','syslogd')]
    activator=dict(daemon,Label='org.nexus7.xpc-activate',ProgramArguments=['/usr/libexec/nexus7-xpc-activate'])
    (OUT/'org.nexus7.xpc-activate.plist').write_bytes(plistlib.dumps(activator))
    commands+=['load /System/Library/LaunchDaemons/'+name for name in
               ('org.nexus7.xpc-activate.plist','org.nexus7.user-probe.plist','org.nexus7.services.plist')]
    if (OUT/'debug-tools.json').exists():
        shell={'Label':'org.nexus7.console-shell',
               'ProgramArguments':['/usr/libexec/nexus7-console-shell'],
               'RunAtLoad':True,'KeepAlive':True,'ThrottleInterval':10,'ExitTimeOut':2,
               'StandardInPath':'/dev/console','StandardOutPath':'/dev/console',
               'StandardErrorPath':'/dev/console','WorkingDirectory':'/var/root'}
        (OUT/'org.nexus7.console-shell.plist').write_bytes(plistlib.dumps(shell))
        commands+=['load /System/Library/LaunchDaemons/org.nexus7.console-shell.plist']
    (OUT/'launchd.conf').write_text('\n'.join(commands)+'\n')

def overlay_files():
    files=[(OUT/'nexus7-init','/usr/libexec/nexus7-init','755'),
            (OUT/'fstab','/private/etc/fstab','644'),
            (OUT/'launchd.conf','/private/etc/launchd.conf','644'),
            (OUT/'org.nexus7.user-probe.plist',
             '/System/Library/LaunchDaemons/org.nexus7.user-probe.plist','644'),
            (OUT/'nexus7-services','/usr/libexec/nexus7-services','755'),
            (OUT/'org.nexus7.services.plist','/System/Library/LaunchDaemons/org.nexus7.services.plist','644'),
            (OUT/'nexus7-xpc-activate','/usr/libexec/nexus7-xpc-activate','755'),
            (OUT/'org.nexus7.xpc-activate.plist','/System/Library/LaunchDaemons/org.nexus7.xpc-activate.plist','644')]
    if (OUT/'debug-tools.json').exists():
        debug=json.loads((OUT/'debug-tools.json').read_text())
        for record in debug['files']:
            source=Path(record['staged'])
            assert digest(source)==record['sha256'],source
            files.append((source,record['destination'],'755'))
        files += [(OUT/'nexus7-console-shell','/usr/libexec/nexus7-console-shell','755'),
                  (ROOT/'tools/payload/nexus7-console.bashrc','/usr/libexec/nexus7-console.bashrc','644'),
                  (OUT/'org.nexus7.console-shell.plist','/System/Library/LaunchDaemons/org.nexus7.console-shell.plist','644'),
                  (ROOT/'tools/payload/nexus7-debug-check.sh','/usr/libexec/nexus7-debug-check','755')]
    return files

def build_debug_tools(source_root):
    """Stage native iOS6 tools; host toolchain binaries never enter the rootfs."""
    source_root=source_root.resolve();stage=OUT/'debug-tools';stage.mkdir(parents=True,exist_ok=True)
    tools=Path(os.environ.get('NEXUS7_CCTOOLS','/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))
    paths=['/bin/'+n for n in ('bash','sh','ls','cat','cp','mkdir','rm','chmod','ps','sleep','stty','date')]
    paths+=['/usr/bin/'+n for n in ('as','nm','otool','strings','strip','lipo','size','ar','ranlib','hexdump','head','tail','grep','sed','find','du','env')]
    paths+=['/usr/sbin/sysctl','/usr/libexec/as/arm/as']
    records=[]
    for path in paths:
        source=source_root/path.lstrip('/');assert source.is_file(),source
        target=stage/path.lstrip('/');target.parent.mkdir(parents=True,exist_ok=True)
        data=source.read_bytes()
        if data[:4]==b'\xca\xfe\xba\xbe':
            run(tools/'arm-apple-darwin11-lipo',source,'-thin','armv7','-output',target)
        else:target.write_bytes(data)
        data=target.read_bytes();assert struct.unpack_from('<III',data)==(0xfeedface,12,9),path
        offset=28;dependencies=[];minimum=None
        for _ in range(struct.unpack_from('<I',data,16)[0]):
            cmd,size=struct.unpack_from('<II',data,offset);assert size>=8 and offset+size<=len(data)
            if cmd in (12,0x80000018,0x8000001f):
                n=offset+struct.unpack_from('<I',data,offset+8)[0]
                dependencies.append(data[n:data.index(0,n,offset+size)].decode())
            if cmd==0x25:minimum=struct.unpack_from('<I',data,offset+8)[0]
            if cmd==0x21:assert struct.unpack_from('<I',data,offset+16)[0]==0,'Encrypted debug tool'
            offset+=size
        assert minimum is None or minimum<=0x60103,(path,minimum)
        records.append({'source':str(source),'source_sha256':digest(source),'staged':str(target),
                        'destination':path,'sha256':digest(target),'bytes':len(data),
                        'minimum_ios':minimum,'dependencies':dependencies})
    record={'source_root':str(source_root),'architecture':'armv7','target_build':'10B329',
            'kind':'native Mach-O cctools and bash','files':records}
    # Cache paths can be scattered through image data, not just its header.
    process=subprocess.Popen([str(HFS),str(OUT/'pristine.hfs'),'cat',
        '/System/Library/Caches/com.apple.dyld/dyld_shared_cache_armv7'],stdout=subprocess.PIPE,stderr=subprocess.DEVNULL)
    try:
        cache=bytearray(process.stdout.read(32768));offset,count=struct.unpack_from('<II',cache,24)
        assert 0<count<4096 and offset+count*32<1024**2
        while len(cache)<offset+count*32:
            chunk=process.stdout.read(offset+count*32-len(cache));assert chunk;cache.extend(chunk)
        paths=[struct.unpack_from('<I',cache,offset+i*32+24)[0] for i in range(count)]
        limit=max(paths)+1024;assert limit<512*1024**2
        while len(cache)<limit:
            chunk=process.stdout.read(min(4*1024**2,limit-len(cache)));assert chunk;cache.extend(chunk)
        images={cache[n:cache.index(0,n)].decode() for n in paths}
    finally:process.terminate();process.wait();process.stdout.close()
    dependencies=sorted({d for r in records for d in r['dependencies']})
    assert not set(dependencies)-images,sorted(set(dependencies)-images)
    record['cache_dependency_check']={'images':count,'dependencies':dependencies,'verified':True}
    (OUT/'debug-tools.json').write_text(json.dumps(record,indent=2)+'\n')
    print(f'Staged {len(records)} native ARMv7 debug files ({sum(r["bytes"] for r in records)} bytes)',flush=True)

def prepare(ipsw):
    OUT.mkdir(parents=True,exist_ok=True)
    ipsw=ipsw.resolve()
    with zipfile.ZipFile(ipsw) as z:
        manifest=__import__('plistlib').loads(z.read('BuildManifest.plist'))
        assert manifest['ProductBuildVersion']=='10B329'
        assert manifest['SupportedProductTypes']==['iPad2,5']
        members={i['Manifest']['OS']['Info']['Path'] for i in manifest['BuildIdentities']}
        assert members=={'048-2615-005.dmg'}
        member=members.pop()
    provenance_source={'ipsw_sha256':digest(ipsw),'rootfs_member':member,'product':'iPad2,5','build':'10B329'}
    pristine=OUT/'pristine.hfs'
    provenance=OUT/'pristine.json'
    cached=json.loads(provenance.read_text()) if provenance.exists() else {}
    if not (pristine.exists() and all(cached.get(k)==v for k,v in provenance_source.items()) and
            digest(pristine)==cached.get('sha256')):
        with zipfile.ZipFile(ipsw) as z:
            with z.open(member) as src, (OUT/'encrypted.dmg').open('wb') as dest:
                shutil.copyfileobj(src,dest)
        with (OUT/'extract.log').open('wb') as log:
            subprocess.run([str(DMG),'extract',str(OUT/'encrypted.dmg'),str(pristine),'-k',KEY],stdout=log,stderr=subprocess.STDOUT,check=True)
        provenance.write_text(json.dumps(dict(provenance_source,sha256=digest(pristine)),indent=2)+'\n')
        (OUT/'encrypted.dmg').unlink()
    image=OUT/'nexus7-root.hfs'
    shutil.copyfile(pristine,image)
    def hfs(*args): return run(HFS,image,*args)
    firmware_images={}
    for path in ('/sbin/launchd','/usr/lib/dyld','/usr/sbin/notifyd','/usr/sbin/syslogd','/usr/libexec/xpcd'):
        target=OUT/(Path(path).name+'.ipad25')
        hfs('extract',path,target)
        data=target.read_bytes()
        magic,cpu,subtype=struct.unpack_from('<III',data)
        assert (magic,cpu,subtype)==(0xfeedface,12,9),f'{path}: requires ARMv7 firmware'
        firmware_images[path]={'bytes':len(data),'cpu_type':cpu,'cpu_subtype':subtype,'sha256':digest(target)}
    # xpwn edits are offline, without journal transactions. Disable replay of
    # the old restore-image journal before touching the catalog or bitmap.
    with image.open('r+b') as f:
        for pos in (1024,image.stat().st_size-1024):
            f.seek(pos);header=bytearray(f.read(512));assert header[:2] in (b'H+',b'HX')
            attrs=struct.unpack_from('>I',header,4)[0]
            struct.pack_into('>I',header,4,(attrs&~(0x2000|0x8000))|0x100)
            struct.pack_into('>I',header,12,0)
            f.seek(pos);f.write(header)
    listing=hfs('ls','/System/Library/LaunchDaemons').decode(errors='replace')
    names=[line.rsplit(None,1)[-1] for line in listing.splitlines() if re.match(r'^\d+\s',line) and line.endswith('.plist')]
    keep=set(RETAINED_SERVICES)
    assert len(names)>100
    assert keep<=set(names),keep-set(names)
    disabled=OUT/'disabled-launchdaemons';disabled.mkdir(exist_ok=True)
    for name in names:
        if name not in keep:
            hfs('extract','/System/Library/LaunchDaemons/'+name,disabled/name)
            hfs('rm','/System/Library/LaunchDaemons/'+name)
    # Retain the reserved journal catalog records but release their unused data.
    (OUT/'empty').write_bytes(b'')
    hfs('add',OUT/'empty','/.journal')
    hfs('grow',str(SIZE))
    xpwn=HFS.parents[1]
    includes=Path(os.environ.get('NEXUS7_XPWN_INCLUDES','/home/xxiao/Projects/Project_5C_6/third_party/xpwn/includes'))
    run('cc','-I',includes,ROOT/'tools/hfs-label.c','-o',OUT/'hfs-label',xpwn/'hfs/libhfs.a',xpwn/'dmg/libdmg.a',xpwn/'hfs/libhfs.a',xpwn/'common/libcommon.a','-lcrypto','-lz')
    run(OUT/'hfs-label',image,'System')
    assert 'LABEL="System"' in run('blkid','-p',image).decode()
    build_payload()
    checked=set()
    for source,path,mode in overlay_files():
        for parent in reversed(Path(path).parents):
            directory=str(parent)
            if directory in checked:continue
            checked.add(directory)
            if b'No such file or directory' in hfs('ls',directory):
                hfs('mkdir',directory);hfs('chmod','755',directory);hfs('chown','0:0',directory)
        hfs('add',source,path)
        hfs('chmod',mode,path);hfs('chown','0:0',path)
    fstab=(OUT/'fstab').read_text()
    launchd_conf=(OUT/'launchd.conf').read_text()
    remaining=hfs('ls','/System/Library/LaunchDaemons').decode(errors='replace')
    remaining_names={line.rsplit(None,1)[-1] for line in remaining.splitlines() if line.endswith('.plist')}
    expected=keep|{Path(path).name for _,path,_ in overlay_files() if path.startswith('/System/Library/LaunchDaemons/')}
    assert remaining_names==expected,remaining_names
    assert hfs('cat','/private/etc/fstab').decode()==fstab
    assert hfs('cat','/private/etc/launchd.conf').decode()==launchd_conf
    assert hfs('cat','/usr/libexec/nexus7-init')==(OUT/'nexus7-init').read_bytes()
    with image.open('rb') as f:
        f.seek(1024);hdr=f.read(512)
    block,total,free=struct.unpack_from('>III',hdr,40)
    assert block*total==SIZE and free>100000
    bitmap=b''
    with image.open('rb') as f:
        for n in range(8):
            begin,count=struct.unpack_from('>II',hdr,128+n*8)
            if count:
                f.seek(begin*block);bitmap+=f.read(count*block)
    assert len(bitmap)*8>=total,'Unexpected allocation-map overflow extents'
    used=sum(byte.bit_count() for byte in bitmap[:total//8])
    if total%8:used+=(bitmap[total//8]>>(8-total%8)).bit_count()
    assert total-used==free,'HFS free-block count differs from allocation bitmap' 
    extents=[];allocated_hash=hashlib.sha256()
    with image.open('rb') as f:
        pos=0
        while pos<SIZE:
            try:start=os.lseek(f.fileno(),pos,os.SEEK_DATA)
            except OSError as e:
                if e.errno==6:break
                raise
            end=min(SIZE,os.lseek(f.fileno(),start,os.SEEK_HOLE))
            assert start%4096==end%4096==0
            extents.append([start,end-start]);f.seek(start)
            for offset in range(start,end,4*1024**2):allocated_hash.update(f.read(min(4*1024**2,end-offset)))
            pos=end
    record={'volume_name':'System','allocated_extents':extents,'allocated_sha256':allocated_hash.hexdigest(),'allocated_bytes':sum(n for _,n in extents),'ipsw' :str(ipsw),**provenance_source,'key_source':KEY_SOURCE,'image_bytes':image.stat().st_size,'sha256':digest(image),'fstab':fstab,'retained_services':sorted(keep),'removed_services':sorted(set(names)-keep),'free_bytes':block*free,'init':'/usr/libexec/nexus7-init','payload_sources':list(PAYLOAD_SOURCES)}
    record['firmware_images']=firmware_images
    record['launchd_config']=launchd_conf
    (OUT/'manifest.json').write_text(json.dumps(record,indent=2)+'\n')
    print(json.dumps({k:v for k,v in record.items() if k!='removed_services'},indent=2),flush=True)

def install(device,port):
    # Only accept a newly enumerated U-Boot gadget, never a host disk.
    name=Path(device).name
    assert re.fullmatch(r'sd[a-z]+',name), 'UMS must expose a whole SCSI disk'
    sysdev=Path('/sys/class/block')/name
    u=importlib.import_module('uboot-xnu')
    if not sysdev.exists():
        u=importlib.import_module('uboot-xnu')
        with (OUT/'ums.log').open('ab') as log:
            c=u.Console(port,log)
            try:
                c.connect();c.checked('usb reset');c.checked('usb stop')
                c.line('ums 0 mmc 0')
                deadline=time.monotonic()+15
                while not sysdev.exists() and time.monotonic()<deadline:c.read(0.2)
            finally:c.close()
        assert sysdev.exists(),'UMS did not enumerate'
    assert (sysdev/'device/model').read_text().strip()=='UMS disk 0'
    assert 'usb' in str(sysdev.resolve())
    if sysdev not in u.ums_disks():
        raise RuntimeError('UMS device does not belong to Nexus7 '+u.target_serial())
    assert int((sysdev/'size').read_text())==61079552
    for entry in Path('/proc/self/mountinfo').read_text().splitlines():
        assert not re.search(r'/dev/'+re.escape(name)+r'(?:\d+)?(?: |$)',entry),'UMS device is mounted'
    fd=os.open(device,os.O_RDWR|os.O_EXCL)
    try:
        old=os.pread(fd,512,0);assert old[510:]==b'\x55\xaa'
        entries=[old[446+i*16:462+i*16] for i in range(4)]
        start,count=struct.unpack_from('<II',entries[1],8)
        assert struct.unpack_from('<II',entries[0],8)==(2048,522240)
        assert start==524288 and entries[1][4] in (0x83,0xaf)
        assert entries[2]==entries[3]==bytes(16),'Unexpected extra partitions'
        backup=OUT/'backup';backup.mkdir(exist_ok=True)
        if entries[1][4]==0x83:
            assert count==2621440
            bfile=backup/'pmOS-root.img'
            if not (backup/'pmOS-root.sha256').exists():
                h=hashlib.sha256()
                with bfile.open('wb') as f:
                    for pos in range(0,count*512,4*1024**2):
                        b=os.pread(fd,min(4*1024**2,count*512-pos),start*512+pos)
                        assert len(b)==min(4*1024**2,count*512-pos)
                        f.write(b);h.update(b)
                    f.flush();os.fsync(f.fileno())
                (backup/'pmOS-root.sha256').write_text(h.hexdigest()+'  pmOS-root.img\n')
            assert bfile.stat().st_size==count*512
            assert digest(bfile)==(backup/'pmOS-root.sha256').read_text().split()[0]
            (backup/'mbr.bin').write_bytes(old)
        else:
            assert 2621440<=count<=61079552-start and (backup/'mbr.bin').exists()
        image=OUT/'nexus7-root.hfs'; manifest=json.loads((OUT/'manifest.json').read_text())
        assert image.stat().st_size==SIZE and digest(image)==manifest['sha256']
        changed=bytearray(old);changed[466]=0xaf;struct.pack_into('<I',changed,474,SIZE//512)
        assert changed[:462]==old[:462] and changed[478:]==old[478:]
        # HFS free space need not be zeroed. Program all allocated host-image
        # extents, including the allocation bitmap and alternate volume header.
        # This keeps a 28.9 GiB volume sparse and avoids a full-device zero pass.
        extents=manifest['allocated_extents']
        written=0
        with image.open('rb') as f:
            for begin,length in extents:
                f.seek(begin)
                for pos in range(begin,begin+length,4*1024**2):
                    b=f.read(min(4*1024**2,begin+length-pos));assert b
                    if os.pread(fd,len(b),start*512+pos)!=b:
                        assert os.pwrite(fd,b,start*512+pos)==len(b)
                    written+=len(b)
                    if written//(256*1024**2)!=(written-len(b))//(256*1024**2):
                        print(f'UMS allocated image programmed {written}/{manifest["allocated_bytes"]}',flush=True)
        os.fsync(fd)
        # O_DIRECT bypasses the Linux block cache: verify bytes from eMMC.
        h=hashlib.sha256();verified=0
        direct=os.open(device,os.O_RDONLY|os.O_DIRECT)
        try:
            with mmap.mmap(-1,4*1024**2) as buf:
                for begin,length in extents:
                    for pos in range(begin,begin+length,4*1024**2):
                        n=min(len(buf),begin+length-pos)
                        view=memoryview(buf)[:n]
                        try:
                            assert os.preadv(direct,[view],start*512+pos)==n
                            h.update(view)
                        finally:view.release()
                        verified+=n
                        if verified//(256*1024**2)!=(verified-n)//(256*1024**2):
                            print(f'UMS direct readback {verified}/{manifest["allocated_bytes"]}',flush=True)
        finally:os.close(direct)
        assert h.hexdigest()==manifest['allocated_sha256'],'Device allocated extents differ from image'
        assert os.pwrite(fd,changed,0)==512;os.fsync(fd)
        assert os.pread(fd,512,0)==changed
        header=os.pread(fd,512,start*512+1024)
        block,total=struct.unpack_from('>II',header,40)
        assert block*total==SIZE, 'HFS capacity does not match partition capacity'
        (OUT/'installed.json').write_text(json.dumps({'device':device,'start_sector':start,'sectors':SIZE//512,'type':'0xAF','volume_name':'System','filesystem_bytes':SIZE,'allocated_bytes_verified':verified,'allocated_sha256':h.hexdigest(),'image_sha256':manifest['sha256'],'ipsw_sha256':manifest['ipsw_sha256'],'product':manifest['product'],'build':manifest['build'],'readback_verified':True,'readback_method':'O_DIRECT SHA-256 of all image data extents; free-space holes omitted','boot_partition_preserved':True},indent=2)+'\n')
    finally:os.close(fd)
    u=importlib.import_module('uboot-xnu')
    with (OUT/'ums.log').open('ab') as log:
        c=u.Console(port,log)
        try:
            c.connect(True)
            print(c.command('part list mmc 0').decode(errors='replace'))
            for sector,data in [(0,changed),(start+2,header)]:
                c.checked(f'mmc read 90000000 {sector:x} 1')
                c.checked(f'crc32 -v 90000000 200 {zlib.crc32(data):08x}')
        finally:c.close()

def install_fastboot(port):
    # Update only an already verified System partition. Initial partitioning
    # and the old-root backup remain the UMS installer's responsibility.
    previous=json.loads((OUT/'installed.json').read_text())
    manifest=json.loads((OUT/'manifest.json').read_text())
    start=524288
    assert previous['readback_verified'] and previous['start_sector']==start
    assert previous['sectors']==SIZE//512 and manifest['image_bytes']==SIZE
    image=OUT/'nexus7-root.hfs';assert digest(image)==manifest['sha256']
    mbr=bytearray((OUT/'backup/mbr.bin').read_bytes())
    mbr[466]=0xaf;struct.pack_into('<I',mbr,474,SIZE//512)
    u=importlib.import_module('uboot-xnu');verified=0;chunk=OUT/'flash-chunk.bin'
    with (OUT/'fastboot-flash.log').open('ab') as log:
        c=u.Console(port,log)
        try:
            c.connect(True);u.watchdog_stop(c)
            c.checked('mmc dev 0 0')
            c.checked('mmc read 92000000 0 1')
            c.checked(f'crc32 -v 92000000 200 {zlib.crc32(mbr):08x}')
            info=c.command('mmc info').decode(errors='replace')
            assert '29.1 GiB' in info and 'MMC' in info,info
            with image.open('rb') as f:
                for begin,length in manifest['allocated_extents']:
                    for pos in range(begin,begin+length,16*1024**2):
                        n=min(16*1024**2,begin+length-pos)
                        assert pos%512==n%512==0 and pos+n<=SIZE
                        f.seek(pos);data=f.read(n);assert len(data)==n
                        sector=start+pos//512;count=n//512;crc=zlib.crc32(data)
                        c.checked(f'mmc read 92000000 {sector:x} {count:x}',60)
                        try:c.checked(f'crc32 -v 92000000 {n:x} {crc:08x}')
                        except RuntimeError:
                            chunk.write_bytes(data)
                            u.ensure_upload(c,chunk,0x92000000,'fastboot',True)
                            c.checked(f'mmc write 92000000 {sector:x} {count:x}',60)
                            c.checked(f'mmc read 92000000 {sector:x} {count:x}',60)
                            c.checked(f'crc32 -v 92000000 {n:x} {crc:08x}')
                        verified+=n
                        print(f'Fastboot/MMC verified {verified}/{manifest["allocated_bytes"]}',flush=True)
            c.checked('mmc read 92000000 0 1')
            c.checked(f'crc32 -v 92000000 200 {zlib.crc32(mbr):08x}')
            for key in ('file_update','file_update_pending','base_image_sha256'):previous.pop(key,None)
            previous.update(image_sha256=manifest['sha256'],allocated_sha256=manifest['allocated_sha256'],
                ipsw_sha256=manifest['ipsw_sha256'],product=manifest['product'],build=manifest['build'],
                allocated_bytes_verified=verified,readback_method='U-Boot MMC physical readback CRC32 for each <=16 MiB image data extent; host image SHA-256 verified',device='mmc 0 via fastboot RAM staging')
            (OUT/'installed.json').write_text(json.dumps(previous,indent=2)+'\n')
        finally:c.close();chunk.unlink(missing_ok=True)

def update_files(port):
    # A stopped device exports its existing HFS+ partition through U-Boot UMS.
    # xpwn edits ordinary files directly, without a privileged host mount or
    # rewriting/scanning the 29 GiB partition image. Never run on a mounted disk.
    previous=json.loads((OUT/'installed.json').read_text())
    manifest=json.loads((OUT/'manifest.json').read_text())
    assert previous['readback_verified'] and previous['product']=='iPad2,5'
    assert previous['ipsw_sha256']==manifest['ipsw_sha256']
    build_payload()
    xpwn=HFS.parents[1]
    includes=Path(os.environ.get('NEXUS7_XPWN_INCLUDES','/home/xxiao/Projects/Project_5C_6/third_party/xpwn/includes'))
    run('cc','-Wall','-Wextra','-Werror','-I',includes,ROOT/'tools/hfs-overlay-catalog.c','-o',OUT/'hfs-overlay-catalog',
        xpwn/'hfs/libhfs.a',xpwn/'dmg/libdmg.a',xpwn/'hfs/libhfs.a',xpwn/'common/libcommon.a','-lcrypto','-lz')
    u=importlib.import_module('uboot-xnu')
    with (OUT/'update-ums.log').open('ab') as log:
        c=u.Console(port,log);in_ums=False
        try:
            c.connect(True);u.watchdog_stop(c)
            # A watchdog warm reset can leave the OTG PHY in its old role.
            # Match the successful fastboot host start/stop recovery sequence.
            c.checked('usb reset');c.checked('usb stop')
            c.checked('mmc rescan');c.line('ums 0 mmc 0');in_ums=True
            deadline=time.monotonic()+45
            ready=False
            for attempt in range(3):
                window=min(deadline,time.monotonic()+15)
                while time.monotonic()<window:
                    matches=u.ums_disks()
                    if len(matches)==1:
                        sysdev=matches[0];device=Path('/dev')/sysdev.name
                        partition=Path(str(device)+'2')
                        if partition.exists() and os.access(partition,os.R_OK|os.W_OK):
                            ready=True;break
                    c.read(0.2)
                if ready:break
                if attempt<2:
                    c.write(b'\x03');c.wait_prompt();in_ums=False
                    c.line('ums 0 mmc 0');in_ums=True
            assert ready,'Nexus7 UMS partition not ready'
            assert int((sysdev/'size').read_text())==61079552
            assert not re.search(r'/dev/'+re.escape(sysdev.name)+r'(?:\d+)?(?: |$)',
                                 Path('/proc/self/mountinfo').read_text()),'UMS is mounted'
            with device.open('rb') as f:mbr=f.read(512)
            assert mbr[510:]==b'\x55\xaa' and mbr[466]==0xaf
            start,count=struct.unpack_from('<II',mbr,470)
            assert start==524288 and count==SIZE//512
            assert int((Path('/sys/class/block')/partition.name/'start').read_text())==start
            def volume(*args):return run(HFS,partition,*args)
            import plistlib
            version=plistlib.loads(volume('cat','/System/Library/CoreServices/SystemVersion.plist'))
            assert version['ProductBuildVersion']=='10B329' and version['ProductVersion']=='6.1.3'
            native_images={}
            for path,record in manifest['firmware_images'].items():
                assert hashlib.sha256(volume('cat',path)).hexdigest()==record['sha256'],path
                native_images[path]={'sha256':record['sha256'],'readback_verified':True}
            native_plists={}
            for name in RETAINED_SERVICES:
                path='/System/Library/LaunchDaemons/'+name
                expected=hashlib.sha256(run(HFS,OUT/'pristine.hfs','cat',path)).hexdigest()
                assert hashlib.sha256(volume('cat',path)).hexdigest()==expected,path
                native_plists[path]={'sha256':expected,'readback_verified':True}
            # Preserve metadata before reconciling a stale next-CNID after
            # watchdog reset. Try the exact repair on a sparse metadata clone
            # first; no firmware data or whole-partition image is copied.
            backups=OUT/'catalog-backups';backups.mkdir(exist_ok=True)
            backup=backups/(str(time.time_ns())+'.hfs');trial=backup.with_suffix('.trial.hfs')
            with partition.open('rb') as disk,backup.open('w+b') as saved,trial.open('w+b') as test:
                disk.seek(1024);header=disk.read(512);assert header[:2] in (b'H+',b'HX')
                block,total=struct.unpack_from('>II',header,40);assert block*total==SIZE
                ranges=[(0,4096),(SIZE-4096,4096)]
                for fork in (112,192,272,352,432):
                    for n in range(8):
                        begin,count=struct.unpack_from('>II',header,fork+16+n*8)
                        if count:ranges.append((begin*block,count*block))
                assert sum(n for _,n in ranges)<256*1024**2
                for f in (saved,test):f.truncate(SIZE)
                for begin,count in ranges:
                    assert 0<=begin<=SIZE-count;disk.seek(begin);data=disk.read(count);assert len(data)==count
                    for f in (saved,test):f.seek(begin);f.write(data)
            destinations=[path for _,path,_ in overlay_files()]
            predicted=run(OUT/'hfs-overlay-catalog',trial,*destinations)
            repaired=run(OUT/'hfs-overlay-catalog',partition,*destinations)
            assert predicted==repaired,'Catalog changed between offline trial and update'
            trial.unlink();print(repaired.decode(),end='',flush=True)
            # Clear stale overlay verification before the first write.
            previous.pop('file_update',None)
            previous['file_update_pending']=True
            (OUT/'installed.json').write_text(json.dumps(previous,indent=2)+'\n')
            updated={};checked_directories=set();created_directories=[]
            for source,path,mode in overlay_files():
                for parent in reversed(Path(path).parents):
                    directory=str(parent)
                    if directory in checked_directories:continue
                    checked_directories.add(directory)
                    if b'No such file or directory' in volume('ls',directory):
                        volume('mkdir',directory);volume('chmod','755',directory);volume('chown','0:0',directory)
                        assert b'No such file or directory' not in volume('ls',directory),directory
                        created_directories.append(directory)

                content=source.read_bytes();expected=hashlib.sha256(content).hexdigest()
                try:unchanged=hashlib.sha256(volume('cat',path)).hexdigest()==expected
                except subprocess.CalledProcessError:unchanged=False
                if not unchanged:
                    add_output=volume('add',source,path)
                    if add_output:print('HFS add '+path+': '+repr(add_output),flush=True)
                volume('chmod',mode,path);volume('chown','0:0',path)
                os.sync()
                readback=volume('cat',path)
                if hashlib.sha256(readback).hexdigest()!=expected:
                    print('Overlay readback failed: '+path,flush=True)
                assert hashlib.sha256(readback).hexdigest()==expected,(path,len(content),len(readback),readback[:80],hashlib.sha256(readback).hexdigest(),expected)
                updated[path]={'source':str(source),'sha256':expected,'bytes':len(content),'mode':mode,
                               'changed':not unchanged,'readback_verified':True}
                print(('Verified' if unchanged else 'Updated and verified')+' '+path,flush=True)
            with device.open('rb') as f:assert f.read(512)==mbr,'Partition table changed'
            previous['base_image_sha256']=previous.pop('image_sha256',previous.get('base_image_sha256'))
            previous.pop('file_update_pending',None)
            previous['file_update']={'payload_source_sha256':{name:digest(ROOT/'tools/payload'/name) for name in PAYLOAD_SOURCES},'method':'UMS offline HFS+ ordinary-file update',
                'files':updated,'catalog_metadata_backup':str(backup),'catalog_reconciliation':repaired.decode(),'created_directories':created_directories,'native_firmware_images':native_images,'native_service_plists':native_plists,
                'readback_verified':True,'partition_table_preserved':True}
            (OUT/'installed.json').write_text(json.dumps(previous,indent=2)+'\n')
        finally:
            try:
                if in_ums:c.write(b'\x03');c.wait_prompt()
            finally:c.close()

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('action',choices=['prepare','install','install-fastboot','update','debug-tools'])
    p.add_argument('--debug-tools-root',type=Path,default=Path(os.environ.get('NEXUS7_DEBUG_TOOLS_ROOT','/home/xxiao/Projects/Project_5C_6/firmware')))
    p.add_argument('--ipsw',type=Path,default=ROOT.parent/'firmwares/iPad2,5_6.1.3_10B329_Restore.ipsw')
    p.add_argument('--ums-device',default='/dev/sda')
    p.add_argument('--port',default=os.environ.get('NEXUS7_PORT','/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A5069RR4-if00-port0'))
    a=p.parse_args()
    if a.action=='prepare':prepare(a.ipsw)
    elif a.action=='install-fastboot':install_fastboot(a.port)
    elif a.action=='update':update_files(a.port)
    elif a.action=='debug-tools':build_debug_tools(a.debug_tools_root);update_files(a.port)
    else:install(a.ums_device,a.port)
if __name__=='__main__':main()
