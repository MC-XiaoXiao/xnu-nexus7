"""Firmware-specific native Lockdown patch; public entry is run-nexus7.sh."""
from pathlib import Path
import hashlib
import importlib
import json
import os
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/activation'
DAEMON = '/usr/libexec/lockdownd'
PROBE = '/usr/libexec/nexus7-activation-probe'
ORIGINAL_SHA = '04d029e707cae62d09029a87ac9051b911a484870a0dc172d070bb42e631433f'
# iPad2,5 10B329: dealwith_activation's development-board predicate call.
# Preserve DisableHactivation, the native setters, cache, notifications and ABI.
PATCH_OFFSET = 0xe226
BEFORE = bytes.fromhex('0cf03bfd')
AFTER = bytes.fromhex('012000bf')  # movs r0, #1; nop (Thumb)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def save(name, value):
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / name).write_text(json.dumps(value, indent=2) + '\n')


def modules():
    sys.path.insert(0, str(ROOT / 'tools/gpu'))
    return importlib.import_module('setup-userland'), importlib.import_module('ui_layout')


def patched(original):
    if sha(original) != ORIGINAL_SHA or original[PATCH_OFFSET:PATCH_OFFSET+4] != BEFORE:
        raise ValueError('Expected pristine iPad2,5 10B329 lockdownd; refusing unknown firmware')
    data = bytearray(original)
    data[PATCH_OFFSET:PATCH_OFFSET+4] = AFTER
    return bytes(data)


