"""Check/build the software key store; provisioning requires an explicit action."""
from pathlib import Path
import argparse
import ctypes
import hashlib
import json
import os
import secrets
import shlex
import stat
import subprocess
import sys
import tempfile
import uuid

ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/'build/keystore'
CRYPTO=ROOT/'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/KeyStoreCrypto'
KEY_PATH='/private/var/db/nexus7-keystore-v1'
SEED_PATH='/private/var/db/nexus7-entropy-v1'
HELPER='/private/var/run/nexus7-keystore-provision'

def run(*args,**kwargs):
    return subprocess.run([str(a) for a in args],check=True,**kwargs)

def digest(data):return hashlib.sha256(data).hexdigest()

def check():
    OUT.mkdir(parents=True,exist_ok=True)
    objects=[];shared=[]
    for name in ('aes_ct','aes_ct_enc','aes_ct_dec'):
        obj=OUT/(name+'.o');objects.append(obj)
        run('clang','-std=c99','-g','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-c',CRYPTO/(name+'.c'),'-o',obj)
        pic=OUT/(name+'-pic.o');shared.append(pic)
        run('clang','-std=c99','-O2','-fPIC','-c',CRYPTO/(name+'.c'),'-o',pic)
    binary=OUT/'tests'
    run('clang++','-std=c++98','-g','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',ROOT/'tools/tests/keystore.cpp',*objects,'-o',binary)
    run(binary)
    library=OUT/'oracle.so'
    run('clang++','-std=c++98','-O2','-shared','-fPIC',ROOT/'tools/tests/keystore-oracle.cpp',*shared,'-o',library)
    from cryptography.hazmat.primitives.keywrap import aes_key_wrap,aes_key_unwrap
    bridge=ctypes.CDLL(str(library));count=0
    for name in ('n7_wrap','n7_unwrap'):
        getattr(bridge,name).argtypes=[ctypes.c_void_p,ctypes.c_uint,ctypes.c_void_p,ctypes.c_uint,ctypes.c_void_p,ctypes.c_uint]
        getattr(bridge,name).restype=ctypes.c_int
    for nk in (16,24,32):
        for size in (16,24,32):
            for _ in range(32):
                key=secrets.token_bytes(nk);plain=secrets.token_bytes(size);expected=aes_key_wrap(key,plain)
                wrapped=ctypes.create_string_buffer(size+8);decoded=ctypes.create_string_buffer(size)
                assert bridge.n7_wrap(key,nk,plain,size,wrapped,size+8) and wrapped.raw==expected
                assert bridge.n7_unwrap(key,nk,expected,len(expected),decoded,size) and decoded.raw==plain
                assert aes_key_unwrap(key,wrapped.raw)==plain;count+=1
    provision_test=OUT/'provision-tests'
    run('clang','-std=c99','-g','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',ROOT/'tools/tests/keystore-provision.c','-o',provision_test)
    run(provision_test)
    (OUT/'checks.json').write_text(json.dumps({'public_known_answers':True,'asan_ubsan':True,'differential_cases':count,'class_and_privilege_boundaries':True,'provisioning_failure_paths':True,'device_accessed':False},indent=2)+'\n')
    print('PASS: independent cryptography/OpenSSL comparison:',count,'cases')

def build():
    OUT.mkdir(parents=True,exist_ok=True)
    sys.path.insert(0,str(ROOT/'tools/gpu'))
    from ui_layout import signed
    support=ROOT/'build/wifi/probe-link-only'
    if not (support/'libSystem.dylib').exists():
        from wifi import probe
        probe()
    source=ROOT/'tools/payload/nexus7-keystore-provision.c';obj=OUT/'provision.o';exe=OUT/'nexus7-keystore-provision'
    run('clang','-target','armv7-apple-ios6.0','-marm','-Os','-ffreestanding','-fno-builtin','-fno-stack-protector','-Wall','-Wextra','-Werror','-c',source,'-o',obj)
    linker=Path(os.environ.get('NEXUS7_DARWIN_LD','/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin/arm-apple-darwin11-ld'))
    run(linker,'-arch','armv7','-dynamic','-e','_main','-ios_version_min','6.0','-L'+str(support),'-lSystem',obj,'-o',exe)
    data,signature=signed(exe.read_bytes(),'org.nexus7.keystore-provision');exe.write_bytes(data)
    (OUT/'provisioner.json').write_text(json.dumps({'sha256':digest(data),'source_sha256':digest(source.read_bytes()),'signature':signature,'device_accessed':False},indent=2)+'\n')
    print('Built key-store provisioner:',exe)

def binary_remote(command):
    # The runner inherits binary stdout; no text decoder or key-bearing argv.
    return run(ROOT/'tools/run-nexus7.sh','gpu-ssh',command,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=45).stdout

def remote_state(usb_ssh,path):
    path=shlex.quote(path)
    state=usb_ssh.run(ROOT,'if test -L '+path+'; then printf LINK; elif test -e '+path+'; then printf PRESENT; else printf ABSENT; fi',capture=True).strip()
    if state not in ('PRESENT','ABSENT'):raise ValueError('Unsafe or unknown provisioning path state')
    return state

