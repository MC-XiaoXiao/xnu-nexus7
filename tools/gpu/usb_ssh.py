"""Temporary, key-only loopback SSH, reached through the selected USB device."""
import contextlib
import datetime
import hashlib
import importlib
import json
import os
from pathlib import Path
import plistlib
import select
import shlex
import socket
import struct
import subprocess
import sys


def sha(data):
    return hashlib.sha256(data).hexdigest()


def output(root):
    path=Path(root)/'build/gpu-analysis/usb-ssh'
    path.mkdir(parents=True,exist_ok=True)
    return path


def device_run(root):
    base=Path(root)/'build/setup-userland'
    for name in ('active-console.json','current-run.json'):
        path=base/name
        if path.exists():
            return json.loads(path.read_text())['directory']
    return None


def install(root):
    root=Path(root).resolve();out=output(root)
    sys.path.insert(0,str(root/'tools'))
    sys.path.insert(0,str(root/'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Analysis'))
    setup=importlib.import_module('setup-userland');mobile=importlib.import_module('mobilefb')
    from apple_graphics import Cache
    from display_sync import CACHE_SHA256
    source=Path(os.environ.get('NEXUS7_SSH_SOURCE',str(root.parent.parent/'Project_5C_6/firmware/usr/local')))
    public=Path(os.environ.get('NEXUS7_SSH_PUBLIC_KEY',str(Path.home()/'.ssh/id_rsa.pub'))).read_bytes().strip()
    if not public.startswith(b'ssh-rsa ') or b'\n' in public:
        raise ValueError('The legacy iOS SSH server needs one RSA public key')
    cache=Cache(root/'build/gpu-analysis/current-userland/dyld_shared_cache_armv7',CACHE_SHA256)
    files=[];report={'installed':False,'serial':setup.U.target_serial(),'listen':'127.0.0.1:22',
        'password_authentication':False,'persistent_launch_service':False,'files':{},'reference_cache':cache.digest}
    for name in ('dropbear','dropbearkey'):
        original=source/('sbin' if name=='dropbear' else 'bin')/name
        destination=out/name
        subprocess.run([str(mobile.TOOLS/'arm-apple-darwin11-lipo'),str(original),'-thin','armv7','-output',str(destination)],check=True)
        data=destination.read_bytes()
        magic,cpu,subtype,kind=struct.unpack_from('<4I',data)
        if (magic,cpu,subtype&0xffffff,kind)!=(0xfeedface,12,9,2):
            raise ValueError('SSH component is not an ARMv7 Mach-O executable')
        names=set(subprocess.check_output([str(mobile.TOOLS/'arm-apple-darwin11-nm'),'-u','-j',str(destination)],text=True).split())
        missing=set(names)
        for index in range(cache.ni):
            va,_,_,po,_=cache.unpack('<QQQII',cache.io+index*32)
            missing-=cache.image(va,cache.string(po))['exports'].keys()
        if missing:raise ValueError('SSH imports absent from actual iOS6 cache: '+', '.join(sorted(missing)))
        member='/usr/libexec/nexus7-'+name
        files.append((destination,member,0o755))
        report['files'][member]={'source':str(original),'source_sha256':sha(original.read_bytes()),
            'installed_sha256':sha(data),'undefined_symbols_available':len(names)}
    with setup.ums() as partition:
        checked=subprocess.run([str(setup.OUT/'reference/hfsprogs/sbin/fsck.hfsplus'),'-fn',str(partition)],capture_output=True)
        (out/'volume-check.log').write_bytes(checked.stdout+checked.stderr)
        if checked.returncode:raise RuntimeError('SSH installation requires a clean device volume')
        directory='/private/var/root/.ssh';keys=directory+'/authorized_keys'
        old=setup.volume(partition,'cat',keys)
        absent=old.strip()==b'No such file or directory'
        if absent:old=b''
        if not absent:(out/'authorized_keys.before').write_bytes(old)
        merged=old
        if public.split()[:2] not in [line.split()[:2] for line in old.splitlines()]:
            merged=old.rstrip()+b'\n'+public+b'\n' if old else public+b'\n'
        keyfile=out/'authorized_keys';keyfile.write_bytes(merged);files.append((keyfile,keys,0o600))
        if b'authorized_keys' not in setup.volume(partition,'ls',directory):
            # mkdir is idempotent in the HFS utility; parent root home exists.
            if b'No such file or directory' in setup.volume(partition,'ls',directory):setup.volume(partition,'mkdir',directory)
        setup.volume(partition,'chmod','700',directory);setup.volume(partition,'chown','0:0',directory)
        previous=mobile.OUT;mobile.OUT=out
        try:report['catalog_backup']=mobile.catalog_backup(partition,[p for _,p,_ in files])
        finally:mobile.OUT=previous
        for path,member,mode in files:
            current=setup.volume(partition,'cat',member)
            if current!=path.read_bytes():setup.volume(partition,'add',path,member)
            setup.volume(partition,'chmod',format(mode,'o'),member);setup.volume(partition,'chown','0:0',member)
            if setup.volume(partition,'cat',member)!=path.read_bytes():raise RuntimeError('SSH file readback failed: '+member)
        report['authorized_key_sha256']=sha(public);report['installed']=True
        (out/'installation.json').write_text(json.dumps(report,indent=2)+'\n')
    print('Installed temporary USB SSH components; start with gpu-ssh-start',flush=True)


