#!/usr/bin/env python3
"""Implementation of the setup-* actions in run-nexus7.sh."""
from pathlib import Path
import argparse
import contextlib
import datetime
import hashlib
import importlib
import json
import os
import plistlib
import re
import shlex
import signal
import shutil
import struct
import subprocess
import sys
import termios
import time

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/setup-userland'
OUT.mkdir(parents=True, exist_ok=True)
PORT = os.environ.get('NEXUS7_PORT', '/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A5069RR4-if00-port0')
HFS = Path(os.environ.get('NEXUS7_HFSPLUS', '/home/xxiao/Projects/Project_5C_6/build/xpwn/hfs/hfsplus'))
PRISTINE = ROOT / 'build/rootfs/pristine.hfs'
U = importlib.import_module('uboot-xnu')
# With target echo disabled, blank input can produce adjacent prompts without
# a newline. Exact command readback and completion tokens provide the separate
# execution checks; recognizing the literal prompt also permits reconnecting.
PROMPT = re.compile(rb'nexus7# ')

class Console(U.Console):
    def __init__(self, *args):
        super().__init__(*args)
        self.pending = b''
        self.userland = False

    def read(self, timeout):
        if self.pending:
            data, self.pending = self.pending, b''
            return data.replace(b'\0', b'')
        return super().read(timeout).replace(b'\0', b'')

    def line(self, text):
        if not self.userland:
            return super().line(text)
        # Drain TX while pacing RX: readline redraws can otherwise overflow
        # the board's UART FIFO and silently truncate diagnostic commands.
        for i, byte in enumerate(text.encode('ascii') + b'\n'):
            self.write(bytes((byte,)))
            time.sleep(.05)
            if i % 16 == 15:
                self.pending += super().read(0)
                if re.search(rb'(?:^|[\r\n])U-Boot SPL \d', self.pending):
                    # A reset can occur halfway through a long shell line.
                    # Stop transmitting it into the bootloader and clear any
                    # partial command before its prompt is awaited.
                    self.write(b'\x03\r')
                    break

    def prepare_shell(self):
        self.userland = True
        for text in ('set +o emacs', 'set +H', 'stty sane -echo -ixon -ixoff'):
            # Verbose service startup can overflow the polled UART's RX
            # FIFO just after bash's first prompt. These settings are
            # idempotent; retry rather than abandoning a running device.
            for attempt in range(3):
                self.line(text)
                data = b''
                end = time.monotonic() + 15
                while time.monotonic() < end:
                    data += self.read(.2)
                    if PROMPT.search(data):
                        break
                if PROMPT.search(data):
                    break
            else:
                raise RuntimeError('Could not prepare the native bash console')

    def close(self):
        # Preserve the raw UART configuration between tests. Restoring cooked
        # host echo can send target output straight back into its shell.
        with contextlib.suppress(OSError, termios.error):
            self.old = termios.tcgetattr(self.fd)
        super().close()

def sha(data):
    return hashlib.sha256(data).hexdigest()

def run(*args, **kwargs):
    return subprocess.run([str(a) for a in args], check=True, **kwargs)

def save(path, data):
    # The console owner publishes progress while other runner commands read it.
    # Replace a complete record so readers never observe a truncated JSON file.
    temporary = path.with_name(path.name + '.writing-' + str(os.getpid()))
    temporary.write_text(json.dumps(data, indent=2, ensure_ascii=False) + '\n')
    temporary.replace(path)

def volume(image, *args):
    result = subprocess.run([str(HFS), str(image), *map(str, args)], capture_output=True)
    if result.returncode:
        # A failed cat may have returned hundreds of megabytes of binary data.
        # Keep the actual diagnostic without embedding that partial file in an
        # exception or the console log.
        output = ('partial file bytes: %d\n' % len(result.stdout)).encode() if args and args[0] == 'cat' else result.stdout[-4096:]
        raise RuntimeError('HFS ' + ' '.join(map(str, args)) + ': ' +
                           (output + result.stderr[-4096:]).decode(errors='replace'))
    return result.stdout

def selected():
    names = ['com.apple.securityd.plist', 'com.apple.configd.plist',
             'com.apple.mobile.lockdown.plist', 'com.apple.mobile.installd.plist',
             'com.apple.powerd.plist', 'com.apple.mobile.assertion_agent.plist',
             'com.apple.mobilecheckpoint.checkpointd.plist',
             'com.apple.backupd.plist',
             'com.apple.accountsd.plist', 'com.apple.calaccessd.plist',
             'com.apple.lsd.plist',
             'com.apple.AddressBook.plist', 'com.apple.assetsd.plist', 'com.apple.tccd.plist',
             'com.apple.datamigrator.plist', 'com.apple.backboardd.plist',
             'com.apple.SpringBoard.plist']
    assert names and len(set(names)) == len(names)
    assert all(re.fullmatch(r'com\.apple\.[A-Za-z0-9_.-]+\.plist', n) for n in names)
    return names

@contextlib.contextmanager
def ums():
    with (OUT / 'ums.log').open('ab') as log:
        c = Console(PORT, log)
        active = False
        restore_dcache = False
        cache_probe = None
        restore_usb_speed = None
        try:
            c.connect(interrupt=True)
            U.watchdog_stop(c)
            usb_speed=os.environ.get('NEXUS7_UMS_USB_SPEED')
            if usb_speed is not None:
                if usb_speed not in ('full','high'):
                    raise ValueError('NEXUS7_UMS_USB_SPEED must be full or high')
                if b'nexus7-console-usbdiag' not in c.command('version'):
                    raise RuntimeError('USB speed comparison requires the diagnostic U-Boot image')
                state=c.command('printenv usb_force_full_speed')
                old=re.search(rb'(?m)^usb_force_full_speed=([01])\r?$',state)
                restore_usb_speed=old[1].decode() if old else ''
                c.checked('setenv usb_force_full_speed '+('1' if usb_speed=='full' else '0'))
            # Optional DMA/cache comparison; always restore the original
            # state. Disabling caching alone has not eliminated disconnects.
            cache_off=os.environ.get('NEXUS7_UMS_DCACHE_OFF','0')
            if cache_off not in ('0','1'):
                raise ValueError('NEXUS7_UMS_DCACHE_OFF must be 0 or 1')
            if cache_off=='1':
                state=c.command('dcache')
                print(state.decode(errors='replace'),flush=True)
                if not re.search(rb'Cache is (ON|OFF)',state):
                    sys.path.insert(0,str(ROOT/'tools/gpu'))
                    from device_debug import disable_uboot_cache
                    cache_probe=disable_uboot_cache(c,ROOT)
                elif b'Cache is ON' in state:
                    c.checked('dcache off');restore_dcache=True
            c.checked('mmc rescan')
            mmc_mode=os.environ.get('NEXUS7_UMS_MMC_MODE')
            if mmc_mode is not None:
                if mmc_mode not in ('0','1','2','3','4','5','6'):
                    raise ValueError('NEXUS7_UMS_MMC_MODE must be an eMMC mode index from 0 to 6')
                # Volatile host timing selection only; never changes eMMC
                # partition configuration, boot settings or stored data.
                c.checked('mmc dev 0 0 '+mmc_mode)
            print(c.command('mmc info').decode(errors='replace'),flush=True)
            # Like fastboot upload, recover Tegra's shared host/gadget
            # controller after a forced reset before exporting the disk.
            c.checked('usb reset', 30)
            c.checked('usb stop', 15)
            time.sleep(1)
            enumeration_wait=int(os.environ.get('NEXUS7_UMS_ENUMERATION_WAIT','15'))
            if enumeration_wait<15 or enumeration_wait>300:
                raise ValueError('NEXUS7_UMS_ENUMERATION_WAIT must be between 15 and 300 seconds')
            for attempt in range(3):
                c.line('ums 0 mmc 0')
                active = True
                end = time.monotonic() + enumeration_wait
                matches = []
                while time.monotonic() < end:
                    matches = U.ums_disks()
                    if matches:
                        break
                    c.read(.2)
                if matches:
                    break
                c.write(b'\x03')
                c.wait_prompt()
                active = False
            if len(matches)!=1:
                raise RuntimeError('Expected one U-Boot UMS disk for Nexus7 '+U.target_serial())
            usb_device=next(p for p in matches[0].resolve().parents
                            if (p/'idVendor').is_file() and (p/'serial').is_file())
            save(OUT/'ums-link.json',{'usb_path':usb_device.name,
                 'serial':(usb_device/'serial').read_text().strip(),
                 'speed_mbps':float((usb_device/'speed').read_text().strip()),
                 'requested_speed':usb_speed or 'existing U-Boot setting'})
            disk = Path('/dev') / matches[0].name
            assert int((matches[0] / 'size').read_text()) == 61079552
            assert not re.search(r'/dev/' + re.escape(disk.name) + r'(?:\d+)?(?: |$)',
                                 Path('/proc/self/mountinfo').read_text()), 'UMS is mounted'
            partition = Path(str(disk) + '2')
            # sysfs may announce the disk before udev creates its block node
            # and partitions, especially immediately after cable replug.
            permission_wait=int(os.environ.get('NEXUS7_UMS_PERMISSION_WAIT','30'))
            if permission_wait<30 or permission_wait>600:
                raise ValueError('NEXUS7_UMS_PERMISSION_WAIT must be between30 and600 seconds')
            print('UMS identified:',disk,partition,'; waiting for accessible block nodes',flush=True)
            end = time.monotonic() + permission_wait
            while time.monotonic() < end and (not os.access(disk, os.R_OK) or
                    not os.access(partition, os.R_OK | os.W_OK)):
                c.read(.2)
            assert os.access(disk, os.R_OK) and os.access(partition, os.R_OK | os.W_OK), \
                'UMS disk/partition nodes did not become accessible'
            with disk.open('rb') as f:
                mbr = f.read(512)
            assert mbr[510:] == b'\x55\xaa' and mbr[466] == 0xaf
            assert struct.unpack_from('<II', mbr, 470) == (524288, 60555264)
            assert os.access(partition, os.R_OK | os.W_OK), 'UMS partition not writable'
            assert int((Path('/sys/class/block') / partition.name / 'start').read_text()) == 524288
            with partition.open('rb') as f:
                f.seek(1024)
                header = f.read(512)
            block, total, free = struct.unpack_from('>III', header, 40)
            save(OUT / 'volume-header.json', {'block_bytes': block, 'total_blocks': total,
                                              'free_blocks': free, 'filesystem_bytes': block * total})
            yield partition
            os.sync()
        finally:
            try:
                if active:
                    c.write(b'\x03')
                    c.wait_prompt()
                if restore_dcache:
                    c.checked('dcache on')
                if cache_probe:
                    from device_debug import restore_uboot_cache
                    restore_uboot_cache(c,cache_probe)
                if restore_usb_speed is not None:
                    c.checked('setenv usb_force_full_speed'+(' '+restore_usb_speed if restore_usb_speed else ''))
            finally:
                c.close()

