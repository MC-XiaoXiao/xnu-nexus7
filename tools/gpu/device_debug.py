"""Explicit hardware actions, called only by the single Nexus7 runner."""
import datetime
import hashlib
import importlib
import json
import mmap
import os
from pathlib import Path
import plistlib
import re
import struct
import subprocess
import sys
import tarfile
import time
import zlib


def sha(data):
    return hashlib.sha256(data).hexdigest()


def save(path, value):
    path.write_text(json.dumps(value, indent=2) + '\n')


def uboot_console(root, command):
    """One checked bootloader command through the same public runner."""
    if not command or len(command)>512 or any(c in command for c in ('\r','\n','\0','&','|')):
        raise ValueError('Expected one U-Boot command, at most512 characters')
    root=Path(root).resolve();sys.path.insert(0,str(root/'tools'))
    setup=importlib.import_module('setup-userland')
    if (setup.OUT/'active-console.json').exists():
        raise RuntimeError('U-Boot console requires the native console to have stopped')
    directory=root/'build/gpu-device'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ-uboot-console')
    directory.mkdir();report={'command':command,'completed':False}
    save(directory/'result.json',report)
    with (directory/'serial.log').open('wb') as log:
        console=setup.Console(setup.PORT,log)
        try:
            banner=console.connect(interrupt=True)
            if not setup.U.PROMPT.search(banner):raise RuntimeError('No U-Boot prompt')
            setup.U.watchdog_stop(console)
            data=console.command('if '+command+'; then echo N7_UBOOT_CONSOLE_OK; else echo N7_UBOOT_CONSOLE_FAILED; fi')
            report.update(completed=b'\nN7_UBOOT_CONSOLE_OK\r' in data or b'\nN7_UBOOT_CONSOLE_OK\n' in data,output=data.decode(errors='replace'))
            save(directory/'result.json',report)
        finally:console.close()
    print('U-Boot console record: '+str(directory/'result.json'),flush=True)
    print(report['output'],end='',flush=True)
    if not report['completed']:raise RuntimeError('U-Boot command failed; see saved record')
    return report


def inspect_board_power(root):
    """Read board straps, clock sources, fuses and selected PMIC registers."""
    root=Path(root).resolve();sys.path.insert(0,str(root/'tools'))
    setup=importlib.import_module('setup-userland')
    directory=root/'build/gpu-device'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ-board-power')
    directory.mkdir();report={'complete':False,'device_files_modified':False,'voltage_or_clock_writes':False}
    with (directory/'serial.log').open('wb') as log:
        console=setup.Console(setup.PORT,log)
        try:
            console.connect(interrupt=True);setup.U.watchdog_stop(console)
            report['version']=console.command('version').decode(errors='replace')
            report['bind_help']=console.command('help bind').decode(errors='replace')
            report['dm_help']=console.command('help dm').decode(errors='replace')
            report['fdt_help']=console.command('help fdt').decode(errors='replace')
            report['fdt_control_address']=console.command('printenv fdtcontroladdr').decode(errors='replace')
            report['device_tree_inventory']=console.command('dm tree').decode(errors='replace')
            def word(address):
                data=console.command('md.l %x 1'%address)
                found=re.search(rb'(?m)^%08x: ([0-9a-fA-F]{8})(?: |\r?$)'%address,data)
                if not found:raise RuntimeError('Missing register readback at %08x'%address)
                return int(found[1],16)
            addresses={'gpio_k_cnf':0x6000d208,'gpio_k_oe':0x6000d218,'gpio_k_in':0x6000d238,
                'oscillator':0x60006050,'pll_cpu':0x600060e0,'cpu_policy':0x60006368,
                'cpu_divider':0x6000636c,'cpu_cluster':0x6000702c,'gpu0_source':0x60006158,
                'gpu1_source':0x600063b0,'pll_memory':0x60006090,'memory_source':0x6000619c,
                'fuse_sku':0x7000f910,'fuse_speedo':0x7000f914,'fuse_package':0x7000f9fc,
                'drive_at5':0x70000880,'chip_revision':0x70000804}
            registers={name:word(address)for name,address in addresses.items()}
            report['registers']=registers
            if registers['gpio_k_cnf']&12!=12 or registers['gpio_k_oe']&12:
                raise RuntimeError('Board PMIC/MODEM straps are not configured as GPIO inputs')
            identity=(registers['gpio_k_in']>>2)&3
            if identity==3:raise RuntimeError('Unsupported PMIC/MODEM strap combination')
            # PK2 is MODEM_ID and PK3 is PMIC_ID. Preserve their board meaning.
            model='tps65911' if registers['gpio_k_in']&8 else 'max77663'
            report.update(pmic=model,project='PM269' if model=='tps65911' else 'tilapia' if identity&1 else 'E1565')
            old=console.command('i2c dev');match=re.search(rb'Current bus is (\d+)',old)
            previous=int(match[1]) if match else None
            buses=console.command('i2c bus');report['i2c_buses']=buses.decode(errors='replace')
            bus=re.search(rb'Bus\s+(\d+):\s+[^\r\n]*7000d000',buses)
            if not bus:raise RuntimeError('Power I2C controller is unavailable')
            power_bus=int(bus[1])
            try:
                selected=console.command('i2c dev %d'%power_bus)
                if b'not found' in selected or b'Failure' in selected:raise RuntimeError('Power I2C bus is unavailable')
                def read8(slave,register,count):
                    data=console.command('i2c md %x %x %x'%(slave,register,count))
                    found=re.search(rb'(?m)^%04x:((?: [0-9a-fA-F]{2}){%d})(?: |\r?$)'%(register,count),data)
                    if not found:raise RuntimeError('Missing PMIC register readback')
                    return list(bytes.fromhex(found[1].decode()))
                if model=='tps65911':
                    report['pmic_registers']={'vddctrl_sr_op':read8(0x2d,0x27,3),'core_vout3':read8(0x60,3,1)}
                else:
                    report['pmic_registers']={'identity':read8(0x3c,0x5c,2),'cpu_core':read8(0x3c,0x16,2)}
            finally:
                if previous is not None and previous!=power_bus:console.command('i2c dev %d'%previous)
            report['complete']=True;save(directory/'inspection.json',report)
        except Exception as error:
            report['error']=str(error);save(directory/'inspection.json',report);raise
        finally:console.close()
    print('Board power/clock readback: '+str(directory/'inspection.json'),flush=True)
    print(json.dumps(report,indent=2),flush=True)
    return report