def start(root):
    root=Path(root).resolve();sys.path.insert(0,str(root/'tools'))
    setup=importlib.import_module('setup-userland')
    from screen_capture import execute
    out=output(root);log=out/'start.log'
    verify='test -r /private/var/root/.ssh/authorized_keys && printf "N7_USB_SSH_OK\\n"'
    try:
        # Startup may have reached the device before the host connection or
        # console monitor failed. Authenticate before starting another daemon;
        # a matching boot record alone does not establish service readiness.
        result=run(root,verify,capture=True,quiet=True)
    except (subprocess.CalledProcessError,subprocess.TimeoutExpired):
        result=None
    commands=[('if [ ! -s /private/var/db/nexus7-ssh-hostkey ]; then '
        '/usr/libexec/nexus7-dropbearkey -t rsa -f /private/var/db/nexus7-ssh-hostkey; fi; '
        'test -s /private/var/db/nexus7-ssh-hostkey'),
        ('/usr/libexec/nexus7-dropbear -F -E -s -j -k -p 127.0.0.1:22 '
        '-r /private/var/db/nexus7-ssh-hostkey -P /private/var/run/nexus7-ssh.pid '
        '>/private/var/tmp/nexus7-ssh.log 2>&1 &'),
        'sleep 2; cat /private/var/tmp/nexus7-ssh.log; test -s /private/var/run/nexus7-ssh.pid']
    if result is None:
        # Keep each verified UART line short while native UI is drawing.
        data=execute(setup,commands,log)
        if b'Error loading' in data or b'dyld:' in data or b'status=0' not in data:
            raise RuntimeError('SSH startup failed: '+str(log))
        # Actual authentication/command execution is the readiness test.
        result=run(root,verify,capture=True)
    (out/'connection.log').write_text(result)
    report={'connected':True,'device_run':device_run(root),
        'serial':os.environ.get('NEXUS7_SERIAL','015d483b881bee16'),'verified_utc':datetime.datetime.now(datetime.timezone.utc).isoformat()}
    (out/'connection.json').write_text(json.dumps(report,indent=2)+'\n')
    print(result,end='',flush=True)


def available(root):
    record=output(root)/'connection.json'
    if not record.exists():return False
    connection=json.loads(record.read_text());current=device_run(root)
    return (connection.get('connected') and current is not None and
        connection.get('serial')==os.environ.get('NEXUS7_SERIAL','015d483b881bee16') and
        connection.get('device_run')==current)