def install(clean=False, retry_migration=False, default_services=False):
    stage = OUT / 'stage'
    stage.mkdir(exist_ok=True)
    state = OUT / 'installed.json'
    if clean and not state.exists():
        return
    with ums() as partition:
        def vol(*args):
            return volume(partition, *args)
        records = json.loads(state.read_text()) if state.exists() else {}
        if retry_migration:
            # Retry the native backboardd migration handshake after a failed
            # bring-up. Preserve all preferences except its cached build stamp.
            path = '/private/var/mobile/Library/Preferences/com.apple.backboardd.plist'
            original = vol('cat', path)
            preferences = plistlib.loads(original)
            previous = preferences.pop('BKDataMigratorLastSystemVersion', None)
            if previous is not None:
                backup = stage / ('backboardd-migration-' + str(time.time_ns()) + '.plist')
                backup.write_bytes(original)
                source = stage / 'backboardd-migration-retry.plist'
                data = plistlib.dumps(preferences, fmt=plistlib.FMT_BINARY)
                source.write_bytes(data)
                save(OUT / 'migration-retry.json', {'path': path, 'backup': str(backup),
                     'removed_key': 'BKDataMigratorLastSystemVersion', 'previous_value': previous})
                vol('add', source, path)
                vol('chmod', '600', path)
                vol('chown', '501:501', path)
                assert vol('cat', path) == data
        if clean:
            for path, record in records.items():
                data = vol('cat', path)
                assert sha(data) == record['sha256'], 'Installed file changed: ' + path
                if record.get('backup'):
                    vol('add', record['backup'], path)
                    assert sha(vol('cat', path)) == record['original_sha256']
                else:
                    vol('rm', path)
            save(OUT / 'cleanup.json', {'restored': list(records), 'partition': str(partition)})
            state.unlink()
            return
        # The kernel and xpwn both allocate CNIDs; reconcile the allocator from
        # an offline metadata snapshot before adding files after a warm reset.
        backup = OUT / ('catalog-' + str(time.time_ns()) + '.hfs')
        trial = backup.with_suffix('.trial.hfs')
        with partition.open('rb') as disk, backup.open('w+b') as saved, trial.open('w+b') as test:
            disk.seek(1024)
            header = disk.read(512)
            assert header[:2] in (b'H+', b'HX')
            block, total = struct.unpack_from('>II', header, 40)
            size = block * total
            ranges = [(0, 4096), (size-4096, 4096)]
            for fork in (112, 192, 272, 352, 432):
                for n in range(8):
                    begin, count = struct.unpack_from('>II', header, fork+16+n*8)
                    if count:
                        ranges.append((begin*block, count*block))
            assert sum(count for _, count in ranges) < 256*1024**2
            for f in (saved, test):
                f.truncate(size)
            for begin, count in ranges:
                assert 0 <= begin <= size-count
                disk.seek(begin)
                data = disk.read(count)
                assert len(data) == count
                for f in (saved, test):
                    f.seek(begin)
                    f.write(data)
        helper = ROOT / 'build/rootfs/hfs-overlay-catalog'
        predicted = subprocess.check_output([str(helper), str(trial)])
        repaired = subprocess.check_output([str(helper), str(partition)])
        assert predicted == repaired
        trial.unlink()
        save(OUT / 'catalog-update.json', {'backup': str(backup), 'result': repaired.decode()})
        listing = vol('ls', '/System/Library/LaunchDaemons').decode(errors='replace')
        present = {line.split()[-1] for line in listing.splitlines() if line.split()}
        names = selected()
        if default_services:
            listing = volume(PRISTINE, 'ls', '/System/Library/LaunchDaemons').decode()
            names = sorted(line.split()[-1] for line in listing.splitlines()
                           if line.split() and line.split()[-1].endswith('.plist'))
            assert len(names) == len(set(names)) and names
        for name in names:
            path = '/System/Library/LaunchDaemons/' + name
            original_plist = volume(PRISTINE, 'cat', path)
            config = plistlib.loads(original_plist)
            log_path = '/private/var/tmp/nexus7-setup-' + config['Label'] + '.log'
            config['StandardErrorPath'] = log_path
            changes = ['StandardErrorPath']
            # Stock launchd 442's job clone copies stdout from stdinpath.
            # A diagnostic stdout without stdin therefore crashes PID 1 when
            # a MultipleInstances job (xpcd) is cloned. Keep native stdout.
            if not config.get('MultipleInstances'):
                config['StandardOutPath'] = log_path
                changes.append('StandardOutPath')
            if not default_services:
                config['KeepAlive'] = False
                changes.append('KeepAlive')
            # Keep noisy hardware-dependent daemons from respawning while diagnosing.
            if not default_services and name == 'com.apple.powerd.plist':
                config['RunAtLoad'] = False
                changes.append('RunAtLoad')
            data = plistlib.dumps(config)
            if path in records:
                assert sha(vol('cat', path)) == records[path]['sha256']
                if records[path]['sha256'] == sha(data):
                    continue
            source = stage / name
            source.write_bytes(data)
            record = records.get(path, {}) | {'sha256': sha(data), 'source': str(source),
                     'original_firmware_plist': False, 'firmware_plist_sha256': sha(original_plist),
                     'config_changes': changes}
            if name in present and path not in records:
                original = vol('cat', path)
                if original == data:
                    continue
                backup = stage / (name + '.backup')
                backup.write_bytes(original)
                record.update(backup=str(backup), original_sha256=sha(original))
            records[path] = record
            save(state, records)
            vol('add', source, path)
            vol('chmod', '644', path)
            vol('chown', '0:0', path)
            assert vol('cat', path) == data
        install_board_configuration(partition, records)
        path = '/private/etc/launchd.conf'
        if path in records:
            assert sha(vol('cat', path)) == records[path]['sha256']
            original = Path(records[path]['backup']).read_bytes()
        else:
            original = vol('cat', path)
            backup = stage / 'launchd.conf.backup'
            backup.write_bytes(original)
            records[path] = {'backup': str(backup), 'original_sha256': sha(original)}
        data = original
        source = stage / 'launchd.conf'
        source.write_bytes(data)
        records[path].update(sha256=sha(data), source=str(source))
        save(state, records)
        vol('add', source, path)
        assert vol('cat', path) == data
        for name in ('nexus7-guarded-probe', 'nexus7-task-sample'):
            path = '/usr/libexec/' + name
            source = OUT / 'payload' / name
            data = source.read_bytes()
            if path in records:
                assert sha(vol('cat', path)) == records[path]['sha256']
            else:
                assert name not in vol('ls', '/usr/libexec').decode()
            records[path] = {'sha256': sha(data), 'source': str(source),
                             'purpose': 'Manual native service diagnostics'}
            save(state, records)
            vol('add', source, path)
            vol('chmod', '755', path)
            vol('chown', '0:0', path)
            assert vol('cat', path) == data
        images = {}
        for name in names:
            d = plistlib.loads(volume(PRISTINE, 'cat', '/System/Library/LaunchDaemons/' + name))
            path = d.get('Program', d.get('ProgramArguments', [None])[0])
            data = vol('cat', path)
            original = volume(PRISTINE, 'cat', path)
            assert data == original, 'Firmware service binary modified: ' + path
            images[path] = {'sha256': sha(data), 'bytes': len(data)}
        save(OUT / 'service-images.json', images)
        save(OUT / 'service-configuration.json', {'default_firmware_startup': default_services,
             'plists': names, 'diagnostic_output_redirected': True})
        print('Installed original service plists on', partition, flush=True)