def build():
    setup, layout = modules()
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT/'build.json').unlink(missing_ok=True)
    original = setup.volume(setup.PRISTINE, 'cat', DAEMON)
    data, signature = layout.signed(patched(original), 'com.apple.mobile.lockdown')
    (OUT / 'lockdownd.original').write_bytes(original)
    (OUT / 'lockdownd').write_bytes(data)
    # Link-only exports; the probe resolves every function in the actual cache.
    imports = ['_dlopen', '_dlsym', '_printf', '_strcmp', 'dyld_stub_binder']
    (OUT / 'System.S').write_text('.syntax unified\n.arm\n.text\n' + ''.join(
        '.globl '+s+'\n'+s+':\n bx lr\n' for s in imports))
    run = setup.run
    for source, obj in [(ROOT/'tools/payload/nexus7-activation-probe.c', OUT/'probe.o'),
                        (OUT/'System.S', OUT/'System.o')]:
        run('clang', '-target', 'armv7-apple-ios6.0', '-marm', '-Os', '-ffreestanding',
            '-fno-builtin', '-fno-stack-protector', '-Wall', '-Wextra', '-Werror',
            '-c', source, '-o', obj)
    ld = Path(os.environ.get('NEXUS7_CCTOOLS',
        '/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))/'arm-apple-darwin11-ld'
    run(ld, '-arch', 'armv7', '-dylib', '-undefined', 'dynamic_lookup', '-iphoneos_version_min', '6.0',
        '-install_name', '/usr/lib/libSystem.B.dylib', OUT/'System.o', '-o', OUT/'System.dylib')
    run(ld, '-arch', 'armv7', '-iphoneos_version_min', '6.0', '-headerpad', '0x100',
        '-e', '_main', OUT/'probe.o', OUT/'System.dylib', '-o', OUT/'nexus7-activation-probe')
    probe, probe_sig = layout.signed((OUT/'nexus7-activation-probe').read_bytes(), 'org.nexus7.activation-probe')
    (OUT/'nexus7-activation-probe').write_bytes(probe)
    report = {'firmware':'iPad2,5 10B329', 'original_sha256':ORIGINAL_SHA,
        'patch':{'file_offset':hex(PATCH_OFFSET), 'virtual_address':'0xf226',
                 'before':BEFORE.hex(), 'after':AFTER.hex(), 'native_path':'0xf480'},
        'files':{DAEMON:{'source':str(OUT/'lockdownd'), 'sha256':sha(data), 'signature':signature},
                 PROBE:{'source':str(OUT/'nexus7-activation-probe'), 'sha256':sha(probe), 'signature':probe_sig}},
        'probe_source_sha256':sha((ROOT/'tools/payload/nexus7-activation-probe.c').read_bytes()),
        'reference':'/home/xxiao/Tools/iOS/iOS-5-6-Hacktivation/lockdownd',
        'ilemu_reference':'src/device_state/lockdown_state.cpp; src/storage/lockdown_hle.cpp',
        'kernel_modified':False, 'hardware_tested':False}
    save('build.json', report)
    print('Built native Lockdown patch and read-only state probe:', OUT, flush=True)
    return report


def check():
    build()
    subprocess.run([sys.executable, str(ROOT/'tools/tests/test-lockdown-activation.py')], check=True)


def install(restore=False):
    setup, _ = modules()
    report = json.loads((OUT/'build.json').read_text())
    if not restore and report['probe_source_sha256'] != sha((ROOT/'tools/payload/nexus7-activation-probe.c').read_bytes()):
        raise RuntimeError('Probe source changed; run activation-check before installation')
    files = report['files'] if not restore else {DAEMON:{
        'source':str(OUT/'lockdownd.original'), 'sha256':ORIGINAL_SHA}}
    # Complete a normal shutdown before exposing HFS via U-Boot UMS.
    if (setup.OUT/'active-console.json').exists():
        from screen_capture import execute
        shutdown = execute(setup, ['/sbin/nexus7-reboot'], OUT/'shutdown.log')
        if not setup.U.PROMPT.search(shutdown):
            raise RuntimeError('Normal shutdown did not return to U-Boot; inspect shutdown.log before recovery')
    import datetime
    backup = OUT / datetime.datetime.now(datetime.timezone.utc).strftime('install-%Y%m%dT%H%M%S.%fZ')
    backup.mkdir(mode=0o700)
    result = {'complete':False, 'restore':restore, 'files':{}}
    with setup.ums() as partition:
        checked = subprocess.run([str(setup.OUT/'reference/hfsprogs/sbin/fsck.hfsplus'), '-fn', str(partition)], capture_output=True)
        (backup/'fsck.log').write_bytes(checked.stdout+checked.stderr)
        if checked.returncode: raise RuntimeError('A clean HFS volume is required; see '+str(backup/'fsck.log'))
        for path, record in files.items():
            data = Path(record['source']).read_bytes()
            if sha(data) != record['sha256']: raise RuntimeError('Build artifact changed: '+path)
            before = setup.volume(partition, 'cat', path)
            if path == DAEMON and sha(before) not in (ORIGINAL_SHA, report['files'][DAEMON]['sha256']):
                raise RuntimeError('Installed lockdownd has unrelated changes; refusing overwrite')
            (backup/(Path(path).name+'.before')).write_bytes(before)
            result['files'][path] = {'before_sha256':sha(before), 'after_sha256':sha(data)}
        mobile = importlib.import_module('mobilefb')
        previous = mobile.OUT
        mobile.OUT = backup
        try: result['catalog'] = mobile.catalog_backup(partition, list(files))
        finally: mobile.OUT = previous
        (backup/'result.json').write_text(json.dumps(result, indent=2)+'\n')
        for path, record in files.items():
            setup.volume(partition, 'add', record['source'], path)
            setup.volume(partition, 'chmod', '755', path)
            setup.volume(partition, 'chown', '0:0', path)
            if setup.volume(partition, 'cat', path) != Path(record['source']).read_bytes():
                raise RuntimeError('Full-file readback mismatch: '+path)
            result['files'][path]['readback_verified'] = True
        result['complete'] = True
        (backup/'result.json').write_text(json.dumps(result, indent=2)+'\n')
    save('installation.json', dict(result, backup=str(backup)))
    print('Restored' if restore else 'Installed', 'and read back:', backup, flush=True)


def test():
    setup, _ = modules()
    from screen_capture import execute, capture
    data = execute(setup, [PROBE+'; n7_activation_rc=$?; ps ax | grep -E "lockdownd|SpringBoard|Setup.app/Setup|backboardd"; test "$n7_activation_rc" = 0'], OUT/'device-probe.log')
    text = data.decode(errors='replace')
    print(text, flush=True)
    import re
    statuses = re.findall(r'N7_SETUP_DONE_\d+ status=(\d+)(?:[\r\n]|$)', text)
    if 'N7_ACTIVATION_RESULT failures=0' not in text or not statuses or statuses[-1] != '0':
        raise RuntimeError('Native activation query failed; see device-probe.log')
    screens = capture(ROOT, ['--preview', '--undim'])
    running = lambda path:bool(re.search(r'(?m)^\s*\d+[^\n]* '+re.escape(path)+r'(?:[\s]|$)', text.replace('\r','')))
    springboard = running('/System/Library/CoreServices/SpringBoard.app/SpringBoard')
    setup_running = running('/Applications/Setup.app/Setup')
    save('device-test.json', {'activation_verified':True, 'hardware_tested':True,
        'springboard_running':springboard, 'setup_running':setup_running,
        'screens':[str(p) for p in screens], 'log':str(OUT/'device-probe.log')})
    if not springboard or setup_running:
        raise RuntimeError('Activation queries passed, but the native UI has not completed Setup; inspect the capture')


def main():
    actions = {'activation-build':build, 'activation-check':check,
               'activation-install':install, 'activation-restore':lambda:install(True), 'activation-test':test}
    if len(sys.argv) != 2 or sys.argv[1] not in actions:
        raise SystemExit('Use tools/run-nexus7.sh activation-{build,check,install,restore,test}')
    actions[sys.argv[1]]()


if __name__ == '__main__': main()