def run(root,command,capture=False,quiet=False,stdin_file=None):
    out=output(root);serial=os.environ.get('NEXUS7_SERIAL','015d483b881bee16')
    proxy=shlex.join([sys.executable,str(Path(__file__).resolve()),'proxy',serial])
    args=['ssh','-T','-o','BatchMode=yes','-o','ConnectTimeout=12','-o','ConnectionAttempts=1',
        '-o','ServerAliveInterval=5','-o','ServerAliveCountMax=24',
        '-o','StrictHostKeyChecking=accept-new','-o','UserKnownHostsFile='+str(out/'known_hosts'),
        '-o','HostKeyAlias=nexus7-'+serial,'-o','HostKeyAlgorithms=ssh-rsa',
        '-o','PubkeyAcceptedAlgorithms=ssh-rsa','-o','KexAlgorithms=diffie-hellman-group1-sha1',
        '-o','Ciphers=aes128-ctr','-o','MACs=hmac-sha1',
        '-o','IdentitiesOnly=yes','-i',os.environ.get('NEXUS7_SSH_KEY',str(Path.home()/'.ssh/id_rsa')),
        '-o','ProxyCommand='+proxy,'root@'+serial,
        'exec /bin/bash --noprofile --norc -c '+shlex.quote(
            'export PATH=/usr/bin:/bin:/usr/sbin:/sbin:/usr/local/bin; '+command)]
    if os.environ.get('NEXUS7_SSH_VERBOSE')=='1':args.insert(1,'-vvv')
    # The runner feeds its Python entry point through a here-document. Open
    # payload input explicitly so binary uploads never inherit that script's
    # exhausted stdin, and still use the selected USB-only SSH proxy.
    with (Path(stdin_file).open('rb') if stdin_file is not None else contextlib.nullcontext(None)) as source:
        result=subprocess.run(args,check=True,stdin=source,stdout=subprocess.PIPE if capture else None,
            stderr=subprocess.PIPE if quiet else None,text=True,timeout=120)
    return result.stdout if capture else ''


def proxy(serial):
    # Fastboot uses the board's hardware serial; native iOS USB advertises
    # the provisioned MobileGestalt UDID. Resolve that exact board identity.
    os.environ['NEXUS7_SERIAL']=serial
    from firmware_identity import identity,identity_path
    if not identity_path().exists():raise RuntimeError('Selected board identity is missing')
    usb_serial=identity()['USBSerialNumber']
    def receive(connection,count):
        data=b''
        while len(data)<count:
            part=connection.recv(count-len(data))
            if not part:raise RuntimeError('usbmuxd closed its response')
            data+=part
        return data
    def request(connection,message):
        data=plistlib.dumps(dict(message,ClientVersionString='nexus7-ssh',ProgName='nexus7-ssh',kLibUSBMuxVersion=3))
        connection.sendall(struct.pack('<4I',len(data)+16,1,8,1)+data)
        size,version,kind,_=struct.unpack('<4I',receive(connection,16))
        if version!=1 or kind!=8 or not 16<size<=1048576:raise RuntimeError('Invalid usbmuxd response')
        return plistlib.loads(receive(connection,size-16))
    with socket.socket(socket.AF_UNIX) as connection:
        connection.settimeout(12);connection.connect('/var/run/usbmuxd')
        devices=request(connection,{'MessageType':'ListDevices'})['DeviceList']
        matches=[d for d in devices if d['Properties'].get('SerialNumber')==usb_serial and d['Properties'].get('ConnectionType')=='USB']
        if len(matches)!=1:raise RuntimeError('Selected Nexus7 is not uniquely available over USB')
        result=request(connection,{'MessageType':'Connect','DeviceID':matches[0]['DeviceID'],'PortNumber':socket.htons(22)})
        if result.get('Number')!=0:raise RuntimeError('Device USB SSH port 22 is not listening')
        connection.settimeout(None);inputs=[connection,0]
        while inputs:
            ready,_,_=select.select(inputs,[],[])
            if connection in ready:
                data=connection.recv(65536)
                if not data:return
                sys.stdout.buffer.write(data);sys.stdout.buffer.flush()
            if 0 in ready:
                data=os.read(0,65536)
                if data:connection.sendall(data)
                else:inputs.remove(0);connection.shutdown(socket.SHUT_WR)


if __name__=='__main__':
    if len(sys.argv)!=3 or sys.argv[1]!='proxy':raise SystemExit('Internal USB SSH proxy')
    proxy(sys.argv[2])
