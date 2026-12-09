"""Build/install the narrow native Linen layout adaptation via run-nexus7.sh."""
import datetime
import hashlib
import importlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys

LIBRARY = '/usr/lib/nexus7-ui-layout.dylib'
ORIGINALS = {
    '/Applications/Setup.app/Setup': '46f8e007c9d3ad7c0128f3d975b2dd0b3fb73a75321a257fdda501654c4080eb',
    '/System/Library/CoreServices/SpringBoard.app/SpringBoard': '9ef37904533a8ee7e986418c192ad6bcfef1659f9ffaefc9173da805666a7b44',
}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def commands(data):
    magic, cpu, subtype, kind, count, size, flags = struct.unpack_from('<7I', data)
    if magic != 0xfeedface or cpu != 12 or subtype & 0xffffff != 9:
        raise ValueError('Expected the selected ARMv7 Mach-O')
    pos = 28
    result = []
    for _ in range(count):
        command, length = struct.unpack_from('<II', data, pos)
        if length < 8 or pos+length > 28+size:
            raise ValueError('Invalid Mach-O load command')
        result.append((command, pos, length))
        pos += length
    if pos != 28+size:
        raise ValueError('Invalid Mach-O command table')
    return result


def add_command(data, command):
    existing = commands(data)
    end = 28+struct.unpack_from('<I', data, 20)[0]
    limits = []
    for cmd, pos, _ in existing:
        if cmd != 1:
            continue
        count = struct.unpack_from('<I', data, pos+48)[0]
        for index in range(count):
            at = pos+56+68*index
            offset, flags = struct.unpack_from('<I12xI', data, at+40)
            if offset and flags & 0xff not in (1, 12):
                limits.append(offset)
    if not limits or end+len(command) > min(limits) or any(data[end:end+len(command)]):
        raise ValueError('No verified zero header padding for the dependency')
    data[end:end+len(command)] = command
    struct.pack_into('<II', data, 16, len(existing)+1, end-28+len(command))


def signed(data, identifier, entitlements=None):
    """Ad-hoc SHA1 CodeDirectory; retain original entitlement/special blobs.

    Optional entitlements replace slot 5 for newly built diagnostic clients.
    All original executable section bytes keep their offsets. CMS signatures
    are replaced, never represented as valid Apple signatures after a patch.
    """
    data = bytearray(data)
    signature = next((p for c,p,n in commands(data) if c == 0x1d), None)
    blobs, old_special = {}, {}
    if signature is not None:
        sigoff, capacity = struct.unpack_from('<II', data, signature+8)
        magic, length, count = struct.unpack_from('>III', data, sigoff)
        if magic != 0xfade0cc0 or length > capacity:
            raise ValueError('Invalid original embedded signature')
        for index in range(count):
            slot, offset = struct.unpack_from('>II', data, sigoff+12+8*index)
            size = struct.unpack_from('>I', data, sigoff+offset+4)[0]
            value = bytes(data[sigoff+offset:sigoff+offset+size])
            if slot == 0:
                _,_,_,_,hoff,ioff,nspecial,_,_ = struct.unpack_from('>9I', value)
                hsize, htype = value[36:38]
                if hsize != 20 or htype != 1:
                    raise ValueError('Expected original 10B329 SHA1 signature')
                old_special = {n:value[hoff-20*n:hoff-20*(n-1)] for n in range(1,nspecial+1)}
                identifier = value[ioff:value.index(0,ioff)].decode()
            elif 0 < slot < 0x1000:
                blobs[slot] = value
    else:
        # Reserve a load command before hashing the library header.
        add_command(data, struct.pack('<4I',0x1d,16,0,0))
        signature = next(p for c,p,n in commands(data) if c == 0x1d)
        sigoff = (len(data)+15)&~15
        data.extend(b'\0'*(sigoff-len(data)))
        capacity = None
    if entitlements is not None:
        import plistlib
        payload = plistlib.dumps(entitlements, fmt=plistlib.FMT_XML, sort_keys=True)
        blobs[5] = struct.pack('>II',0xfade7171,8+len(payload))+payload
    code_slots = (sigoff+4095)//4096
    special_slots = max([0,*old_special,*blobs])
    identity = identifier.encode()+b'\0'
    identoff = 48
    hoff = identoff+len(identity)+20*special_slots
    csize = hoff+20*code_slots
    cd = bytearray(struct.pack('>9I4BII',0xfade0c02,csize,0x20100,2,hoff,identoff,
                               special_slots,code_slots,sigoff,20,1,0,12,0,0)+identity)
    for n in range(special_slots,0,-1):
        cd.extend(hashlib.sha1(blobs[n]).digest() if n in blobs else old_special.get(n,b'\0'*20))
    # The final signature command and LINKEDIT sizes are part of page zero.
    total = 12+8*(len(blobs)+1)+csize+sum(map(len,blobs.values()))
    used = (total+15)&~15
    if capacity is not None and used > capacity:
        raise ValueError('Ad-hoc signature exceeds the original reserved space')
    if capacity is None:
        capacity = used
        for cmd,pos,n in commands(data):
            if cmd == 1 and data[pos+8:pos+24].rstrip(b'\0') == b'__LINKEDIT':
                offset = struct.unpack_from('<I',data,pos+32)[0]
                struct.pack_into('<I',data,pos+28,(sigoff+capacity-offset+4095)&~4095)
                struct.pack_into('<I',data,pos+36,sigoff+capacity-offset)
    struct.pack_into('<II',data,signature+8,sigoff,capacity)
    for offset in range(0,sigoff,4096):
        cd.extend(hashlib.sha1(data[offset:min(offset+4096,sigoff)]).digest())
    ordered = {0:bytes(cd),**blobs}
    header = 12+8*len(ordered)
    superblob = bytearray(struct.pack('>III',0xfade0cc0,total,len(ordered)))
    offset = header
    for slot,value in ordered.items():
        superblob.extend(struct.pack('>II',slot,offset));offset += len(value)
    for value in ordered.values():superblob.extend(value)
    data[sigoff:sigoff+capacity] = superblob+b'\0'*(capacity-len(superblob))
    # Independently read each emitted code-slot hash from the signature bytes.
    actual = data[sigoff+header:sigoff+header+csize]
    for n in range(code_slots):
        if actual[hoff+20*n:hoff+20*(n+1)] != hashlib.sha1(data[4096*n:min(4096*(n+1),sigoff)]).digest():
            raise ValueError('Emitted CodeDirectory page hash mismatch')
    return bytes(data), {'ad_hoc':True,'Apple_CMS_signature_preserved':False,
                        'entitlements_preserved':entitlements is None and 5 in blobs,
                        'entitlements_provided':entitlements is not None,'code_pages_verified':code_slots}