def provision():
    sys.path.insert(0,str(ROOT/'tools/gpu'))
    import usb_ssh
    # Authenticate the selected USB device before creating any private material.
    # The firmware has bash but no id executable. EUID is bash's readonly
    # effective-UID variable; the native installer also checks geteuid().
    assert usb_ssh.run(ROOT,'printf "%s" "$EUID"',capture=True).strip()=='0'
    serial=os.environ.get('NEXUS7_SERIAL','015d483b881bee16')
    if not serial.isalnum():raise ValueError('Invalid selected device serial')
    private=OUT/'private';private.mkdir(mode=0o700,parents=True,exist_ok=True)
    if private.is_symlink() or private.stat().st_uid!=os.getuid() or stat.S_IMODE(private.stat().st_mode)!=0o700:raise ValueError('Private key directory must be owned by this user with mode 0700')
    backup=private/(serial+'.bin')
    exists=remote_state(usb_ssh,KEY_PATH)
    seed_exists=remote_state(usb_ssh,SEED_PATH)
    if not backup.exists():
        if exists!='ABSENT':raise ValueError('Existing device keys preserved. Restore the matching private backup before provisioning.')
        data=b'N7KS\x01\0\0\0'+uuid.uuid4().bytes+secrets.token_bytes(192)
        fd=os.open(backup,os.O_WRONLY|os.O_CREAT|os.O_EXCL|os.O_NOFOLLOW,0o600)
        try:
            with os.fdopen(fd,'wb') as stream:stream.write(data);stream.flush();os.fsync(stream.fileno())
        except BaseException:
            backup.unlink();raise
    mode=backup.lstat()
    if not stat.S_ISREG(mode.st_mode) or stat.S_IMODE(mode.st_mode)!=0o600 or mode.st_uid!=os.getuid() or mode.st_nlink!=1:
        raise ValueError('Private backup must be an owned regular file with mode 0600 and one link')
    data=backup.read_bytes()
    if len(data)!=216 or data[:8]!=b'N7KS\x01\0\0\0' or not any(data[8:24]):raise ValueError('Invalid private key-file format')
    classes=[data[24+i*32:24+(i+1)*32] for i in range(6)]
    if any(not any(k) for k in classes) or len(set(classes))!=6:raise ValueError('Invalid independent class keys')
    if exists=='PRESENT':
        if binary_remote('cat '+KEY_PATH)!=data:raise ValueError('Existing device keys differ; they were not modified')
    if exists=='PRESENT' and seed_exists=='PRESENT':
        print('Existing class keys match the private backup; existing entropy seed preserved.');return
    exe=OUT/'nexus7-keystore-provision'
    receipt=OUT/'provisioner.json'
    if not exe.exists() or not receipt.exists() or json.loads(receipt.read_text()).get('source_sha256')!=digest((ROOT/'tools/payload/nexus7-keystore-provision.c').read_bytes()):build()
    helperExists=remote_state(usb_ssh,HELPER)
    if helperExists=='PRESENT':
        if binary_remote('cat '+HELPER)!=exe.read_bytes():raise ValueError('Unexpected existing provisioner; it was not modified')
    else:
        if helperExists!='ABSENT':raise ValueError('Could not verify the helper path is absent')
        usb_ssh.run(ROOT,'test ! -e '+shlex.quote(HELPER)+' && umask 077 && cat > '+shlex.quote(HELPER),stdin_file=exe)
    if binary_remote('cat '+HELPER)!=exe.read_bytes():raise ValueError('Provisioner readback differs')
    try:
        usb_ssh.run(ROOT,'chmod 700 '+HELPER)
        if exists=='ABSENT':usb_ssh.run(ROOT,HELPER+' keys',stdin_file=backup)
        if binary_remote('cat '+KEY_PATH)!=data:raise ValueError('Provisioned key-file readback differs')
        if seed_exists=='ABSENT':
            # A fresh seed on every explicit creation; never restore an old
            # initial seed after the kernel has rotated it. No seed in argv/logs.
            fd,seed_name=tempfile.mkstemp(prefix='entropy-',dir=private)
            seed_file=Path(seed_name)
            try:
                with os.fdopen(fd,'wb') as stream:
                    stream.write(secrets.token_bytes(64));stream.flush();os.fsync(stream.fileno())
                usb_ssh.run(ROOT,HELPER+' entropy',stdin_file=seed_file)
            finally:seed_file.unlink()
        if remote_state(usb_ssh,SEED_PATH)!='PRESENT':raise ValueError('Entropy seed was not installed')
    finally:
        usb_ssh.run(ROOT,'/bin/rm '+HELPER)
    (OUT/'provisioned.json').write_text(json.dumps({'device_serial':serial,'key_file':KEY_PATH,'private_backup_mode':'0600','bytes':len(data),'readback_verified':True,'entropy_file':SEED_PATH,'entropy_created':seed_exists=='ABSENT','seed_rotation_verified':False,'key_material_logged':False},indent=2)+'\n')
    print('Per-device class keys verified; independent entropy seed installed or preserved.')

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action',choices=('keystore-check','keystore-build','keystore-provision'))
    args=parser.parse_args();{'keystore-check':check,'keystore-build':build,'keystore-provision':provision}[args.action]()