def disable_uboot_cache(console,root):
    """Use verified existing U-Boot functions when CMD_CACHE is not built."""
    root=Path(root).resolve()
    reference=root.parent/'u-boot-build-grouper/u-boot.before-usb-fix'
    binary=reference.read_bytes()
    if sha(binary)!='3c7168a674c293c076b4b4418934ef974e0ff7e84ee23a4b79b21594b0671f61':
        raise RuntimeError('U-Boot cache reference digest changed')
    if binary[:7]!=b'\x7fELF\x01\x01\x01':
        raise RuntimeError('Cache probe requires its ARM32 little-endian ELF reference')
    table=struct.unpack_from('<I',binary,32)[0]
    stride,count=struct.unpack_from('<HH',binary,46)
    sections=[struct.unpack_from('<10I',binary,table+i*stride) for i in range(count)]
    names=subprocess.check_output(['llvm-nm','-n',str(reference)],text=True)
    symbols={match[3]:int(match[1],16) for match in re.finditer(r'^([0-9a-fA-F]+) ([A-Za-z]) (\S+)$',names,re.M)}
    version=console.command('version')
    info=console.command('bdinfo')
    relocation=re.search(rb'reloc off\s*=\s*(0x[0-9a-fA-F]+)',info)
    base=re.search(rb'relocaddr\s*=\s*(0x[0-9a-fA-F]+)',info)
    if b'nexus7-console' not in version or not relocation or not base:
        raise RuntimeError('Cache probe requires the known Nexus7 U-Boot layout')
    delta=int(relocation[1],16)
    functions={}
    # These ARM functions precede the modified USB driver. Verify every byte
    # of the public routines and cache_disable before calling any of them.
    for name,length in (('dcache_status',12),('dcache_disable',8),
                        ('dcache_enable',132),('cache_disable',64),
                        ('invalidate_icache_all',24)):
        address=symbols[name]
        section=next((s for s in sections if s[1]==1 and s[3]<=address and address+length<=s[3]+s[5]),None)
        if section is None:raise RuntimeError('Cache routine is outside reference text')
        expected=binary[section[4]+address-section[3]:section[4]+address-section[3]+length]
        live=address+delta
        if not int(base[1],16)<=live<live+length<=int(base[1],16)+1024*1024:
            raise RuntimeError('Relocated cache routine is outside U-Boot text')
        output=console.command(f'md.l {live:x} {length//4:x}')
        words={}
        for match in re.finditer(rb'(?m)^([0-9a-fA-F]{8}):((?: [0-9a-fA-F]{8}){1,4})',output):
            for i,word in enumerate(match[2].split()):words[int(match[1],16)+4*i]=int(word,16)
        actual=b''.join(struct.pack('<I',words[live+i]) for i in range(0,length,4))
        if actual!=expected:raise RuntimeError('Live U-Boot cache function differs from its reference: '+name)
        functions[name]=live
    record={'functions':functions,'reference':str(reference),'reference_sha256':sha(binary),
            'device_files_modified':False,'kernel_flashed':False,'restored':False}
    directory=root/'build/gpu-device'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ-cache-probe')
    directory.mkdir();record['report']=str(directory/'results.json')
    def status():
        output=console.command(f'go {functions["dcache_status"]:x}')
        result=re.search(rb'Application terminated, rc = 0x([0-9a-fA-F]+)',output)
        if not result or int(result[1],16) not in (0,1):raise RuntimeError('U-Boot data cache status was not returned')
        return int(result[1],16)
    record['initial_on']=bool(status());save(Path(record['report']),record)
    if record['initial_on']:
        console.command(f'go {functions["dcache_disable"]:x}')
        if status()!=0:raise RuntimeError('U-Boot cache disable did not take effect')
    record['disabled']=True;save(Path(record['report']),record)
    print('U-Boot data cache disabled via byte-verified native functions',flush=True)
    return record


def restore_uboot_cache(console,record):
    if record['initial_on']:
        console.command(f'go {record["functions"]["dcache_enable"]:x}')
        output=console.command(f'go {record["functions"]["dcache_status"]:x}')
        if not re.search(rb'Application terminated, rc = 0x0*1\b',output):
            raise RuntimeError('Original U-Boot cache state was not restored')
    record['restored']=True;save(Path(record['report']),record)