def gpu_trace(enabled, shader_only=False, profile_only=False):
    """Reversible, bounded GLD tracing in the native rendering services."""
    if (OUT / 'active-console.json').exists():
        raise RuntimeError('Reboot the native console before changing trace configuration')
    target = OUT / ('gpu-trace-' + datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ'))
    target.mkdir(mode=0o700)
    state_path = OUT / 'gpu-trace-state.json'
    state = json.loads(state_path.read_text()) if state_path.exists() else {'original': {}}
    paths = ['/System/Library/LaunchDaemons/com.apple.' + name + '.plist'
             for name in ('backboardd', 'SpringBoard')]
    report = {'enabled': enabled, 'shader_only': enabled and shader_only,
              'profile_only': enabled and profile_only,
              'files': {}, 'readback_verified': False}
    with ums() as partition:
        checker = OUT / 'reference/hfsprogs/sbin/fsck.hfsplus'
        checked = subprocess.run([str(checker), '-fn', str(partition)],
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (target / 'volume-check.log').write_bytes(checked.stdout)
        if checked.returncode:
            raise RuntimeError('Native volume must be clean before changing rendering trace configuration')
        version = plistlib.loads(volume(partition, 'cat', '/System/Library/CoreServices/SystemVersion.plist'))
        if version.get('ProductBuildVersion') != '10B329':
            raise RuntimeError('Rendering trace configuration requires the selected iOS6 profile')
        pending = []
        for path in paths:
            before = volume(partition, 'cat', path)
            config = plistlib.loads(before)
            absent = 'EnvironmentVariables' not in config
            environment = dict(config.get('EnvironmentVariables', {}))
            if enabled and path not in state['original']:
                state['original'][path] = {'value': environment.get('NEXUS7_GL_TRACE'), 'absent': absent}
            if enabled:
                environment['NEXUS7_GL_TRACE'] = 'profile' if profile_only else 'shaders' if shader_only else '1'
            else:
                original = state['original'].get(path)
                if original is None:
                    raise RuntimeError('No saved original rendering trace state for ' + path)
                if original['value'] is None:
                    environment.pop('NEXUS7_GL_TRACE', None)
                else:
                    environment['NEXUS7_GL_TRACE'] = original['value']
            if not enabled and not environment and state['original'][path]['absent']:
                config.pop('EnvironmentVariables', None)
            else:
                config['EnvironmentVariables'] = environment
            backup = target / (Path(path).name + '.before')
            backup.write_bytes(before)
            data = plistlib.dumps(config, fmt=plistlib.FMT_BINARY if before.startswith(b'bplist00') else plistlib.FMT_XML,
                                  sort_keys=False)
            source = target / Path(path).name
            source.write_bytes(data)
            pending.append((source, path, data))
            report['files'][path] = {'before_sha256': sha(before), 'after_sha256': sha(data), 'backup': str(backup)}
        save(state_path, state)
        mobile = importlib.import_module('mobilefb')
        old_output = mobile.OUT
        mobile.OUT = target
        try:
            report['catalog'] = mobile.catalog_backup(partition, paths)
        finally:
            mobile.OUT = old_output
        for source, path, data in pending:
            volume(partition, 'add', source, path)
            volume(partition, 'chmod', '644', path)
            volume(partition, 'chown', '0:0', path)
            if volume(partition, 'cat', path) != data:
                raise RuntimeError('Rendering trace plist readback mismatch: ' + path)
        report['readback_verified'] = True
        state['enabled'] = enabled
        save(state_path, state)
        save(target / 'results.json', report)
    print('Native rendering trace ' + ('enabled: ' if enabled else 'restored: ') + str(target), flush=True)

def collect(selected=()):
    if selected and (len(selected)>8 or len(set(selected))!=len(selected) or any(
        not re.fullmatch(r'/private/var/tmp/nexus7-[A-Za-z0-9_.-]+\.log',path) for path in selected)):
        raise ValueError('Select up to eight distinct /private/var/tmp/nexus7-*.log files')
    target = OUT / ('logs-' + datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ'))
    target.mkdir()
    with ums() as partition:
        records = {}
        if selected:
            for path in selected:
                data=volume(partition,'cat',path)
                if data.strip()==b'No such file or directory':
                    records[path]={'read_error':'Diagnostic file is absent','readback_verified':False}
                    save(target/'manifest.json',records)
                    continue
                if len(data)>4*1024*1024 or volume(partition,'cat',path)!=data:
                    raise RuntimeError('Diagnostic log exceeds bound or changed during UMS readback: '+path)
                dest=target/Path(path).name;dest.write_bytes(data)
                records[path]={'file':str(dest),'sha256':sha(data),'bytes':len(data),'readback_verified':True}
                save(target/'manifest.json',records)
            print('Collected selected diagnostic logs:',target,flush=True)
            return target
        for directory in ('/private/var/tmp', '/private/var/log/asl',
                          '/private/var/mobile/Library/Logs/CrashReporter'):
            listing = volume(partition, 'ls', directory).decode(errors='replace')
            (target / (Path(directory).name + '-listing.txt')).write_text(listing)
            for line in listing.splitlines():
                fields = line.split()
                if len(fields) < 7 or not fields[0].startswith('100'):
                    continue
                name = fields[-1]
                if not (name.startswith(('nexus7-setup-', 'nexus7-sample-', 'nexus7-screen-',
                                         'nexus7-surface-', 'nexus7-lcd-', 'nexus7-awake.')) or
                        name.endswith(('.asl', '.crash', '.plist'))):
                    continue
                path = directory + '/' + name
                try:
                    data = volume(partition, 'cat', path)
                except RuntimeError as error:
                    records[path] = {'read_error': str(error)}
                    save(target / 'manifest.json', records)
                    continue
                dest = target / (Path(directory).name + '-' + name)
                dest.write_bytes(data)
                records[path] = {'file': str(dest), 'sha256': sha(data), 'bytes': len(data)}
                save(target / 'manifest.json', records)
        save(target / 'manifest.json', records)
    print('Collected service logs:', target, flush=True)

def check_volume(repair=False):
    checker = OUT / 'reference/hfsprogs/sbin/fsck.hfsplus'
    assert checker.is_file(), 'Stage the verified host HFS checker first'
    with ums() as partition:
        result = subprocess.run([str(checker), '-fn', str(partition)],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (OUT / 'volume-check.log').write_bytes(result.stdout)
        save(OUT / 'volume-check.json', {'partition': str(partition),
             'read_only': True, 'returncode': result.returncode,
             'checker_sha256': sha(checker.read_bytes())})
        print(result.stdout.decode(errors='replace'), flush=True)
        if repair:
            stamp = str(time.time_ns())
            backup = OUT / ('volume-metadata-' + stamp + '.hfs')
            with partition.open('rb', buffering=0) as disk, backup.open('w+b') as saved:
                disk.seek(1024)
                header = disk.read(512)
                assert header[:2] in (b'H+', b'HX')
                block, total = struct.unpack_from('>II', header, 40)
                size = block * total
                ranges = [(0, 4096), (size-4096, 4096)]
                for fork in (112, 192, 272, 352, 432):
                    for n in range(8):
                        begin, count = struct.unpack_from('>II', header, fork+16+n*8)
                        if count:
                            ranges.append((begin*block, count*block))
                saved.truncate(size)
                for begin, count in ranges:
                    assert 0 <= begin <= size-count
                    disk.seek(begin)
                    saved.seek(begin)
                    # Bound metadata reads on U-Boot's USB storage link.
                    # A failed or incomplete read must still stop the
                    # repair before fsck is allowed to modify the volume.
                    remaining = count
                    while remaining:
                        data = disk.read(min(remaining, 64*1024))
                        if not data:
                            raise RuntimeError('Incomplete HFS metadata backup')
                        saved.write(data)
                        remaining -= len(data)
                saved.flush()
                os.fsync(saved.fileno())
            # Retain readable overlapping files before the checker repairs
            # their extents; preserve explicit read errors for damaged ones.
            overlap_backups = {}
            for path in re.findall(r'Overlapped extent allocation \(id = \d+, ([^)]+)\)',
                                   result.stdout.decode(errors='replace')):
                try:
                    data = volume(partition, 'cat', path)
                    target = OUT / (Path(path).name + '-' + stamp + '.backup')
                    target.write_bytes(data)
                    overlap_backups[path] = {'file': str(target), 'sha256': sha(data)}
                except RuntimeError as error:
                    overlap_backups[path] = {'read_error': str(error)}
            fixed = subprocess.run([str(checker), '-fy', str(partition)],
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            (OUT / 'volume-repair.log').write_bytes(fixed.stdout)
            print(fixed.stdout.decode(errors='replace'), flush=True)
            checked = subprocess.run([str(checker), '-fn', str(partition)],
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            (OUT / 'volume-repair-check.log').write_bytes(checked.stdout)
            print(checked.stdout.decode(errors='replace'), flush=True)
            save(OUT / 'volume-repair.json', {'partition': str(partition),
                 'metadata_backup': str(backup), 'metadata_ranges': ranges,
                 'overlapping_file_backups': overlap_backups,
                 'repair_returncode': fixed.returncode, 'check_returncode': checked.returncode})
            assert checked.returncode == 0, 'HFS repair did not pass its independent recheck'
        else:
            assert result.returncode == 0, 'HFS check failed; see volume-check.log and use setup-volume-repair'

def install_board_configuration(partition, records):
    # Hardware model selects the native audio routing database. UIKit still
    # uses the installed iPad mini resources and its original display config.
    directory = '/System/Library/CoreServices/SpringBoard.app/'
    data = volume(PRISTINE, 'cat', directory + 'P105AP.plist')
    present = {line.split()[-1] for line in volume(partition, 'ls', directory).decode().splitlines()
               if line.split()}
    for name in ('nvidia,tegra30.plist', 'K93AP.plist'):
        path = directory + name
        source = OUT / 'stage' / name
        source.parent.mkdir(exist_ok=True)
        source.write_bytes(data)
        if path in records:
            assert sha(volume(partition, 'cat', path)) == records[path]['sha256']
            if records[path]['sha256'] == sha(data):
                continue
        else:
            record = {}
            if name in present:
                previous = volume(partition, 'cat', path)
                backup = source.with_suffix('.plist.backup')
                backup.write_bytes(previous)
                record.update(backup=str(backup), original_sha256=sha(previous))
            records[path] = record
        records[path].update(sha256=sha(data), source=str(source),
            purpose='Original iPad mini SpringBoard configuration for the single-Codec board profile')
        save(OUT / 'installed.json', records)
        volume(partition, 'add', source, path)
        volume(partition, 'chmod', '644', path)
        volume(partition, 'chown', '0:0', path)
        assert volume(partition, 'cat', path) == data

def install_profile():
    records = json.loads((OUT / 'installed.json').read_text())
    with ums() as partition:
        mobile = importlib.import_module('mobilefb')
        previous = mobile.OUT
        mobile.OUT = OUT
        try:
            metadata = mobile.catalog_backup(partition,
                ['/System/Library/CoreServices/SpringBoard.app/K93AP.plist'])
        finally:
            mobile.OUT = previous
        install_board_configuration(partition, records)
        save(OUT / 'profile-install.json', {'catalog_backup': metadata,
             'audio_route_profile': 'K93AP', 'springboard_config_source': 'P105AP.plist'})
    print('Installed native SpringBoard configuration for K93 audio profile', flush=True)

def quick_reboot_payload():
    code = struct.pack('<7I', 0xe3a00000, 0xe3a0c024, 0xef000080,
                       0xe3a00b01, 0xe3a0c037, 0xef000080, 0xeafffffe)
    size = 256 + len(code)
    header = struct.pack('<7I', 0xfeedface, 12, 9, 2, 3, 196, 0)
    pagezero = struct.pack('<II16s8I', 1, 56, b'__PAGEZERO', 0, 4096,
                           0, 0, 0, 0, 0, 0)
    segment = struct.pack('<II16s8I', 1, 56, b'__TEXT', 0x1000, 4096,
                          0, size, 7, 5, 0, 0)
    registers = [0] * 17
    registers[15] = 0x1100
    thread = struct.pack('<21I', 5, 84, 1, 17, *registers)
    payload = (header + pagezero + segment + thread).ljust(256, b'\0') + code
    return payload


def install_campaign(source):
    source = Path(source).resolve()
    data = source.read_bytes()
    if not 1 <= len(data) <= 16384 or not data.startswith(b'#!/bin/bash\n') or b'\0' in data:
        raise ValueError('Campaign must be a bash payload of at most16KiB')
    data.decode('ascii')
    target = OUT / ('campaign-' + str(time.time_ns()))
    target.mkdir()
    frozen = target / 'nexus7-campaign.sh'
    frozen.write_bytes(data)
    run('bash', '-n', frozen)
    helper = target / 'nexus7-quick-reboot'
    helper.write_bytes(quick_reboot_payload())
    path = '/usr/libexec/nexus7-performance-campaign'
    reboot_path = '/usr/libexec/nexus7-quick-reboot'
    files = [(frozen, path), (helper, reboot_path)]
    report = {'source': str(source), 'frozen': str(frozen), 'sha256': sha(data),
              'destination': path, 'files': {}, 'readback_verified': False}
    save(target / 'installed.json', report)
    with ums() as partition:
        version = plistlib.loads(volume(partition, 'cat', '/System/Library/CoreServices/SystemVersion.plist'))
        if version.get('ProductBuildVersion') != '10B329':
            raise RuntimeError('Unexpected firmware for the native campaign')
        previous_files = {}
        for payload, destination in files:
            before = volume(partition, 'cat', destination)
            previous_files[destination] = before
            record = {'source': str(payload), 'sha256': sha(payload.read_bytes()), 'readback_verified': False}
            if before.strip() != b'No such file or directory':
                backup = target / ('previous-' + payload.name)
                backup.write_bytes(before)
                record.update(previous_sha256=sha(before), backup=str(backup))
            report['files'][destination] = record
        mobile = importlib.import_module('mobilefb')
        previous = mobile.OUT
        mobile.OUT = target
        try:
            report['catalog'] = mobile.catalog_backup(partition, [path, reboot_path])
        finally:
            mobile.OUT = previous
        save(target / 'installed.json', report)
        for payload, destination in files:
            content = payload.read_bytes()
            if previous_files[destination] != content:
                volume(partition, 'add', payload, destination)
            volume(partition, 'chmod', '755', destination)
            volume(partition, 'chown', '0:0', destination)
            if volume(partition, 'cat', destination) != content or volume(partition, 'cat', destination) != content:
                raise RuntimeError('Native campaign readback mismatch: ' + destination)
            report['files'][destination]['readback_verified'] = True
            save(target / 'installed.json', report)
        report['readback_verified'] = True
        report['quick_reboot'] = {'destination': reboot_path,
            'sha256': sha(helper.read_bytes()), 'readback_verified': True}
        save(target / 'installed.json', report)
    report['ums_released'] = True
    save(target / 'installed.json', report)
    save(OUT / 'campaign-installed.json', report)
    print('Installed verified native campaign:', path, flush=True)


def install_payloads(scripts=()):
    if scripts:
        if len(scripts) != 1:
            raise ValueError('setup-payload-install accepts one native bash campaign')
        return install_campaign(scripts[0])
    state = OUT / 'installed.json'
    records = json.loads(state.read_text())
    with ums() as partition:
        for name in ('nexus7-guarded-probe', 'nexus7-task-sample'):
            path = '/usr/libexec/' + name
            assert path in records
            assert sha(volume(partition, 'cat', path)) == records[path]['sha256']
            source = OUT / 'payload' / name
            data = source.read_bytes()
            if sha(data) == records[path]['sha256']:
                continue
            records[path].update(sha256=sha(data), source=str(source))
            save(state, records)
            volume(partition, 'add', source, path)
            volume(partition, 'chmod', '755', path)
            volume(partition, 'chown', '0:0', path)
            assert volume(partition, 'cat', path) == data
    print('Updated native diagnostic payloads; service configuration retained', flush=True)

def restore_migration_cache():
    retry = json.loads((OUT / 'migration-retry.json').read_text())
    path = retry['path']
    key = retry['removed_key']
    assert key == 'BKDataMigratorLastSystemVersion'
    with ums() as partition:
        original = volume(partition, 'cat', path)
        preferences = plistlib.loads(original)
        preferences[key] = retry['previous_value']
        source = OUT / 'stage/backboardd-migration-complete.plist'
        data = plistlib.dumps(preferences, fmt=plistlib.FMT_BINARY)
        source.write_bytes(data)
        volume(partition, 'add', source, path)
        volume(partition, 'chmod', '600', path)
        volume(partition, 'chown', '501:501', path)
        assert volume(partition, 'cat', path) == data
        save(OUT / 'migration-cache-restored.json', {'path': path, 'key': key,
             'value': retry['previous_value'], 'from_native_preferences_backup': retry['backup']})
    print('Restored native migration completion cache; next boot validates Setup', flush=True)

def is_reboot_command(text):
    return re.search(r'(?:^|&&\s*)(?:exec\s+)?(?:/private/var/tmp/nexus7-setup-reboot|/sbin/nexus7-reboot|/usr/libexec/nexus7-quick-reboot)$', text) is not None

def staged_shell_lines(variable, value, marker):
    readback="printf '\\n"+marker+"=%s\\n' \"$"+variable+'\"'
    combined=variable+'='+shlex.quote(value)+'; '+readback
    if len(combined)<=900:
        return [combined]
    # The target's canonical TTYHOG is 1024 bytes. Split quoted assignments
    # well below that limit, then verify the entire reconstructed value before
    # executing it. Even a chunk made entirely of quotes fits one input line.
    lines=[]
    for offset in range(0,len(value),128):
        prefix=variable+'='+(('"$'+variable+'"') if offset else '')
        lines.append(prefix+shlex.quote(value[offset:offset+128]))
    return lines+[readback]


def command(c, text, timeout=30):
    assert '\n' not in text and '\r' not in text and len(text) < 1800
    marker = 'N7_SETUP_DONE_' + str(time.monotonic_ns())
    rebooting = is_reboot_command(text)
    if not rebooting:
        # GPU/display work can delay the polled UART receiver long enough to
        # lose input. Read back the complete staged command before executing
        # it: a trailing successful printf alone cannot establish delivery.
        execution = ('n7_debug_reply=; eval "$n7_debug_cmd"; n7_debug_rc=$?; '
                     'n7_debug_reply="' + marker + ' status=$n7_debug_rc"; '
                     "printf '\\n%s\\n' \"$n7_debug_reply\"")
        # Verify the execution wrapper as well as the command. Only the short
        # final eval is sent without a readback, so a dropped wrapper suffix
        # cannot silently discard the saved status/completion token.
        for variable, value in (('n7_debug_cmd', text), ('n7_debug_exec', execution)):
            for attempt in range(3):
                staged = 'N7_SETUP_STAGED_' + str(time.monotonic_ns())
                for line in staged_shell_lines(variable,value,staged):
                    c.line(line)
                received = b''
                until = time.monotonic() + 20
                while time.monotonic() < until:
                    received += c.read(.2)
                    if b'U-Boot SPL' in received or U.PROMPT.search(received):
                        if not U.PROMPT.search(received):
                            received += c.wait_prompt(30)
                        c.userland = False
                        U.watchdog_stop(c)
                        save(OUT / 'command-reset.json', {'command': text,
                            'unexpected_reset': True, 'during_readback': True,
                            'watchdog': b'Reset cause: WATCHDOG' in received,
                            'bootloader_recovered': True})
                        raise RuntimeError('Device reset before the diagnostic command was verified')
                    normalized = received.replace(b'\r', b'')
                    normalized = re.sub(rb'\[tegra-usb\] Mux [^\n]*\n',b'',normalized)
                    expected = b'\n' + staged.encode() + b'=' + value.encode('ascii') + b'\n'
                    if expected in normalized and PROMPT.search(received):
                        break
                else:
                    print('UART command readback mismatch; retry', attempt+1, flush=True)
                    c.write(b'\x03\r\n')
                    continue
                break
            else:
                raise RuntimeError('UART did not preserve the diagnostic command; nothing was deliberately executed')
    c.line(text if rebooting else 'eval "$n7_debug_exec"')
    data = b''
    end = time.monotonic() + timeout
    queries = 0
    last_query = 0
    while time.monotonic() < end:
        data += c.read(.2)
        if not rebooting and (b'U-Boot SPL' in data or b'Reset cause:' in data):
            # Keep the reset cause before releasing the console. Closing at
            # the SPL banner can lose the rest of the boot and its watchdog
            # diagnosis, and leaves an inherited watchdog running in U-Boot.
            recovered=False
            try:
                if not U.PROMPT.search(data):
                    data += c.wait_prompt(30)
                c.userland = False
                U.watchdog_stop(c)
                recovered=True
            except TimeoutError:
                pass
            save(OUT / 'command-reset.json', {'command': text, 'unexpected_reset': True,
                'watchdog': b'Reset cause: WATCHDOG' in data,
                'bootloader_recovered': recovered})
            print(data.decode(errors='replace'), flush=True)
            raise RuntimeError('Device reset while executing userland command: ' + text)
        if rebooting and U.PROMPT.search(data):
            c.userland = False
            U.watchdog_stop(c)
            save(OUT / 'reboot.json', {'expected_reset': True, 'mode': 'uboot'})
            print(data.decode(errors='replace'), flush=True)
            return data
        # UART kernel logging may split the exit status or follow the prompt.
        # The command echo contains literal \\n, so only the executed printf
        # can place this marker immediately after a real line break.
        if (re.search(rb'[\r\n]' + marker.encode() + rb' status=[0-9]+(?:[\r\n]|$)', data)
                and PROMPT.search(data)):
            print(data.decode(errors='replace'), flush=True)
            return data
        if (not rebooting and PROMPT.search(data) and queries<3 and
                time.monotonic()-last_query>=5):
            # A kernel printf can interleave inside the completion token.
            # Ask bash for its saved result; never replay an already executed
            # command. The reply was cleared before eval and carries this
            # invocation's unique token only after eval has actually returned.
            c.line("printf '\\n%s\\n' \"$n7_debug_reply\"")
            queries += 1
            last_query = time.monotonic()
            end = max(end,last_query+10)
    print(data.decode(errors='replace'), flush=True)
    raise TimeoutError('Userland command timed out: ' + text)

def inspect(commands):
    with (OUT / 'inspect-console.log').open('ab') as log:
        c = Console(PORT, log)
        try:
            c.write(b'\x03\r\n')
            data = b''
            end = time.monotonic() + 15
            retry = time.monotonic() + 1
            while time.monotonic() < end:
                data += c.read(.2)
                if U.PROMPT.search(data) or PROMPT.search(data):
                    break
                if time.monotonic() >= retry:
                    c.write(b'\r\n')
                    retry = time.monotonic() + 1
            print(data.decode(errors='replace'), flush=True)
            if U.PROMPT.search(data):
                if commands and not all(re.fullmatch(r'md\.l [0-9a-fA-F]+ [0-9a-fA-F]+', s) for s in commands):
                    raise RuntimeError('Only read-only md.l commands are accepted in U-Boot')
                for text in commands or ('version', 'bdinfo', 'printenv bootcmd bootdelay', 'part list mmc 0'):
                    print(c.command(text).decode(errors='replace'), flush=True)
                save(OUT / 'device-state.json', {'mode': 'uboot'})
            elif PROMPT.search(data):
                c.prepare_shell()
                for text in commands or ['uname -a', 'ps -ax', 'ls /System/Library/LaunchDaemons',
                                         'cat /private/var/log/syslog | tail -60']:
                    command(c, text, timeout=90)
                save(OUT / 'device-state.json', {'mode': 'userland'})
            else:
                raise RuntimeError('No recognized console prompt; inspect saved UART evidence')
        finally:
            c.close()

def guarded_payload():
    stage = OUT / 'payload'
    stage.mkdir(exist_ok=True)
    sources = ['nexus7-guarded-probe.c', 'nexus7-guarded-probe.S', 'nexus7-init.S']
    for name in sources:
        run('clang', '-target', 'armv7-apple-ios6.0', '-marm', '-Os', '-ffreestanding',
            '-fno-builtin', '-fno-stack-protector', '-Wall', '-Wextra', '-Werror',
            '-c', ROOT / 'tools/payload' / name, '-o', stage / (name + '.o'))
    cctools = Path(os.environ.get('NEXUS7_CCTOOLS',
        '/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))
    # Export-only link stub: the device resolves all imports against its
    # original libSystem. This file is never installed on the rootfs.
    imports = ['_mach_task_self_', '_mach_port_allocate', '_mach_port_insert_right',
        '_mach_port_destroy', '_mach_port_deallocate', '_task_set_exception_ports',
        '_mach_msg', '_memset', '_task_for_pid', '_task_threads', '_task_info',
        '_thread_get_state', '_thread_info', '_vm_read_overwrite', '_vm_deallocate',
        '_printf', '_mach_absolute_time', '_mach_timebase_info', '_mk_timer_create',
        '_mk_timer_arm', '_mk_timer_destroy', '_dlopen', '_dlsym', '_fflush', 'dyld_stub_binder']
    stub = stage / 'guard-link-only'
    stub.mkdir(exist_ok=True)
    (stub / 'System.S').write_text('.syntax unified\n.arm\n.text\n' + ''.join(
        '.globl ' + name + '\n' + name + ':\n bx lr\n' for name in imports))
    run('clang', '-target', 'armv7-apple-ios6.0', '-c', stub / 'System.S', '-o', stub / 'System.o')
    run(cctools / 'arm-apple-darwin11-ld', '-arch', 'armv7', '-dylib',
        '-undefined', 'dynamic_lookup',
        '-iphoneos_version_min', '6.0', '-install_name', '/usr/lib/libSystem.B.dylib',
        stub / 'System.o', '-o', stub / 'System.dylib')
    run(cctools / 'arm-apple-darwin11-ld', '-arch', 'armv7', '-iphoneos_version_min', '6.0',
        '-e', '_main', *(stage / (name + '.o') for name in sources), stub / 'System.dylib',
        '-o', stage / 'nexus7-guarded-probe')
    save(stage / 'guarded-probe.json', {'binary_sha256': sha((stage / 'nexus7-guarded-probe').read_bytes()),
        'source_sha256': {name: sha((ROOT / 'tools/payload' / name).read_bytes()) for name in sources}})

def sample_payload():
    stage = OUT / 'payload'
    name = 'nexus7-task-sample'
    source = ROOT / 'tools/payload' / (name + '.c')
    run('clang', '-target', 'armv7-apple-ios6.0', '-marm', '-Os', '-ffreestanding',
        '-fno-builtin', '-fno-stack-protector', '-Wall', '-Wextra', '-Werror',
        '-c', source, '-o', stage / (name + '.o'))
    cctools = Path(os.environ.get('NEXUS7_CCTOOLS',
        '/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))
    run(cctools / 'arm-apple-darwin11-ld', '-arch', 'armv7', '-iphoneos_version_min', '6.0',
        '-e', '_main', stage / (name + '.o'), stage / 'guard-link-only/System.dylib',
        '-o', stage / name)
    save(stage / (name + '.json'), {'binary_sha256': sha((stage / name).read_bytes()),
         'source_sha256': sha(source.read_bytes()), 'link_stub_deployed': False})

def build():
    cpus=int(os.environ.get('NEXUS7_SETUP_CPUS','1'))
    if cpus not in (1,2,3,4):
        raise ValueError('NEXUS7_SETUP_CPUS must be between 1 and 4')
    if cpus>1 and os.environ.get('NEXUS7_SETUP_REBUILD')!='1':
        raise RuntimeError('Use tools/run-nexus7.sh smp-setup-build to rebuild the SMP Setup kernel')
    guarded_payload()
    sample_payload()
    # Use the hardware-tested watchdog kernel, without touching GPU's active output.
    source = ROOT / 'build/watchdog/output/mach_kernel'
    if (OUT / 'kernel-build/output/mach_kernel').exists():
        source = OUT / 'kernel-build/output/mach_kernel'
    if os.environ.get('NEXUS7_SETUP_REBUILD') == '1':
        run(sys.executable, ROOT / 'tools/tests/test-iokit-interrupt-map.py')
        snapshot = OUT / 'kernel-source'
        snapshot.mkdir(exist_ok=True)
        for name in ('xnu', 'tools'):
            shutil.copytree(ROOT / name, snapshot / name, dirs_exist_ok=True,
                            ignore=shutil.ignore_patterns('__pycache__'))
        conf = snapshot / 'xnu/iokit/conf/MASTER.arm.tegra30_nexus7'
        conf.write_text(conf.read_text().replace('options TEGRA30_GRAPHICS', '# setup: GPU excluded'))
        # Preserve the board's IONetworkStack and SDIO Wi-Fi selections.
        conf.write_text(conf.read_text().replace('options TEGRA30_LEGACY_DISPLAY',
                                                'options MOBILE_FRAMEBUFFER'))
        with conf.open('a') as f:
            f.write('\noptions TEGRA30_USERLAND\n')
        env = os.environ.copy()
        env.update(NEXUS7_OBJROOT=str(OUT / 'kernel-objects'),
                   NEXUS7_BUILD_ROOT=str(OUT / 'kernel-build'),
                   NEXUS7_MIG=str(ROOT / 'build/host-mig'))
        with (OUT / 'kernel-build-console.log').open('wb') as log:
            run(snapshot / 'tools/build-nexus7.sh', env=env, stdout=log, stderr=subprocess.STDOUT)
        source = OUT / 'kernel-build/output/mach_kernel'
        linked = (OUT / 'kernel-objects/DEVELOPMENT_ARM_TEGRA30_NEXUS7/link.filelist').read_text()
        assert 'Tegra30MobileFramebuffer.cpo' in linked and 'Tegra30LCD.cpo' in linked
        assert 'Tegra30Display.cpo' not in linked and 'Tegra30Graphics.cpo' not in linked
        save(OUT / 'kernel-source.json', {'snapshot': str(snapshot), 'gpu_compiled': False,
                                         'display_backend': 'Tegra30LCD / IOMobileFramebuffer',
                                         'kernel_sha256': sha(source.read_bytes())})
    if source.parent == OUT / 'kernel-build/output':
        run(sys.executable, ROOT / 'tools/tests/test-vfs-label-layout.py',
            '--kernel', source.with_name('mach_kernel.sys'),
            '--objects', OUT / 'kernel-objects/DEVELOPMENT_ARM_TEGRA30_NEXUS7',
            '--report', OUT / 'vfs-label-layout.json')
    target = OUT / 'bundle'
    target.mkdir(exist_ok=True)
    shim = OUT / 'shim'
    sys.path.insert(0,str(ROOT / 'tools/gpu'))
    from firmware_board import native_board_profile
    board = native_board_profile((ROOT / 'boot/device-tree/nexus7.dts').read_text())
    profile = OUT / 'native-firmware.dts'
    profile.write_text(board)
    tree = OUT / 'native-firmware.adt'
    run(sys.executable, ROOT / 'tools/build-device-tree.py', '--board', profile,
        '--uart', '0x70006000', '--out', tree)
    run(ROOT / 'tools/build-xnu-shim.sh', env=dict(os.environ, SHIM_PLATFORM='nexus7',
        SHIM_UART_PHYS='0x70006000', SHIM_OUT=str(shim), SHIM_BOARD=str(profile)))
    run(sys.executable, ROOT / 'tools/package-xnu-boot.py', '--kernel', source,
        '--shim', shim / 'xnu-shim.bin', '--kernel-uart', 'UARTA',
        '--device-tree', tree,
        '--memory-mib', os.environ.get('NEXUS7_MEMORY_MIB', '1024'), '--bootargs',
        '-v debug=0x8 keepsyms=1 serial=6 rd=disk0s2 init=/usr/libexec/nexus7-init '
        f'nexus7_user_darwin=13 launchctl_enforce_codesign=0 cpus={cpus} n7g=0 nexus7_display=0 '
        f'nexus7_lcd=1 nexus7_lcd_cold=1 nexus7_mobilefb=1 nexus7_setup_trace=1',
        '--out', target)
    manifest = json.loads((target / 'manifest.json').read_text())
    save(OUT / 'build.json', {'source_bundle': str(source), 'manifest': manifest,
                            'configured_cpus': cpus,
                            'firmware_product_type': 'iPad2,5',
                            'firmware_audio_route_profile': 'K93AP',
                            'kernel_rebuilt': source.parent == OUT / 'kernel-build/output',
                            'gpu_artifacts_modified': False})
    print('Packaged isolated native-service test:', target, flush=True)

def test():
    active = OUT / 'active-console.json'
    if active.exists():
        record = json.loads(active.read_text())
        try:
            os.kill(record['pid'], 0)
        except ProcessLookupError:
            active.unlink()
        else:
            raise RuntimeError('Setup console is already active: PID ' + str(record['pid']))
    bundle = Path(os.environ.get('NEXUS7_SETUP_BUNDLE', str(OUT / 'bundle'))).resolve()
    if bundle == OUT / 'bundle' and not (bundle / 'manifest.json').exists():
        build()
    transport=os.environ.get('NEXUS7_SETUP_TRANSPORT','fastboot')
    if transport not in ('fastboot','serial','auto'):
        raise ValueError('NEXUS7_SETUP_TRANSPORT must be fastboot, serial or auto')
    manifest = json.loads((bundle / 'manifest.json').read_text())
    boot_cpus=os.environ.get('NEXUS7_SETUP_BOOT_CPUS')
    if boot_cpus is not None:
        if boot_cpus not in ('1','2','3','4'):
            raise ValueError('NEXUS7_SETUP_BOOT_CPUS must be between 1 and 4')
        if len(re.findall(r'(?:^| )cpus=[1-4](?= |$)',manifest['bootargs']))!=1:
            raise RuntimeError('CPU diagnostic override requires one explicit CPU count')
        manifest['bootargs']=re.sub(r'(?<!\S)cpus=[1-4](?!\S)','cpus='+boot_cpus,manifest['bootargs'])
    recovery=os.environ.get('NEXUS7_SETUP_RECOVERY','0')
    if recovery not in ('0','1'):
        raise ValueError('NEXUS7_SETUP_RECOVERY must be 0 or 1')
    if recovery=='1':
        # The installed console helper execs interactive bash directly as PID1.
        # It never remounts root writable or starts launchd's service writers.
        original='init=/usr/libexec/nexus7-init'
        if manifest['bootargs'].split().count(original)!=1:
            raise RuntimeError('Recovery requires the known Nexus7 init profile')
        manifest['bootargs']=manifest['bootargs'].replace(original,
            'init=/usr/libexec/nexus7-console-shell',1)
    for name, record in manifest['files'].items():
        assert sha((bundle / name).read_bytes()) == record['sha256'], name
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ')
    directory = OUT / stamp
    directory.mkdir()
    save(OUT / 'current-run.json', {'directory': str(directory)})
    queue = directory / 'commands.json'
    save(queue, [])
    with (directory / 'serial.log').open('wb') as log:
        c = Console(PORT, log)
        save(active, {'pid': os.getpid(), 'directory': str(directory)})
        try:
            print(c.connect(interrupt=True).decode(errors='replace'), flush=True)
            U.ensure_upload(c, bundle / 'xnu-shim.bin', 0x88000000, transport)
            size = U.ensure_upload(c, bundle / 'xnu-kernel', 0x92000000, transport, force=True)
            dt_size = U.ensure_upload(c, bundle / 'xnu-device-tree.adt', 0x91000000, transport)
            fb = U.framebuffer_arguments(c, manifest)
            U.watchdog_start(c, 45)
            U.set_boot_arguments(c, manifest['bootargs'])
            memory = manifest['memory_mib'] * 1024**2
            c.line(f'go 88000000 92000000 {size:x} {memory:08x} "${{xnu_args}}" 91000000 {dt_size:x}{fb}')
            data = b''
            end = time.monotonic() + 180
            prompt_retry=0
            while time.monotonic() < end:
                chunk = c.read(.2)
                if chunk:
                    data += chunk
                    sys.stdout.buffer.write(chunk)
                    sys.stdout.buffer.flush()
                if PROMPT.search(data):
                    break
                # SMP kernel output can split bash's first prompt. Once its
                # exec banner proves the console job exists, a blank line
                # requests another prompt without rebooting the live system.
                if b'[nexus7-shell] exec /bin/bash' in data and time.monotonic()>=prompt_retry:
                    c.write(b'\r\n');prompt_retry=time.monotonic()+2
                if b'shim: jumping to XNU' in data and U.PROMPT.search(data):
                    U.watchdog_stop(c)
                    raise RuntimeError('Kernel reset before userland prompt')
                if b'shim: ERROR:' in data and U.PROMPT.search(data):
                    raise RuntimeError('Boot shim rejected the bundle; device returned to U-Boot')
            assert PROMPT.search(data), 'No userland shell within 180 seconds'
            c.prepare_shell()
            # prepare_shell already disabled history expansion. Keep native
            # identity/process evidence in one fully read-back transaction.
            command(c, 'sysctl hw.machine kern.osrelease && ps -ax')
            save(directory / 'results.json', {'fastboot_ram_upload': True if transport=='fastboot' else False if transport=='serial' else None,
                                             'ram_upload_transport_requested': transport, 'userland_shell': True,
                                             'recovery_read_only_requested': recovery=='1',
                                             'manifest': manifest, 'serial_log': str(directory / 'serial.log')})
            completed = 0
            end = time.monotonic() + int(os.environ.get('NEXUS7_SETUP_SECONDS', '900'))
            reset_tail = b''
            while time.monotonic() < end:
                commands = json.loads(queue.read_text())
                if completed < len(commands):
                    command(c, commands[completed], timeout=90)
                    completed += 1
                    save(directory / 'completed.json', {'count': completed})
                    if is_reboot_command(commands[completed-1]):
                        save(directory / 'stopped.json', {'expected_reboot': True})
                        return
                else:
                    data = c.read(.2)
                    if data:
                        sys.stdout.buffer.write(data)
                        sys.stdout.buffer.flush()
                        # UART chunks may split both the SPL banner and the
                        # bootloader prompt. Preserve a bounded matching tail.
                        reset_tail = (reset_tail + data)[-4096:]
                        if b'U-Boot SPL' in reset_tail or U.PROMPT.search(reset_tail):
                            reset_data=reset_tail
                            if not U.PROMPT.search(reset_data):
                                reset_data+=c.wait_prompt(timeout=30)
                            c.userland=False
                            U.watchdog_stop(c)
                            save(directory / 'reset.json', {'unexpected_reset': True, 'completed': completed,
                                'watchdog': b'Reset cause: WATCHDOG' in reset_data,
                                'bootloader_recovered': True})
                            raise RuntimeError('Device reset during Setup observation')
        finally:
            c.close()
            (OUT / 'active-console.json').unlink(missing_ok=True)

def stop_console():
    active = OUT / 'active-console.json'
    if not active.exists():
        print('No active Setup console', flush=True)
        return
    record = json.loads(active.read_text())
    process = Path('/proc') / str(record['pid']) / 'cmdline'
    if not process.exists():
        active.unlink(missing_ok=True)
        return
    arguments = process.read_bytes().split(b'\0')
    setup_watcher = b'setup-test' in arguments and any(a.endswith(b'/tools/setup-userland.py') for a in arguments)
    usb_watcher = b'usb-boot' in arguments and any(a.endswith(b'/tools/usb.py') for a in arguments)
    assert setup_watcher or usb_watcher
    os.kill(record['pid'], signal.SIGINT)
    end = time.monotonic() + 10
    while active.exists() and time.monotonic() < end:
        time.sleep(.1)
    assert not active.exists(), 'Setup console has not released its UART'
    save(Path(record['directory']) / 'stopped.json', {'console_released': True,
         'device_rebooted': False, 'reason': 'requested stop'})
    print('Setup console released; device left running', flush=True)

def enqueue(commands):
    active = OUT / 'active-console.json'
    if active.exists():
        record = json.loads(active.read_text())
        try:
            os.kill(record['pid'], 0)
        except ProcessLookupError:
            active.unlink()
        else:
            path = Path(record['directory']) / 'commands.json'
            items = json.loads(path.read_text())
            items.extend(commands)
            temp = path.with_suffix('.tmp')
            save(temp, items)
            temp.replace(path)
            print('Queued', len(commands), 'commands; console log:', path.parent / 'serial.log')
            return
    inspect(commands)

def debugger_reboot():
    # osfmk/kdp/kdp_serial.c framing; Ethernet/IPv4/UDP envelope is required
    # even for UART transport. KDP_HOSTREBOOT works before KDP_CONNECT.
    header = struct.pack('<BBHI', 19, 0, 8, 0)
    ip = struct.pack('!BBHHHBBHII', 0x45, 0, 36, 0, 0, 64, 17, 0, 0x01020304, 0xABADBABE)
    checksum = sum(struct.unpack('!10H', ip))
    while checksum >> 16:
        checksum = (checksum & 0xffff) + (checksum >> 16)
    ip = ip[:10] + struct.pack('!H', (~checksum) & 0xffff) + ip[12:]
    packet = bytes.fromhex('0200000000010200000000020800') + ip
    packet += struct.pack('!4H', 41139, 41139, 16, 0) + header
    framed = bytearray([0xfa])
    for byte in packet:
        framed.extend((0xfe, byte ^ 0xff) if byte in (0xfa, 0xfb, 0xfe, 10) else (byte,))
    framed.append(0xfb)
    with (OUT / 'debugger-reboot.log').open('ab') as log:
        c = Console(PORT, log)
        try:
            for byte in framed:
                c.write(bytes((byte,)))
                time.sleep(.001)
            data = c.read(2)
            c.write(b'\x03\r')
            data += c.wait_prompt(timeout=30)
            U.watchdog_stop(c)
            print(data.decode(errors='replace'), flush=True)
            save(OUT / 'debugger-reboot.json', {'mode': 'uboot', 'kdp_hostreboot': True})
        finally:
            c.close()

def binary_printf(data):
    """A compact binary stdout command; keep zero padding off the paced UART."""
    parts=[];at=0
    for zeros in re.finditer(b'\0{8,}',data):
        if zeros.start()>at:
            escaped=''.join('\\%03o'%byte for byte in data[at:zeros.start()])
            parts.append("printf '%b' "+shlex.quote(escaped))
        parts.append("printf '\\0%.0s' {1.."+str(zeros.end()-zeros.start())+"}")
        at=zeros.end()
    if at<len(data):
        parts.append("printf '%b' "+shlex.quote(''.join('\\%03o'%byte for byte in data[at:])))
    return '{ '+('; '.join(parts) if parts else ':')+'; }'

def reboot():
    # The installed native helper terminates writers and unmounts the volume.
    # Keep quick reset explicit for recovery of older, broken shutdown paths.
    if os.environ.get('NEXUS7_REBOOT_QUICK') != '1':
        # Replace the interactive shell: a parent waiting for this foreground
        # child defers its TERM trap while reboot waits for that parent to exit.
        commands = ['exec /sbin/nexus7-reboot']
    else:
        # A tiny static ARM executable: sync, then the same RB_QUICK syscall used
        # by watchdog-probe. No dependency on the firmware's absent reboot tool.
        payload = quick_reboot_payload()
        (OUT / 'reboot').write_bytes(payload)
        path = '/private/var/tmp/nexus7-setup-reboot'
        # Staging reads back this complete assignment, splitting it below
        # TTYHOG when needed. Keep execution in its separate short command.
        commands = [binary_printf(payload)+' > '+path]
        commands.append('chmod 755 ' + path + ' && ' + path)
    if (OUT / 'active-console.json').exists():
        enqueue(commands)
        return
    with (OUT / 'reboot-console.log').open('ab') as log:
        c = Console(PORT, log)
        try:
            c.write(b'\r')
            data = c.read(1)
            if U.PROMPT.search(data):
                U.watchdog_stop(c)
                return
            c.prepare_shell()
            for text in commands:
                command(c, text, timeout=120)
        finally:
            c.close()

def reference():
    project = Path('/home/xxiao/Projects/Project_iLEmu')
    old = project / 'work_repository/build/ilemu'
    source = project / 'work_repository/.cache-mem/20260921-iphone51-10A405/rootfs'
    target = OUT / 'reference'
    target.mkdir(exist_ok=True)
    executable = target / 'ilemu-old'
    if not executable.exists() or sha(executable.read_bytes()) != sha(old.read_bytes()):
        shutil.copy2(old, executable)
    clone = target / 'rootfs'
    if not (target / 'copied.json').exists():
        clone.mkdir(exist_ok=True)
        run('rsync', '-a', '--no-owner', '--no-group', '--exclude=.Trashes', '--exclude=/.file',
            str(source) + '/', str(clone) + '/')
        save(target / 'copied.json', {'source': str(source), 'isolated_rootfs': str(clone)})
    system = plistlib.loads((clone / 'System/Library/CoreServices/SystemVersion.plist').read_bytes())
    assert system['ProductBuildVersion'] == '10A405', system
    identity = {'old_executable': str(old), 'executable_sha256': sha(executable.read_bytes()),
                'mtime': old.stat().st_mtime, 'system': system, 'device': 'iPhone5,1',
                'isolated_rootfs': str(clone), 'source_rootfs_modified': False}
    save(target / 'identity.json', identity)
    argv = [str(executable), 'boot', '--rootfs', str(clone), '--device', 'iPhone5,1',
            '--display', 'headless', '--network', 'isolated', '--activation', 'unactivated',
            '--ticks', os.environ.get('NEXUS7_REFERENCE_TICKS', '20000000'),
            '--cores', '2', '--host-cache', str(target / 'host-cache'),
            '--frame-output', str(target / 'frame.png'), '--perf-summary',
            '--output', str(target / 'result.log')]
    save(target / 'command.json', argv)
    with (target / 'boot.log').open('wb') as log:
        result = subprocess.run(argv, stdout=log, stderr=subprocess.STDOUT, timeout=600)
    save(target / 'exit.json', {'returncode': result.returncode})
    print('Old iLEmu reference result:', target, 'status', result.returncode, flush=True)

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('action', choices=['setup-inspect', 'setup-build', 'setup-install', 'setup-test',
                                      'setup-stop',
                                      'setup-command', 'setup-reference', 'setup-collect', 'setup-clean',
                                      'setup-reboot', 'setup-retry-migration', 'setup-default-services',
                                      'setup-volume-check', 'setup-volume-repair', 'setup-payload-install',
                                      'setup-restore-migration-cache', 'setup-profile-install', 'setup-debugger-reboot',
                                      'setup-gpu-trace'])
parser.add_argument('commands', nargs='*')

def main():
    args = parser.parse_args()
    if args.action == 'setup-command':
        enqueue(args.commands)
    elif args.action == 'setup-gpu-trace':
        if args.commands not in (['enable'], ['enable-shaders'], ['enable-profile'], ['disable']):
            raise ValueError('setup-gpu-trace requires enable, enable-shaders, enable-profile or disable')
        gpu_trace(args.commands != ['disable'], args.commands == ['enable-shaders'], args.commands == ['enable-profile'])
    elif args.action == 'setup-stop':
        stop_console()
    elif args.action == 'setup-debugger-reboot':
        debugger_reboot()
    elif args.action == 'setup-reboot':
        reboot()
    elif args.action == 'setup-inspect':
        inspect(args.commands)
    elif args.action == 'setup-build':
        build()
    elif args.action == 'setup-test':
        test()
    elif args.action == 'setup-reference':
        reference()
    elif args.action in ('setup-install', 'setup-clean', 'setup-retry-migration', 'setup-default-services'):
        configured = OUT / 'service-configuration.json'
        retain_defaults = (args.action == 'setup-retry-migration' and configured.exists()
                           and json.loads(configured.read_text()).get('default_firmware_startup', False))
        install(clean=args.action == 'setup-clean',
                retry_migration=args.action == 'setup-retry-migration',
                default_services=args.action == 'setup-default-services' or retain_defaults)
    elif args.action == 'setup-collect':
        collect(args.commands)
    elif args.action in ('setup-volume-check', 'setup-volume-repair'):
        check_volume(repair=args.action == 'setup-volume-repair')
    elif args.action == 'setup-profile-install':
        install_profile()
    elif args.action == 'setup-payload-install':
        install_payloads(args.commands)
    elif args.action == 'setup-restore-migration-cache':
        restore_migration_cache()
    else:
        raise RuntimeError('Action not yet implemented: ' + args.action)

if __name__ == '__main__':
    main()