def build(root):
    root = Path(root).resolve()
    sys.path.insert(0,str(root/'tools'))
    setup = importlib.import_module('setup-userland')
    out = root/'build/gpu-device/ui-layout'
    out.mkdir(parents=True,exist_ok=True)
    source = root/'tools/payload/nexus7-ui-layout.c'
    subprocess.run(['clang','-target','armv7-apple-ios6.0','-marm','-Os','-fPIC',
        '-ffreestanding','-fno-builtin','-fno-stack-protector','-Wall','-Wextra','-Werror',
        '-c',str(source),'-o',str(out/'layout.o')],check=True)
    cctools = Path(os.environ.get('NEXUS7_CCTOOLS','/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))
    stub = out/'link-only'
    stub.mkdir(exist_ok=True)
    groups = {'System':['_strcmp','_getprogname','_fopen','_fprintf','_fclose','dyld_stub_binder'],
        'objc':['_objc_getClass','_sel_registerName','_class_getClassMethod',
        '_class_getInstanceMethod','_object_getClass','_method_getImplementation',
        '_method_getTypeEncoding','_method_setImplementation','_class_addMethod',
        '_objc_setAssociatedObject','_objc_getAssociatedObject','_objc_msgSend','_objc_msgSend_stret']}
    for name,names in groups.items():
        (stub/(name+'.S')).write_text('.syntax unified\n.arm\n.text\n'+''.join('.globl '+n+'\n'+n+':\n bx lr\n' for n in names))
        subprocess.run(['clang','-target','armv7-apple-ios6.0','-c',str(stub/(name+'.S')),'-o',str(stub/(name+'.o'))],check=True)
        install_name = '/usr/lib/libSystem.B.dylib' if name == 'System' else '/usr/lib/libobjc.A.dylib'
        subprocess.run([str(cctools/'arm-apple-darwin11-ld'),'-arch','armv7','-dylib',
            '-iphoneos_version_min','6.0','-undefined','dynamic_lookup','-install_name',install_name,
            str(stub/(name+'.o')),'-o',str(stub/(name+'.dylib'))],check=True)
    binary = out/'nexus7-ui-layout.dylib'
    subprocess.run([str(cctools/'arm-apple-darwin11-ld'),'-arch','armv7','-dylib','-headerpad','0x100',
        '-iphoneos_version_min','6.0','-undefined','dynamic_lookup','-install_name',LIBRARY,
        '-current_version','1.0.0','-compatibility_version','1.0.0',
        str(out/'layout.o'),str(stub/'System.dylib'),str(stub/'objc.dylib'),'-o',str(binary)],check=True)
    data, signature = signed(binary.read_bytes(),'org.nexus7.ui-layout')
    binary.write_bytes(data)
    records = {LIBRARY:{'source':str(binary),'sha256':digest(data),'signature':signature}}
    for path,expected in ORIGINALS.items():
        original = setup.volume(setup.PRISTINE,'cat',path)
        if digest(original) != expected:
            raise ValueError('Unexpected original firmware executable: '+path)
        data = bytearray(original)
        name = LIBRARY.encode()+b'\0'
        size = (24+len(name)+3)&~3
        # A weak dependency permits recovery by removing the adaptation;
        # original code/section addresses are never moved or overwritten.
        add_command(data,struct.pack('<6I',0x80000018,size,24,0,0x10000,0x10000)+name+b'\0'*(size-24-len(name)))
        data,signature = signed(data,Path(path).name)
        target = out/Path(path).name
        target.write_bytes(data)
        records[path] = {'source':str(target),'original_sha256':expected,'sha256':digest(data),'signature':signature}
    report = {'source_sha256':digest(source.read_bytes()),'files':records,'native_execution_verified':False,
              'purpose':'Resize only original full-page Linen image views to their parent bounds; UIKit performs aspect-fill rendering'}
    (out/'build.json').write_text(json.dumps(report,indent=2)+'\n')
    print('Built native background layout adaptation:',out,flush=True)
    return report


def install(root):
    root = Path(root).resolve()
    sys.path.insert(0,str(root/'tools'))
    setup = importlib.import_module('setup-userland')
    report = json.loads((root/'build/gpu-device/ui-layout/build.json').read_text())
    if report['source_sha256'] != digest((root/'tools/payload/nexus7-ui-layout.c').read_bytes()):
        raise RuntimeError('UI layout source changed after building')
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ')
    out = root/'build/gpu-device'/('ui-layout-install-'+stamp)
    out.mkdir(mode=0o700)
    result = {'complete':False,'files':{},'build':str(root/'build/gpu-device/ui-layout/build.json')}
    with setup.ums() as partition:
        checked = subprocess.run([str(setup.OUT/'reference/hfsprogs/sbin/fsck.hfsplus'),'-fn',str(partition)],capture_output=True)
        (out/'volume-check.log').write_bytes(checked.stdout+checked.stderr)
        if checked.returncode:raise RuntimeError('Native volume must be clean before UI layout installation')
        pending = []
        for path,record in report['files'].items():
            data = Path(record['source']).read_bytes()
            if digest(data) != record['sha256']:raise RuntimeError('UI layout artifact changed: '+path)
            # hfsplus's cat reports a missing file on stdout with status0.
            # Establish existence from the directory, rather than backing
            # that error string up as if it were an original library.
            listing = setup.volume(partition,'ls',str(Path(path).parent)).decode(errors='replace')
            present = any(line.split() and line.split()[-1] == Path(path).name
                          for line in listing.splitlines())
            if not present and path != LIBRARY:
                raise RuntimeError('Missing native executable: '+path)
            before = setup.volume(partition,'cat',path) if present else None
            if path in ORIGINALS and digest(before) not in (ORIGINALS[path],record['sha256']):
                raise RuntimeError('Native executable has unrelated modifications: '+path)
            backup = out/(Path(path).name+'.before')
            if before is not None:backup.write_bytes(before)
            result['files'][path] = {'original_sha256':digest(before) if before is not None else None,
                'backup':str(backup) if before is not None else None,'installed_sha256':record['sha256']}
            pending.append((path,record,data))
        mobile = importlib.import_module('mobilefb')
        previous = mobile.OUT;mobile.OUT = out
        try:result['catalog'] = mobile.catalog_backup(partition,list(report['files']))
        finally:mobile.OUT = previous
        setup.save(out/'results.json',result)
        for path,record,data in pending:
            setup.volume(partition,'add',record['source'],path)
            setup.volume(partition,'chmod','755',path)
            setup.volume(partition,'chown','0:0',path)
            if setup.volume(partition,'cat',path) != data:
                raise RuntimeError('UI layout full-file readback mismatch: '+path)
            result['files'][path]['readback_verified'] = True
            setup.save(out/'results.json',result)
        result['complete'] = True
        setup.save(out/'results.json',result)
    print('Installed and fully read back native background adaptation:',out,flush=True)