def fix_uboot_reset(root):
    """Apply the reviewed USB bus-reset source fix through volatile words."""
    root=Path(root).resolve();sys.path.insert(0,str(root/'tools'))
    setup=importlib.import_module('setup-userland')
    directory=root/'build/gpu-device'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ-usb-reset-fix')
    directory.mkdir()
    report={'applied':False,'bootloader_flashed':False,'device_files_modified':False}
    save(directory/'results.json',report)
    with (directory/'serial.log').open('wb') as log:
        console=setup.Console(setup.PORT,log);cache=None;changed=False;speed_changed=False;pci_changed=False
        try:
            console.connect(interrupt=True);setup.U.watchdog_stop(console)
            cache=disable_uboot_cache(console,root)
            delta=cache['functions']['dcache_status']-0x801127e8
            address=0x80158e7c+delta;scratch=0x85001000
            def read_words(address,count):
                output=console.command(f'md.l {address:x} {count:x}');words={}
                for m in re.finditer(rb'(?m)^([0-9a-fA-F]{8}):((?: [0-9a-fA-F]{8}){1,4})',output):
                    for i,w in enumerate(m[2].split()):words[int(m[1],16)+4*i]=int(w,16)
                return [words[address+4*i] for i in range(count)]
            previous=read_words(address,3)
            original=[0xebffff8c,0xe3160004]
            if previous[:2] not in (original,[0xe51ff004,scratch]) or previous[2]!=0x0a000015:
                raise RuntimeError('USB reset hook differs from the reviewed image')
            reference=Path(cache['reference']).read_bytes()
            table=struct.unpack_from('<I',reference,32)[0]
            stride,count=struct.unpack_from('<HH',reference,46)
            sections=[struct.unpack_from('<10I',reference,table+i*stride) for i in range(count)]
            section=next(s for s in sections if s[1]==1 and s[3]<=0x80158cb4< s[3]+s[5])
            start=section[4]+0x80158cb4-section[3]
            # Verify all stop_activity instructions. Its final word is the
            # relocated controller literal, which differs after USBADRA grew.
            expected=reference[start:start+184]
            actual=struct.pack('<46I',*read_words(0x80158cb4+delta,46))
            if actual!=expected:raise RuntimeError('Live stop_activity instructions differ from reference')
            info=console.command('bdinfo');reserved=info.split(b'reserved.count =',1)
            ranges=re.findall(rb'\[(0x[0-9a-fA-F]+)-(0x[0-9a-fA-F]+)\]',reserved[1]) if len(reserved)==2 else []
            if not ranges or any(scratch<=int(last,16) and int(first,16)<scratch+8192 for first,last in ranges):
                raise RuntimeError('USB reset stub overlaps reserved RAM')
            obj=directory/'reset.o';image=directory/'reset.bin'
            subprocess.run(['clang','--target=armv7-none-eabi','-marm',
                f'-DUSB_STOP_ACTIVITY={0x80158cb4+delta}',f'-DUSB_RESET_RETURN={address+8}',
                '-c',str(root/'tools/payload/nexus7-uboot-usb-reset.S'),'-o',str(obj)],check=True)
            subprocess.run(['ld.lld','-Ttext=0x85001000','--entry=_start','--oformat=binary',str(obj),'-o',str(image)],check=True)
            stub=image.read_bytes()
            if len(stub)>256 or len(stub)%4:raise RuntimeError('Invalid USB reset stub size')
            words=list(struct.unpack('<'+'I'*(len(stub)//4),stub))
            for i,word in enumerate(words):console.checked(f'mw.l {scratch+4*i:x} {word:x} 1')
            if read_words(scratch,len(words))!=words:raise RuntimeError('USB reset stub readback differs')
            console.checked(f'mw.l {scratch+256:x} 0 1')
            changed=True
            console.checked(f'mw.l {address+4:x} {scratch:x} 1')
            console.checked(f'mw.l {address:x} e51ff004 1')
            if read_words(address,2)!=[0xe51ff004,scratch]:raise RuntimeError('USB reset hook readback differs')
            full_speed=os.environ.get('NEXUS7_UBOOT_FORCE_FULL_SPEED','0')
            if full_speed not in ('0','1'):raise ValueError('NEXUS7_UBOOT_FORCE_FULL_SPEED must be0 or1')
            if full_speed=='1':
                speed_address=0x80158e14+delta;speed_scratch=0x85002000
                speed_original=[0xe3e03000,0xe58430e0]
                pci_address=0x80158e90+delta
                pci_words=read_words(pci_address-8,4)
                if pci_words not in ([0xe5953084,0xf57ff05f,0xe2033406,0xe3530301],
                                     [0xe5953084,0xf57ff05f,0xe3a03000,0xe3530301]):
                    raise RuntimeError('USB port speed selection differs from the reviewed image')
                if read_words(speed_address,3) not in ([*speed_original,0xe5943000],
                        [0xe51ff004,speed_scratch,0xe5943000]):
                    raise RuntimeError('USB pullup speed hook differs from the reviewed image')
                speed_obj=directory/'speed.o';speed_image=directory/'speed.bin'
                subprocess.run(['clang','--target=armv7-none-eabi','-marm',
                    f'-DUSB_SPEED_RETURN={speed_address+8}','-c',
                    str(root/'tools/payload/nexus7-uboot-usb-full-speed.S'),'-o',str(speed_obj)],check=True)
                subprocess.run(['ld.lld','-Ttext=0x85002000','--entry=_start',
                    '--oformat=binary',str(speed_obj),'-o',str(speed_image)],check=True)
                speed_data=speed_image.read_bytes()
                if len(speed_data)>128 or len(speed_data)%4:raise RuntimeError('Invalid USB speed stub size')
                speed_words=list(struct.unpack('<'+'I'*(len(speed_data)//4),speed_data))
                for i,word in enumerate(speed_words):console.checked(f'mw.l {speed_scratch+4*i:x} {word:x} 1')
                if read_words(speed_scratch,len(speed_words))!=speed_words:raise RuntimeError('USB speed stub readback differs')
                speed_changed=True
                console.checked(f'mw.l {speed_address+4:x} {speed_scratch:x} 1')
                console.checked(f'mw.l {speed_address:x} e51ff004 1')
                if read_words(speed_address,2)!=[0xe51ff004,speed_scratch]:raise RuntimeError('USB speed hook readback differs')
                # While PFSC is forced, select full-speed descriptors even
                # if the controller's PSPD status still reports high speed.
                pci_changed=True
                console.checked(f'mw.l {pci_address:x} e3a03000 1')
                if read_words(pci_address,1)!=[0xe3a03000]:raise RuntimeError('USB descriptor speed readback differs')
                report['force_full_speed']=True
                report['full_speed_descriptors']=True
            console.command(f'go {cache["functions"]["invalidate_icache_all"]:x}')
            report.update(applied=True,address=hex(address),counter=hex(scratch+256),
                          stub_sha256=sha(stub),cache_record=cache['report'])
            save(directory/'results.json',report)
        except Exception as error:
            report['error']=str(error);save(directory/'results.json',report)
            if speed_changed or pci_changed:
                console.checked(f'mw.l {pci_address:x} e2033406 1')
            if speed_changed:
                for i,word in enumerate(speed_original):console.checked(f'mw.l {speed_address+4*i:x} {word:x} 1')
            if changed:
                for i,word in enumerate(original):console.checked(f'mw.l {address+4*i:x} {word:x} 1')
                console.command(f'go {cache["functions"]["invalidate_icache_all"]:x}')
            raise
        finally:
            try:
                if cache:restore_uboot_cache(console,cache)
            finally:console.close()
    print('USB bus-reset recovery source fix applied in RAM:',directory,flush=True)
    return report


def fix_uboot_bot(root):
    """Apply the matching source fix in RAM, with an observable recovery count."""
    root=Path(root).resolve()
    sys.path.insert(0,str(root/'tools'))
    setup=importlib.import_module('setup-userland')
    directory=root/'build/gpu-device'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ-bot-recovery-fix')
    directory.mkdir()
    report={'applied':False,'bootloader_flashed':False,'device_files_modified':False,
            'scope':'RAM-only mirror of fsg_main_thread returning0 on rejected CBW (-EINVAL); reset restores the installed image.'}
    save(directory/'results.json',report)
    with (directory/'serial.log').open('wb') as log:
        console=setup.Console(setup.PORT,log)
        cache=None;changed=False;read_changed=False
        try:
            console.connect(interrupt=True)
            setup.U.watchdog_stop(console)
            cache=disable_uboot_cache(console,root)
            delta=cache['functions']['dcache_status']-0x801127e8
            def read_words(address,count):
                output=console.command(f'md.l {address:x} {count:x}')
                words={}
                for match in re.finditer(rb'(?m)^([0-9a-fA-F]{8}):((?: [0-9a-fA-F]{8}){1,4})',output):
                    for i,word in enumerate(match[2].split()):words[int(match[1],16)+4*i]=int(word,16)
                return [words[address+4*i] for i in range(count)]
            guards=((0x80156768,[0xe92d4df0,0xe59f3f74,0xe24dd030,0xe5934000]),
                    (0x801569d4,[0xe28dd030,0xe8bd8df0]),
                    (0x80156b08,[0xe3a03000,0xe5853004]))
            for address,expected in guards:
                if read_words(address+delta,len(expected))!=expected:
                    raise RuntimeError('Live U-Boot BOT error path differs from the reviewed reference')
            previous=read_words(0x80156b10+delta,2)
            if previous not in ([0xe3e00015,0xeaffffae],[0xe51ff004,0x85000000]):
                raise RuntimeError('Live U-Boot BOT return differs from the original or owned RAM fix')
            small_reads=os.environ.get('NEXUS7_UMS_SMALL_READS','0')
            if small_reads not in ('0','1'):raise ValueError('NEXUS7_UMS_SMALL_READS must be0 or1')
            if small_reads=='1':
                read_original=read_words(0x80155e28+delta,3)
                if read_original not in ([0xe35a0802,0x31a0800a,0x23a08802],
                                         [0xe35a0901,0x31a0800a,0x23a08901]):
                    raise RuntimeError('Live U-Boot READ chunk selection differs from the reference')
            # The current gd layout was already verified above. This scratch
            # page is below every reserved region and outside U-Boot/FB data.
            info=console.command('bdinfo')
            reserved=info.split(b'reserved.count =',1)
            ranges=re.findall(rb'\[(0x[0-9a-fA-F]+)-(0x[0-9a-fA-F]+)\]',reserved[1]) if len(reserved)==2 else []
            scratch=0x85000000
            if not ranges or any(scratch<=int(last,16) and int(first,16)<scratch+4096 for first,last in ranges):
                raise RuntimeError('BOT recovery stub overlaps U-Boot reserved RAM')
            source=root/'tools/payload/nexus7-uboot-bot-recovery.S'
            obj=directory/'recovery-stub.o';image=directory/'recovery-stub.bin'
            subprocess.run(['clang','--target=armv7-none-eabi','-marm',
                f'-DBOT_RETURN={0x801569d4+delta}', '-c',str(source),'-o',str(obj)],check=True)
            subprocess.run(['ld.lld','-Ttext=0x85000000','--entry=_start',
                '--oformat=binary',str(obj),'-o',str(image)],check=True)
            stub=image.read_bytes()
            if len(stub)>256:raise RuntimeError('BOT stub overlaps its diagnostic data')
            # Apply the small RAM stub as console words; diagnostic firmware
            # transfers remain USB-only even when USB upload is failing.
            if len(stub)%4:raise RuntimeError('Unaligned BOT stub size')
            for i,word in enumerate(struct.unpack('<'+'I'*(len(stub)//4),stub)):
                console.checked(f'mw.l {scratch+4*i:x} {word:x} 1')
            console.checked(f'crc32 -v {scratch:x} {len(stub):x} {zlib.crc32(stub)&0xffffffff:08x}')
            console.checked(f'mw.l {scratch+256:x} 0 a')
            address=0x80156b10+delta
            # LDR pc,[pc,#-4] + literal redirects only this reviewed return.
            changed=True
            console.checked(f'mw.l {address+4:x} {scratch:x} 1')
            console.checked(f'mw.l {address:x} e51ff004 1')
            if read_words(address,2)!=[0xe51ff004,scratch]:raise RuntimeError('BOT fix readback differs')
            if small_reads=='1':
                read_changed=True
                console.checked(f'mw.l {0x80155e28+delta:x} e35a0901 1')
                console.checked(f'mw.l {0x80155e30+delta:x} 23a08901 1')
                if read_words(0x80155e28+delta,3)!=[0xe35a0901,0x31a0800a,0x23a08901]:
                    raise RuntimeError('Single-descriptor READ chunk readback differs')
                report['read_chunk_bytes']=16384
            console.command(f'go {cache["functions"]["invalidate_icache_all"]:x}')
            report.update(applied=True,address=hex(address),original_words=['e3e00015','eaffffae'],
                          replacement_words=['e51ff004',f'{scratch:08x}'],counter=hex(scratch+256),
                          stub_sha256=sha(stub),cache_record=cache['report'])
            if read_words(0x80158e7c+delta,2)==[0xe51ff004,0x85001000]:
                report['USB_bus_resets_observed']=read_words(0x85001100,1)[0]
            save(directory/'results.json',report)
        except Exception:
            if read_changed:
                console.checked(f'mw.l {0x80155e28+delta:x} {read_original[0]:x} 1')
                console.checked(f'mw.l {0x80155e30+delta:x} {read_original[2]:x} 1')
            if changed:
                console.checked(f'mw.l {0x80156b14+delta:x} eaffffae 1')
                console.checked(f'mw.l {0x80156b10+delta:x} e3e00015 1')
                console.command(f'go {cache["functions"]["invalidate_icache_all"]:x}')
            raise
        finally:
            try:
                if cache:restore_uboot_cache(console,cache)
            finally:console.close()
    print('U-Boot BOT recovery source fix applied in RAM:',directory,flush=True)
    return report


def payload(root):
    root = Path(root).resolve()
    sys.path.insert(0, str(root / 'tools'))
    mobile = importlib.import_module('mobilefb')
    mobile.payload()
    stage = root / 'build/gpu-device/payload'
    stage.mkdir(parents=True, exist_ok=True)
    source = root / 'tools/payload/nexus7-gpu-probe.c'
    subprocess.run(['clang', '-target', 'armv7-apple-ios6.0', '-marm', '-Os',
        '-ffreestanding', '-fno-builtin', '-fno-stack-protector', '-Wall', '-Wextra',
        '-Werror', '-c', str(source), '-o', str(stage / 'probe.o')], check=True)
    subprocess.run([str(mobile.TOOLS / 'arm-apple-darwin11-ld'), '-arch', 'armv7',
        '-iphoneos_version_min', '6.0', '-e', '_main', str(stage / 'probe.o'),
        str(mobile.OUT / 'payload/System.dylib'), '-o', str(stage / 'nexus7-gpu-probe')], check=True)
    result = {'source_sha256': sha(source.read_bytes()),
              'sample_header_sha256': sha((source.parent/'gpu-task-sample.h').read_bytes()),
              'binary_sha256': sha((stage / 'nexus7-gpu-probe').read_bytes()),
              'native_or_hardware_executed': False}
    from program_batch import build_payload
    result['batch_probe']=build_payload(root)
    save(stage / 'build.json', result)
    return result


def install(root):
    root = Path(root).resolve()
    sys.path.insert(0, str(root / 'tools'))
    sys.path.insert(0, str(root / 'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Analysis'))
    setup = importlib.import_module('setup-userland')
    mobile = importlib.import_module('mobilefb')
    from eagl_cache_overlay import verification_inputs
    from device_build import extra_kernel_sources
    candidate_path = root / 'build/gpu-device/candidate/candidate.json'
    candidate = json.loads(candidate_path.read_text())
    if (not candidate['compiled'] or candidate['verification_inputs'] != verification_inputs(root) or
        candidate.get('kernel_extra_sources_sha256',{}) != extra_kernel_sources(root)):
        raise RuntimeError('GPU candidate is stale; run gpu-device-build first')
    payload(root)
    directory = root / 'build/gpu-device' / datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ-install')
    directory.mkdir()
    files = [(root / 'build/gpu-device/candidate/overlay' / f['member'], '/' + f['member'], f['mode'])
             for f in candidate['overlay_members']]
    files += [(root / 'build/gpu-device/payload/nexus7-gpu-probe', '/usr/bin/nexus7-gpu-probe', 0o755),
              (root / 'build/gpu-device/payload/nexus7-gpu-batch-probe', '/usr/bin/nexus7-gpu-batch-probe', 0o755),
              (mobile.OUT / 'payload/nexus7-mobilefb-probe', '/usr/bin/nexus7-mobilefb-probe', 0o755)]
    for source, destination, mode in files:
        if not source.is_file():
            raise RuntimeError('Missing candidate file: ' + str(source))
    expected = {f['member']: f['sha256'] for f in candidate['overlay_members']}
    for source, destination, mode in files[:len(expected)]:
        if sha(source.read_bytes()) != expected[destination.lstrip('/')]:
            raise RuntimeError('Candidate overlay changed: ' + destination)
    active = root / 'build/gpu-device/installed-current.json'
    previous = json.loads(active.read_text()) if active.exists() else {}
    with setup.ums() as partition:
        checker=setup.OUT/'reference/hfsprogs/sbin/fsck.hfsplus'
        if not checker.is_file():
            raise RuntimeError('Missing host HFS checker; installation requires a clean volume')
        checked=subprocess.run([str(checker),'-fn',str(partition)],
            stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
        (directory/'volume-check.log').write_bytes(checked.stdout)
        save(directory/'volume-check.json',{'returncode':checked.returncode,
            'read_only':True,'checker_sha256':sha(checker.read_bytes())})
        if checked.returncode:
            raise RuntimeError('Device HFS check failed; repair the volume before installing the GPU overlay')
        def volume(*args):
            return setup.volume(partition, *args)
        version = plistlib.loads(volume('cat', '/System/Library/CoreServices/SystemVersion.plist'))
        if (version['ProductVersion'], version['ProductBuildVersion']) != ('6.1.3', '10B329'):
            raise RuntimeError('Device firmware does not match the current ARMv7 profile')
        before = {}
        for source, destination, mode in files:
            contents = volume('cat', destination)
            if contents.strip() == b'No such file or directory':
                contents = None
            before[destination] = contents
        cache_member = '/System/Library/Caches/com.apple.dyld/dyld_shared_cache_armv7'
        current = sha(before[cache_member])
        accepted = {candidate['source_cache_sha256'], expected[cache_member.lstrip('/')]}
        if previous.get('files', {}).get(cache_member, {}).get('readback_verified'):
            accepted.add(previous['files'][cache_member]['installed_sha256'])
        if current not in accepted:
            raise RuntimeError('Actual device cache differs from original and previously owned overlays: ' + current)
        records = {}
        for source, destination, mode in files:
            original = before[destination]
            backup = directory / 'originals' / destination.lstrip('/')
            if original is not None:
                backup.parent.mkdir(parents=True, exist_ok=True)
                backup.write_bytes(original)
            records[destination] = {'original_sha256': sha(original) if original is not None else None,
                                    'backup': str(backup) if original is not None else None,
                                    'installed_sha256': sha(source.read_bytes()), 'readback_verified': False}
        report = {'complete': False, 'candidate_sha256': sha(candidate_path.read_bytes()),
                  'partition': str(partition), 'system_version': version, 'files': records,
                  'kernel_flashed': False, 'services_modified': False}
        save(directory / 'installation.json', report)
        old_output = mobile.OUT
        mobile.OUT = directory
        try:
            report['catalog'] = mobile.catalog_backup(partition, [d for s, d, m in files])
        finally:
            mobile.OUT = old_output
        save(directory / 'installation.json', report)
        bundle_dir = '/System/Library/Extensions/Tegra30GLDriver.bundle'
        if b'Tegra30GLDriver.bundle' not in volume('ls', '/System/Library/Extensions'):
            volume('mkdir', bundle_dir)
        volume('chmod', '755', bundle_dir)
        volume('chown', '0:0', bundle_dir)
        for source, destination, mode in files:
            data = source.read_bytes()
            if before[destination] != data:
                volume('add', source, destination)
            volume('chmod', '%o' % mode, destination)
            volume('chown', '0:0', destination)
            if sha(volume('cat', destination)) != records[destination]['installed_sha256']:
                raise RuntimeError('Device readback differs: ' + destination)
            records[destination]['readback_verified'] = True
            save(directory / 'installation.json', report)
            print('Installed and read back:', destination, flush=True)
        report['complete'] = True
        save(directory / 'installation.json', report)
        save(active, report)
    print('GPU device overlay installation:', directory, flush=True)
    return report


def reboot_bootloader(root):
    root=Path(root).resolve()
    sys.path.insert(0,str(root/'tools'))
    setup=importlib.import_module('setup-userland')
    directory=root/'build/gpu-device'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ-uboot-reset')
    directory.mkdir()
    with (directory/'serial.log').open('wb') as log:
        console=setup.Console(setup.PORT,log)
        try:
            # A user-requested reset can follow an interrupted XMODEM receive.
            # CAN cancels that receiver; Ctrl-C then clears the U-Boot line.
            console.write(b'\x18\x18');console.read(.2)
            console.connect(interrupt=True)
            setup.U.watchdog_stop(console)
            console.line('reset')
            data=b'';end=time.monotonic()+40
            while time.monotonic()<end:
                chunk=console.read(.2);data+=chunk
                if chunk:print(chunk.decode(errors='replace'),end='',flush=True)
                if b'U-Boot SPL' in data and setup.U.PROMPT.search(data):break
            else:raise RuntimeError('U-Boot did not return after reset; see '+str(directory/'serial.log'))
            setup.U.watchdog_stop(console)
            save(directory/'results.json',{'bootloader_rebooted':True,'device_files_modified':False})
        finally:console.close()
    return directory


def check_ram(root):
    """Bounded scratch-memory checks in U-Boot; no disk or flash writes."""
    root=Path(root).resolve()
    sys.path.insert(0,str(root/'tools'))
    setup=importlib.import_module('setup-userland')
    directory=root/'build/gpu-device'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ-ram-check')
    directory.mkdir()
    high=os.environ.get('NEXUS7_RAM_CHECK_HIGH','0')
    if high not in ('0','1'):raise ValueError('NEXUS7_RAM_CHECK_HIGH must be 0 or 1')
    start,size=(0xbc000000 if high=='1' else 0x84000000),16*1024*1024
    report={'passed':False,'start':hex(start),'bytes':size,'patterns':[],
            'device_files_modified':False,'kernel_flashed':False,
            'limits':['Bounded scratch range, not a whole-memory diagnosis.',
                      'U-Boot cache state retained; CRC alone cannot exclude every RAM or DMA fault.']}
    save(directory/'results.json',report)
    with (directory/'serial.log').open('wb') as log:
        console=setup.Console(setup.PORT,log)
        try:
            connected=console.connect(interrupt=True)
            if b'Tegra30 (Grouper) #' not in connected:
                raise RuntimeError('RAM check requires the Nexus7 U-Boot prompt')
            version=console.command('version')
            info=console.command('bdinfo')
            bank=re.search(rb'-> start\s*=\s*(0x[0-9a-fA-F]+).*?-> size\s*=\s*(0x[0-9a-fA-F]+)',info,re.S)
            relocation=re.search(rb'relocaddr\s*=\s*(0x[0-9a-fA-F]+)',info)
            reserved=info.split(b'reserved.count =',1)
            reservations=re.findall(rb'\[(0x[0-9a-fA-F]+)-(0x[0-9a-fA-F]+)\]',reserved[1]) if len(reserved)==2 else []
            if (b'nexus7-console' not in version or not bank or not relocation or
                len(reserved)!=2 or not reservations or
                int(bank[1],16)!=0x80000000 or int(bank[2],16)!=0x40000000 or
                start+size>int(relocation[1],16) or
                any(start<=int(last,16) and int(first,16)<start+size for first,last in reservations)):
                raise RuntimeError('U-Boot memory layout does not establish a free scratch range')
            setup.U.watchdog_stop(console)
            for value in (0,0xffffffff,0xaaaaaaaa,0x55555555):
                expected=zlib.crc32(struct.pack('<I',value)*(size//4))&0xffffffff
                console.checked(f'mw.l {start:x} {value:x} {size//4:x}')
                for check in range(2):
                    console.checked(f'crc32 -v {start:x} {size:x} {expected:08x}')
                report['patterns'].append({'word':hex(value),'crc32':f'{expected:08x}','checks':2})
                save(directory/'results.json',report)
                print(f'RAM {start:08x}..{start+size-1:08x}: pattern {value:08x} CRC matched twice',flush=True)
            # Address-dependent bytes also exercise UART transfer and avoid
            # treating uniform fills alone as evidence against address aliasing.
            data=b''.join(struct.pack('<I',((start+4*i)^0xa5c39e17)&0xffffffff) for i in range(16384))
            image=directory/'address-pattern.bin';image.write_bytes(data)
            console.upload(image,start)
            expected=zlib.crc32(data)&0xffffffff
            console.checked(f'crc32 -v {start:x} {len(data):x} {expected:08x}')
            report['address_pattern']={'bytes':len(data),'crc32':f'{expected:08x}','matched':True}
            report['passed']=True;save(directory/'results.json',report)
        finally:console.close()
    print('Nexus7 scratch RAM checks:',directory,flush=True)
    return report


def check_usb_reads(root):
    """Compare bounded direct USB reads; never mount or write the HFS volume."""
    root=Path(root).resolve()
    sys.path.insert(0,str(root/'tools'))
    setup=importlib.import_module('setup-userland')
    directory=root/'build/gpu-device'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ-usb-read-check')
    directory.mkdir()
    # Same disk area that previously failed READ(10), relative to partition2.
    offset=(569248-524288)*512
    mib=int(os.environ.get('NEXUS7_USB_CHECK_MIB','0'))
    if not 0<=mib<=16:raise ValueError('NEXUS7_USB_CHECK_MIB must be 0..16')
    span=mib*1024*1024 if mib else 512*1024
    report={'passed':False,'partition_offset':offset,'bytes_per_pass':span,'passes':[],
            'direct_io':True,'read_only':True,'device_files_modified':False,
            'mmc_mode':os.environ.get('NEXUS7_UMS_MMC_MODE','unchanged'),
            'requested_usb_speed':os.environ.get('NEXUS7_UMS_USB_SPEED','existing U-Boot setting'),
            'dcache_off_requested':os.environ.get('NEXUS7_UMS_DCACHE_OFF','0')=='1',
            'ums_log':str(setup.OUT/'ums.log')}
    save(directory/'results.json',report)
    try:
        with setup.ums() as partition:
            report['partition']=str(partition)
            link=setup.OUT/'ums-link.json'
            if link.is_file():report['usb_link']=json.loads(link.read_text())
            fd=os.open(partition,os.O_RDONLY|os.O_DIRECT)
            buffer=mmap.mmap(-1,128*1024)
            try:
                baseline=None
                for chunk in (4096,16384,65536,122880):
                    for attempt in range(2):
                        digest=hashlib.sha256()
                        for position in range(0,span,chunk):
                            amount=min(chunk,span-position)
                            view=memoryview(buffer)[:amount]
                            try:
                                count=os.preadv(fd,[view],offset+position)
                                if count!=amount:raise RuntimeError('Short direct USB read')
                                digest.update(view)
                            finally:view.release()
                        value=digest.hexdigest()
                        if baseline is None:baseline=value
                        if value!=baseline:raise RuntimeError('USB read content changed across transfer sizes')
                        report['passes'].append({'chunk_bytes':chunk,'attempt':attempt+1,'sha256':value})
                        save(directory/'results.json',report)
                        print(f'USB direct read {chunk} bytes: pass{attempt+1}, SHA256 {value}',flush=True)
            finally:
                buffer.close();os.close(fd)
        report['passed']=True;save(directory/'results.json',report)
    except Exception as error:
        report['error']=str(error);save(directory/'results.json',report)
        raise
    print('Nexus7 read-only USB comparison:',directory,flush=True)
    return report


def recover_usb(root):
    """Bootstrap the USB fix from installed firmware, then enable high speed."""
    root=Path(root).resolve();sys.path.insert(0,str(root/'tools'))
    setup=importlib.import_module('setup-userland')
    build=root/'build/gpu-device/uboot-usb-recovery'
    manifest_path=build/'build.json'
    names=('drivers/usb/gadget/ci_udc.c','drivers/usb/gadget/ci_udc.h',
           'drivers/usb/gadget/f_mass_storage.c')
    current={name:sha((root.parent/'u-boot-mainline'/name).read_bytes()) for name in names}
    manifest=json.loads(manifest_path.read_text()) if manifest_path.exists() else {}
    variables=('NEXUS7_UBOOT_REBUILD','NEXUS7_UBOOT_FORCE_FULL_SPEED')
    old={name:os.environ.get(name) for name in variables}
    os.environ['NEXUS7_UBOOT_REBUILD']='1'
    os.environ['NEXUS7_UBOOT_FORCE_FULL_SPEED']='1'
    try:
        if manifest.get('source_files')!=current:
            manifest=build_uboot_usb(root)
        image=build/'objects/u-boot.bin'
        if sha(image.read_bytes())!=manifest.get('binary_sha256'):
            raise RuntimeError('USB recovery image differs from its manifest')
        directory=root/'build/gpu-device'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ-usb-recover')
        directory.mkdir()
        def version():
            with (directory/'serial.log').open('ab') as log:
                console=setup.Console(setup.PORT,log)
                try:
                    console.connect(interrupt=True)
                    return console.command('version')
                finally:console.close()
        running=version()
        evidence=manifest.get('hardware_boot_evidence')
        matched=False
        if evidence and Path(evidence).is_file():
            proof=json.loads(Path(evidence).read_text())
            matched=proof.get('entered_diagnostic') and proof.get('binary_sha256')==manifest['binary_sha256']
        if b'nexus7-console-usbdiag' in running and not matched:
            reboot_bootloader(root)
            running=version()
        if b'nexus7-console-usbdiag' not in running:
            fix_uboot_reset(root)
            boot_uboot_usb(root)
        with (directory/'serial.log').open('ab') as log:
            console=setup.Console(setup.PORT,log)
            try:
                console.connect(interrupt=True);setup.U.watchdog_stop(console)
                if b'nexus7-console-usbdiag' not in console.command('version'):
                    raise RuntimeError('USB recovery did not enter diagnostic U-Boot')
                console.checked('setenv usb_force_full_speed 0')
            finally:console.close()
        report={'recovered':True,'binary_sha256':manifest['binary_sha256'],
                'bootloader_flashed':False,'device_files_modified':False,
                'runtime':'RAM-only; repeat this action after tablet power cycle',
                'USB_mode':'high-speed enabled; full-speed used only for initial upload'}
        save(directory/'results.json',report)
        save(root/'build/gpu-device/usb-recovered-current.json',report)
        print('Nexus7 USB recovery complete; high-speed enabled:',directory,flush=True)
        return report
    finally:
        for name,value in old.items():
            if value is None:os.environ.pop(name,None)
            else:os.environ[name]=value


def check_usb_upload(root):
    """Verify host-to-device bulk traffic and RAM CRC in the diagnostic image."""
    root=Path(root).resolve();sys.path.insert(0,str(root/'tools'))
    setup=importlib.import_module('setup-userland')
    build=root/'build/gpu-device/uboot-usb-recovery'
    manifest=json.loads((build/'build.json').read_text())
    image=build/'objects/u-boot.bin';data=image.read_bytes()
    if sha(data)!=manifest['binary_sha256']:raise RuntimeError('USB upload input differs from compiled image')
    directory=root/'build/gpu-device'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ-usb-upload-check')
    directory.mkdir()
    report={'passed':False,'read_only':True,'device_files_modified':False,
            'bootloader_flashed':False,'RAM_address':'0x90000000',
            'bytes':len(data),'sha256':sha(data),'requested_usb_speed':'high'}
    save(directory/'results.json',report)
    with (directory/'serial.log').open('wb') as log:
        console=setup.Console(setup.PORT,log);restore=None
        try:
            console.connect(interrupt=True);setup.U.watchdog_stop(console)
            if b'nexus7-console-usbdiag' not in console.command('version'):
                raise RuntimeError('Upload verification requires diagnostic U-Boot')
            info=console.command('bdinfo');reserved=info.split(b'reserved.count =',1)
            ranges=re.findall(rb'\[(0x[0-9a-fA-F]+)-(0x[0-9a-fA-F]+)\]',reserved[1]) if len(reserved)==2 else []
            if not ranges or any(0x90000000<=int(last,16) and int(first,16)<0x90000000+len(data) for first,last in ranges):
                raise RuntimeError('USB upload scratch range overlaps reserved RAM')
            state=console.command('printenv usb_force_full_speed')
            old=re.search(rb'(?m)^usb_force_full_speed=([01])\r?$',state)
            restore=old[1].decode() if old else ''
            console.checked('setenv usb_force_full_speed 0')
            setup.U.ensure_upload(console,image,0x90000000,transport='fastboot',force=True)
            report['passed']=True;save(directory/'results.json',report)
        except Exception as error:
            report['error']=str(error);save(directory/'results.json',report)
            raise
        finally:
            try:
                if restore is not None:
                    console.checked('setenv usb_force_full_speed'+(' '+restore if restore else ''))
            finally:console.close()
    print('USB RAM upload and CRC verified:',directory,flush=True)
    return report


def boot_uboot_usb(root):
    """Chainload the compiled USB diagnostic image in RAM, without flashing."""
    root=Path(root).resolve()
    sys.path.insert(0,str(root/'tools'))
    setup=importlib.import_module('setup-userland')
    build=root/'build/gpu-device/uboot-usb-recovery'
    manifest=json.loads((build/'build.json').read_text())
    image=build/'objects/u-boot.bin'
    elf=(build/'objects/u-boot').read_bytes()
    entry=0x80110000
    if (not manifest['compiled'] or sha(image.read_bytes())!=manifest['binary_sha256']
            or elf[:7]!=b'\x7fELF\x01\x01\x01'
            or struct.unpack_from('<I',elf,24)[0]!=entry
            or not 65536<image.stat().st_size<4*1024*1024):
        raise RuntimeError('RAM U-Boot image or entry differs from the compiled manifest')
    directory=root/'build/gpu-device'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ-uboot-usb-boot')
    directory.mkdir()
    report={'bootloader_flashed':False,'device_files_modified':False,
            'binary_sha256':manifest['binary_sha256'],'entered_diagnostic':False}
    save(directory/'results.json',report)
    with (directory/'serial.log').open('wb') as log:
        console=setup.Console(setup.PORT,log)
        cache=None;handoff=False
        try:
            cancel=os.environ.get('NEXUS7_UBOOT_CANCEL_UPLOAD','0')
            if cancel not in ('0','1'):
                raise ValueError('NEXUS7_UBOOT_CANCEL_UPLOAD must be0 or1')
            if cancel=='1':
                # Cancel this runner's interrupted RAM-only XMODEM transfer.
                console.write(b'\x18\x18\x18\x03\r')
                console.wait_prompt(15)
            console.connect(interrupt=True)
            setup.U.watchdog_stop(console)
            version=console.command('version')
            if b'nexus7-console-usbdiag' in version:
                raise RuntimeError('Diagnostic U-Boot is already running')
            # Verify the original image's cache functions before any upload.
            cache=disable_uboot_cache(console,root)
            restore_uboot_cache(console,cache)
            upload_cache=os.environ.get('NEXUS7_UBOOT_UPLOAD_DCACHE_OFF','0')
            if upload_cache not in ('0','1'):
                raise ValueError('NEXUS7_UBOOT_UPLOAD_DCACHE_OFF must be0 or1')
            if upload_cache=='1':cache=disable_uboot_cache(console,root)
            setup.U.ensure_upload(console,image,entry,transport='fastboot',force=True)
            setup.U.watchdog_start(console,45)
            cache=disable_uboot_cache(console,root)
            console.command(f'go {cache["functions"]["invalidate_icache_all"]:x}')
            handoff=True
            report['handoff_started']=True;save(directory/'results.json',report)
            console.line(f'go {entry:x}')
            output=console.wait_prompt(60)
            version=console.command('version')
            setup.U.watchdog_stop(console)
            report['entered_diagnostic']=b'nexus7-console-usbdiag' in version
            if report['entered_diagnostic'] and os.environ.get('NEXUS7_UBOOT_FORCE_FULL_SPEED','0')=='1':
                console.checked('setenv usb_force_full_speed 1')
                report['force_full_speed_env']=True
            report['version']=version.decode(errors='replace')
            report['boot_banner']=output.decode(errors='replace')
            save(directory/'results.json',report)
            if not report['entered_diagnostic']:
                raise RuntimeError('RAM U-Boot did not start; original firmware was recovered')
            manifest['hardware_executed']=True
            manifest['hardware_boot_evidence']=str(directory/'results.json')
            save(build/'build.json',manifest)
            print('USB diagnostic U-Boot is running from RAM:',directory,flush=True)
        except Exception as error:
            report['error']=str(error)
            save(directory/'results.json',report)
            raise
        finally:
            try:
                # The new image has different relocation addresses. Never
                # call original-image functions after transferring control.
                if cache and not handoff and not cache['restored']:
                    restore_uboot_cache(console,cache)
            finally:console.close()
    return report


def package_uboot_usb(root):
    """Prepare a signed cold-boot image with the already exercised USB code.

    Signing keys and BCT contents stay in private local files. This action
    never opens the device or writes its boot hardware partitions.
    """
    root=Path(root).resolve()
    out=root/'build/gpu-device/uboot-usb-recovery'
    record=json.loads((out/'build.json').read_text())
    source=out/'source';objects=out/'objects'
    main=(objects/'u-boot.bin').read_bytes()
    if not record.get('hardware_executed') or sha(main)!=record['binary_sha256']:
        raise RuntimeError('Package requires the exact RAM-exercised USB image')
    for name,digest in record['source_files'].items():
        if sha((root.parent/'u-boot-mainline'/name).read_bytes())!=digest:
            raise RuntimeError('USB sources changed since the exercised build: '+name)
    cross=root.parent/'toolchains/arm-none-eabi/usr/bin/arm-none-eabi-'
    with (out/'cold-image-build.log').open('wb') as log:
        subprocess.run(['make','-C',str(source),f'O={objects}',f'CROSS_COMPILE={cross}','-j6'],
            stdout=log,stderr=subprocess.STDOUT,check=True,
            env=dict(os.environ,SOURCE_DATE_EPOCH='1791576587'))
    image=objects/'u-boot-dtb-tegra.bin'
    cold=image.read_bytes()
    # Tegra BootROM enters SPL at80108000, then the validated main image at
    #80110000. Do not sign a build that silently changed that main payload.
    if cold[0x8000:]!=main or (objects/'u-boot.bin').read_bytes()!=main:
        raise RuntimeError('Cold image does not contain the exact exercised main payload')
    private=out/'signed'
    private.mkdir(mode=0o700,exist_ok=True);private.chmod(0o700)
    signer_path=root.parent/'u-boot-nexus7-dist/sign.py'
    key_path=root.parent/'u-boot-build-grouper/private-sbk.bin'
    # The graphics interpreter need not include cryptography. Use the
    # signing runtime without installing packages into that environment.
    signing_code='''import importlib.util,os,sys
from pathlib import Path
os.umask(0o077)
spec=importlib.util.spec_from_file_location("nexus7_usb_signer",sys.argv[1])
signer=importlib.util.module_from_spec(spec);spec.loader.exec_module(signer)
signer.OUT=Path(sys.argv[2])
backups=Path(sys.argv[5])
key=signer.match_key([Path(sys.argv[3]).read_bytes()],[(backups/n).read_bytes() for n in ("create.bct","recovery.bct")])
signer.prepare(key,"grouper",Path(sys.argv[4]))
'''
    subprocess.run([os.environ.get('NEXUS7_SIGN_PYTHON','/usr/bin/python3'),'-c',signing_code,
        str(signer_path),str(private),str(key_path),str(image),str(root.parent/'AndroidRoot')],check=True)
    for name in ('bct.img','ebt.img'):(private/name).chmod(0o600)
    package={'prepared':True,'bootloader_flashed':False,'cold_boot_verified':False,
        'device_serial':'015d483b881bee16','source_commit':record['source_commit'],
        'main_sha256':sha(main),'cold_image_sha256':sha(cold),
        'main_payload_matches_ram_exercised_image':True,
        'source_usb_files':record['source_files'],'signing_tool_sha256':sha(signer_path.read_bytes()),
        'signed_manifest':str(private/'manifest.json'),
        'required_before_flash':['Read back and retain current eMMC boot1/boot2',
            'Confirm battery/power state and current USB transfer verification',
            'Verify both signed hardware-partition images before reset'],
        'preserved_profile':'Installed pre-charger console profile; USB changes only'}
    save(out/'package.json',package)
    print('Signed cold-boot USB package prepared; no device storage written:',out/'package.json',flush=True)
    return package


def flash_uboot_usb(root):
    """Install the signed, RAM-exercised U-Boot after full boot-area backups."""
    import shutil
    root=Path(root).resolve();sys.path.insert(0,str(root/'tools'))
    setup=importlib.import_module('setup-userland');u=setup.U
    build=root/'build/gpu-device/uboot-usb-recovery'
    package=json.loads((build/'package.json').read_text())
    signed=Path(package['signed_manifest']);manifest=json.loads(signed.read_text())
    expected=u.target_serial()
    if not package['prepared'] or expected!=package['device_serial'] or not package['main_payload_matches_ram_exercised_image']:
        raise RuntimeError('Signed U-Boot package does not match the requested Nexus7')
    if manifest['source_sha256']!=package['cold_image_sha256'] or not manifest['verified_against_AndroidRoot_BCT']:
        raise RuntimeError('Signed U-Boot provenance is incomplete')
    images={}
    for index,name in ((1,'bct.img'),(2,'ebt.img')):
        data=(signed.parent/name).read_bytes();record=manifest['files'][name]
        if len(data)!=0x200000 or len(data)!=record['bytes'] or sha(data)!=record['sha256']:
            raise RuntimeError('Signed boot image differs from its verified manifest: '+name)
        images[index]=data
    executable=shutil.which('fastboot')
    if not executable:raise RuntimeError('Host fastboot is missing')
    if (setup.OUT/'active-console.json').exists():
        raise RuntimeError('Reboot the active XNU console before installing U-Boot')
    directory=root/'build/gpu-device'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ-uboot-flash')
    directory.mkdir(mode=0o700)
    report={'device_serial':expected,'user_authorized':True,'signed_manifest':str(signed),
            'bootloader_flashed':False,'cold_boot_verified':False,'partitions':{}}
    save(directory/'results.json',report)
    with (directory/'serial.log').open('wb') as log:
        console=setup.Console(setup.PORT,log)
        def read_boot(index,label):
            console.checked('mmc dev 0 0')
            console.checked('usb reset',30);console.checked('usb stop',15)
            time.sleep(1);console.line(f'ums 0 mmc 0.{index}')
            try:
                end=time.monotonic()+45;matches=[]
                while time.monotonic()<end:
                    matches=u.ums_disks()
                    if matches and os.access('/dev/'+matches[0].name,os.R_OK):break
                    console.read(.2)
                if len(matches)!=1:raise RuntimeError('Expected one Nexus7 boot-area UMS disk')
                disk=matches[0];node=Path('/dev')/disk.name
                if int((disk/'size').read_text())!=4096:
                    raise RuntimeError('Boot-area UMS geometry differs from the signed 2 MiB image')
                if any(str(node) in line.split() for line in Path('/proc/self/mountinfo').read_text().splitlines()):
                    raise RuntimeError('Boot-area UMS disk is mounted')
                with node.open('rb',buffering=0) as stream:
                    data=stream.read(0x200000);stream.seek(0);again=stream.read(0x200000)
                if len(data)!=0x200000 or data!=again:raise RuntimeError('Boot-area reads are incomplete or unstable')
                path=directory/f'boot{index}-{label}.bin'
                fd=os.open(path,os.O_WRONLY|os.O_CREAT|os.O_EXCL,0o600)
                with os.fdopen(fd,'wb') as stream:
                    stream.write(data);stream.flush();os.fsync(stream.fileno())
                return data,path
            finally:
                console.write(b'\x03');console.wait_prompt(20)
                console.checked('mmc dev 0 0')
        try:
            console.connect(interrupt=True);u.watchdog_stop(console)
            if b'nexus7-console-usbdiag' not in console.command('version'):
                raise RuntimeError('Boot-area install requires the RAM-exercised diagnostic U-Boot')
            console.checked('mmc rescan')
            console.command('mmc partconf 0')
            for index in (1,2):
                data,path=read_boot(index,'before')
                report['partitions'][str(index)]={'backup':str(path),'original_sha256':sha(data),
                    'signed_sha256':sha(images[index]),'flashed':False,'readback_verified':False}
                save(directory/'results.json',report)
            console.checked('usb reset',30);console.checked('usb stop',15);time.sleep(1)
            console.line('fastboot -l 90000000 -s 2000000 usb 0');active=True
            try:
                device=u.wait_fastboot_device(executable,serial=expected)
                for index,name in ((1,'bct.img'),(2,'ebt.img')):
                    print(f'Flashing signed U-Boot {name} to serial={device} hardware-partition=0.{index}',flush=True)
                    result=subprocess.run([executable,'-s',device,'flash',f'0.{index}',str(signed.parent/name)],
                        stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=90)
                    (directory/f'fastboot-{index}.log').write_bytes(result.stdout)
                    if result.returncode:raise RuntimeError('Targeted fastboot flash failed; retain the running RAM bootloader')
                    report['partitions'][str(index)]['flashed']=True;save(directory/'results.json',report)
                result=subprocess.run([executable,'-s',device,'continue'],capture_output=True,timeout=30)
                if result.returncode:raise RuntimeError('Fastboot did not return to the running RAM bootloader')
                console.wait_prompt(20);active=False
            finally:
                if active:console.write(b'\x03');console.wait_prompt(20)
            for index in (1,2):
                data,path=read_boot(index,'after')
                if data!=images[index]:raise RuntimeError('Signed U-Boot full partition readback differs; do not reset')
                report['partitions'][str(index)].update(readback=str(path),readback_verified=True)
                save(directory/'results.json',report)
            report['bootloader_flashed']=True;save(directory/'results.json',report)
            console.line('reset');output=console.wait_prompt(60)
            u.watchdog_stop(console)
            version=console.command('version')
            if b'nexus7-console-usbdiag' not in version:
                raise RuntimeError('Cold boot did not enter the installed USB-fixed U-Boot')
            report['cold_boot_verified']=True;report['cold_boot_version']=version.decode(errors='replace')
            save(directory/'results.json',report)
            package.update(bootloader_flashed=True,cold_boot_verified=True,flash_evidence=str(directory/'results.json'))
            save(build/'package.json',package)
        except Exception as error:
            report['error']=str(error);save(directory/'results.json',report);raise
        finally:console.close()
    print('Signed U-Boot installed, fully read back and cold-booted:',directory,flush=True)
    return report


def build_uboot_usb(root):
    """Freeze the installed U-Boot profile and add narrowly scoped USB logs."""
    root=Path(root).resolve()
    project=root.parent/'u-boot-mainline'
    out=root/'build/gpu-device/uboot-usb-recovery'
    source=out/'source';objects=out/'objects'
    out.mkdir(parents=True,exist_ok=True)
    if source.exists():
        if os.environ.get('NEXUS7_UBOOT_REBUILD','0')!='1':
            raise RuntimeError('Set NEXUS7_UBOOT_REBUILD=1 to preserve and rebuild the diagnostic image')
        previous=json.loads((out/'build.json').read_text())
        old_image=objects/'u-boot.bin'
        if sha(old_image.read_bytes())!=previous['binary_sha256']:
            raise RuntimeError('Previous U-Boot image differs from its manifest')
        history=out/'revisions'/previous['binary_sha256'];history.mkdir(parents=True,exist_ok=True)
        (history/'u-boot.bin').write_bytes(old_image.read_bytes())
        save(history/'build.json',previous)
    else:
        archive=out/'source.tar'
        with archive.open('wb') as target:
            subprocess.run(['git','-C',str(project),'archive','--format=tar','HEAD'],stdout=target,check=True)
        source.mkdir()
        with tarfile.open(archive) as saved:saved.extractall(source,filter='data')
        archive.unlink()
    for name in ('drivers/usb/gadget/ci_udc.c','drivers/usb/gadget/ci_udc.h',
                 'drivers/usb/gadget/f_mass_storage.c'):
        (source/name).write_bytes((project/name).read_bytes())
    f=source/'drivers/usb/gadget/ci_udc.c';text=f.read_text()
    needle='\tif (n & STS_URI) {\n\t\tDBG("-- reset --\\n");'
    replacement='\tif (n & STS_URI) {\n\t\tprintf("[ci-udc] reset sts=%08x prime=%08x stat=%08x comp=%08x setup=%08x\\n", n, readl(&udc->epprime), readl(&udc->epstat), readl(&udc->epcomp), readl(&udc->epsetupstat));\n\t\tDBG("-- reset --\\n");'
    if text.count(needle)!=1:raise RuntimeError('USB reset diagnostic anchor changed')
    f.write_text(text.replace(needle,replacement))
    f=source/'drivers/usb/gadget/f_mass_storage.c';text=f.read_text()
    needle='\tif (req->status || test_bit(IGNORE_BULK_OUT, &fsg->atomic_bitflags))\n\t\treturn -EINVAL;'
    replacement='\tif (req->status || test_bit(IGNORE_BULK_OUT, &fsg->atomic_bitflags)) {\n\t\tprintf("[ums] rejected status=%d actual=%u sig=%08x flags=%08lx\\n", req->status, req->actual, le32_to_cpu(cbw->Signature), fsg->atomic_bitflags);\n\t\treturn -EINVAL;\n\t}'
    if text.count(needle)!=1:raise RuntimeError('CBW diagnostic anchor changed')
    text=text.replace(needle,replacement)
    needle='\t\tDBG(fsg, "invalid CBW: len %u sig 0x%x\\n",'
    replacement='\t\tprintf("[ums] invalid CBW actual=%u sig=%08x\\n", req->actual, le32_to_cpu(cbw->Signature));\n'+needle
    if text.count(needle)!=1:raise RuntimeError('CBW length diagnostic anchor changed')
    f.write_text(text.replace(needle,replacement))
    f=source/'cmd/usb_mass_storage.c';text=f.read_text()
    needle='\t\tif (rc) {\n\t\t\t/* Check I/O error */'
    replacement='\t\tif (rc) {\n\t\t\tprintf("[ums] command exit rc=%d\\n", rc);\n\t\t\t/* Check I/O error */'
    if text.count(needle)==1:f.write_text(text.replace(needle,replacement))
    elif text.count(replacement)!=1:raise RuntimeError('UMS exit diagnostic anchor changed')
    objects.mkdir(exist_ok=True)
    profile=root.parent/'u-boot-nexus7-dist/backups/pre-charger-20261011/grouper.config'
    (objects/'.config').write_bytes(profile.read_bytes())
    subprocess.run([str(source/'scripts/config'),'--file',str(objects/'.config'),
        '--set-str','LOCALVERSION','-nexus7-console-usbdiag','--enable','CMD_CACHE',
        '--disable','CMD_UMS_ABORT_KEYED'],check=True)
    cross=root.parent/'toolchains/arm-none-eabi/usr/bin/arm-none-eabi-'
    env=dict(os.environ,SOURCE_DATE_EPOCH='1791576587')
    args=['make','-C',str(source),f'O={objects}',f'CROSS_COMPILE={cross}','-j6']
    with (out/'build.log').open('wb') as log:
        subprocess.run([*args,'olddefconfig'],stdout=log,stderr=subprocess.STDOUT,env=env,check=True)
        subprocess.run([*args,'u-boot.bin'],stdout=log,stderr=subprocess.STDOUT,env=env,check=True)
    report={'compiled':True,'bootloader_flashed':False,'hardware_executed':False,
            'source':str(source),'profile_sha256':sha(profile.read_bytes()),
            'source_commit':subprocess.check_output(['git','-C',str(project),'rev-parse','HEAD'],text=True).strip(),
            'source_files':{name:sha((project/name).read_bytes()) for name in
                ('drivers/usb/gadget/ci_udc.c','drivers/usb/gadget/ci_udc.h','drivers/usb/gadget/f_mass_storage.c')},
            'full_speed_env':'usb_force_full_speed=1 (volatile; default remains dual-speed)',
            'binary':str(objects/'u-boot.bin'),'binary_sha256':sha((objects/'u-boot.bin').read_bytes()),
            'entry':'0x80110000','log':str(out/'build.log')}
    save(out/'build.json',report)
    print('RAM-only U-Boot USB diagnostics compiled:',out,flush=True)
    return report
