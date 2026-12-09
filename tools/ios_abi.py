"""Offline ABI actions dispatched by tools/run-nexus7.sh."""
import hashlib
import json
import os
import re
from pathlib import Path
import shutil
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/ios7-abi'
TOOLCHAIN = Path(os.environ.get('NEXUS7_CCTOOLS', '/home/xxiao/Projects/Project_iOS2ARM/build/toolchain/bin'))


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def save(name, result):
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / name).write_text(json.dumps(result, indent=2, ensure_ascii=False) + '\n')


def run(*args, **kwargs):
    subprocess.run([str(a) for a in args], cwd=ROOT, check=True, **kwargs)


def kernel_inputs():
    # Standalone analysis executables are built by separate tooling. Their
    # headers/includes remain tracked; conf must not select these executables.
    offline = ROOT / 'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Analysis'
    for conf in (ROOT / 'xnu').glob('*/conf/files*'):
        if 'Tegra30/Analysis/' in conf.read_text():
            raise RuntimeError('Revisit kernel input scope for Analysis code selected by ' + str(conf))
    result = {str(path.relative_to(ROOT)): sha(path) for path in sorted((ROOT / 'xnu').rglob('*'))
            if path.is_file() and (path.suffix in ('.c', '.cpp', '.h', '.s', '.S', '.defs', '.inc', '.sh', '.awk', '.exports')
                                   or path.name.startswith(('Makefile', 'MASTER', 'files')))
            and not (path.is_relative_to(offline) and path.suffix in ('.c', '.cpp'))}
    for path in ('tools/build-nexus7.sh', 'tools/linux/clang-armv7', 'tools/linux/ld-armv7'):
        result[path] = sha(ROOT / path)
    return result


def verify_kernel_configuration(objects):
    verified = []
    for conf in sorted((ROOT / 'xnu').glob('*/conf')):
        component = objects / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7' / conf.parent.name
        if not (component / 'DEVELOPMENT/Makefile').exists():
            continue
        for name in ('MASTER', 'MASTER.arm', 'MASTER.arm.tegra30_nexus7',
                     'Makefile.template', 'Makefile.arm', 'files', 'files.arm'):
            source = conf / name
            if source.is_file():
                copied = component / 'conf' / name
                if not copied.is_file() or copied.read_bytes() != source.read_bytes():
                    raise RuntimeError('Compiled configuration uses a stale input: ' + str(copied))
        if conf.parent.name in ('bsd', 'osfmk'):
            makefile = (component / 'DEVELOPMENT/Makefile').read_text()
            if not re.search(r'^IDENT=.*\s-DCONFIG_JETSAM(?:=1)?(?:\s|$)', makefile, re.M):
                raise RuntimeError('Jetsam is not enabled in compiled ' + conf.parent.name)
        if conf.parent.name == 'bsd':
            for name in ('flow_divert', 'multipath', 'mptcp'):
                option = component / ('DEVELOPMENT/' + name + '.h')
                if not option.is_file() or not re.search(r'^#define ' + name.upper() + r' 1$', option.read_text(), re.M):
                    raise RuntimeError(name + ' is not enabled through the compiled BSD conf')
        verified.append(conf.parent.name)
    if set(verified) != {'bsd', 'osfmk', 'iokit', 'libkern', 'libsa', 'security', 'pexpert'}:
        raise RuntimeError('Incomplete kernel configuration validation: ' + str(verified))
    return verified


def analyze():
    from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB
    sys.path.insert(0, str(ROOT / 'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Analysis'))
    from apple_graphics import Cache
    import plistlib
    directory = OUT / 'userland'
    directory.mkdir(parents=True, exist_ok=True)
    image = Path(os.environ.get('NEXUS7_IOS7_ROOTFS', str(ROOT.parent / 'ios7/rootfs.hfs')))
    hfs = Path(os.environ.get('NEXUS7_HFSPLUS', '/home/xxiao/Projects/Project_5C_6/build/xpwn/hfs/hfsplus'))
    expected = {
        'dyld_shared_cache_armv7': ('/System/Library/Caches/com.apple.dyld/dyld_shared_cache_armv7',
                                  '0df78bac57141d5332ba529b502602621a5d4f2a9cbde6d302d064b8d24005c6'),
        'dyld': ('/usr/lib/dyld', '408061f0ec0a2d037f9c791f7c2c744bd1c3fd0ce2f6e0b550670e1d46755310'),
        'launchd': ('/sbin/launchd', '2b9b9529f799b561f632e7313e1bd536575bdc680ac9cce530ac4933b1456cad'),
        'SystemVersion.plist': ('/System/Library/CoreServices/SystemVersion.plist',
                                '0b0b6a2d52252ed8074fb27c5acf65d680e15ac7ddd7e01c4317db111bfce4eb'),
    }
    for name, (member, digest) in expected.items():
        target = directory / name
        if not target.exists():
            with target.open('wb') as output:
                run(hfs, image, 'cat', member, stdout=output)
        if sha(target) != digest:
            raise ValueError('Local 11D257 evidence changed: ' + str(target))
    legacy_cache = directory / 'ios6-dyld_shared_cache_armv7'
    legacy_digest = 'cdf6ac4682b6d63d3f7845db74cb823ae40002835307e05f2a0ec208a2df4154'
    if not legacy_cache.exists():
        legacy_image = Path(os.environ.get('NEXUS7_IOS6_ROOTFS', str(ROOT / 'build/rootfs/pristine.hfs')))
        with legacy_cache.open('wb') as output:
            run(hfs, legacy_image, 'cat', '/System/Library/Caches/com.apple.dyld/dyld_shared_cache_armv7', stdout=output)
    if sha(legacy_cache) != legacy_digest:
        raise ValueError('Local iOS 6 spawn evidence changed: ' + str(legacy_cache))
    reference = Path(os.environ.get('NEXUS7_IOS7_KERNEL', str(ROOT.parent / 'analysis/iphone5-7.1.2/kernel.macho')))
    if sha(reference) != '6b45ff035f0ed18f2fe44b942a257359a7773cb7dbf4b432d9b3f2b04c710293':
        raise ValueError('Original Apple kernel reference changed')
    reference_data = reference.read_bytes()
    for number in (445, 451):
        entry = struct.unpack_from('<4I2H', reference_data, 0x321614 + number * 20)
        if entry[0] != 0x8027781d or entry[4:] != (0, 0):
            raise ValueError('Original syscall hole changed: ' + str(number))
    segments, position = [], 28
    for _ in range(struct.unpack_from('<I', reference_data, 16)[0]):
        command, length = struct.unpack_from('<II', reference_data, position)
        if command == 1:
            _, address, _, offset, file_size = struct.unpack_from('<16s4I', reference_data, position + 8)
            segments.append((address, offset, file_size))
        position += length
    disassembly = {}
    reference_out = OUT / 'reference'
    reference_out.mkdir(parents=True, exist_ok=True)
    for name, first, last in (('rlimit', 0x8026b300, 0x8026b54c),
                              ('iopolicysys', 0x8026af90, 0x8026b0f8),
                              ('mach-wait-until', 0x800b81b8, 0x800b820c),
                              ('timer-enter-prefix', 0x800d1aa4, 0x800d1bd2),
                              ('timer-arm-slop', 0x800d1d4c, 0x800d1d9c),
                              ('wakeup-monitor', 0x800ca538, 0x800ca768),
                              ('thread-cpu-limit', 0x800cf628, 0x800cf844),
                              ('uuid-policy', 0x8029f3e0, 0x8029f784),
                              ('system-override', 0x80299d1c, 0x80299ea4),
                              ('tcp-fill-info', 0x8004fb10, 0x8004fce4),
                              ('socket-options', 0x8028962c, 0x8028b334),
                              ('ipv4-connection-info', 0x8019457c, 0x80194710),
                              ('task-info-mig', 0x800e1428, 0x800e1548),
                              ('task-info', 0x800caec0, 0x800cbc48),
                              ('task-policy-set-mig', 0x800e26b4, 0x800e2b14),
                              ('task-policy-get-mig', 0x800e2b14, 0x800e2f94),
                              ('proc-rusage', 0x802975d4, 0x802978f0),
                              ('spawn-mac-import', 0x8025d872, 0x8025d9dc),
                              ('vfs-purge', 0x8013db84, 0x8013dc28),
                              ('network-447', 0x8028f67c, 0x8028f8e0),
                              ('network-448', 0x8028fa60, 0x8028fab8),
                              ('network-449', 0x8028f8e0, 0x8028fa60),
                              ('network-450', 0x8028ef3c, 0x8028ef68),
                              ('network-common', 0x8028ed94, 0x8028ef3c),
                              ('network-address-list', 0x802908d8, 0x80290ac8),
                              ('network-connect-backend', 0x80289120, 0x802891c8),
                              ('network-disconnect-backend', 0x802891c8, 0x80289258)):
        offset = next(offset + first - base for base, offset, length in segments
                      if base <= first and last <= base + length)
        code = reference_data[offset:offset + last - first]
        lines = ['%08x: %-12s %-8s %s' % (i.address, i.bytes.hex(), i.mnemonic, i.op_str)
                 for i in Cs(CS_ARCH_ARM, CS_MODE_THUMB).disasm(code, first)]
        target = reference_out / (name + '-arm32.txt')
        target.write_text('\n'.join(lines) + '\n')
        disassembly[name] = {'path': str(target), 'first': hex(first), 'end': hex(last),
                             'code_sha256': hashlib.sha256(code).hexdigest()}
    version = plistlib.loads((directory / 'SystemVersion.plist').read_bytes())
    cache = Cache(directory / 'dyld_shared_cache_armv7', expected['dyld_shared_cache_armv7'][1])
    kernel = None
    for i in range(cache.ni):
        address, _, _, path_offset, _ = cache.unpack('<QQQII', cache.io + i * 32)
        path = cache.string(path_offset)
        if path.endswith('/libsystem_kernel.dylib'):
            kernel = cache.image(address, path)
            break
    if kernel is None:
        raise ValueError('libsystem_kernel missing from evidence cache')
    selected = ('_guarded_kqueue_np', '_change_fdguard_np', '_guarded_close_np',
                '__kernelrpc_mach_vm_map_trap', '__kernelrpc_mach_port_construct_trap',
                '__kernelrpc_mach_port_destruct_trap', '__kernelrpc_mach_port_guard_trap',
                '__kernelrpc_mach_port_unguard_trap', '___bsdthread_register',
                '___workq_kernreturn', '_memorystatus_control', '_memorystatus_get_level',
                '_proc_rlimit_control', '_connectx', '_disconnectx', '_peeloff',
                '_socket_delegate', '_proc_uuid_policy', '_system_override', '_vfs_purge', '___iopolicysys', '_mach_wait_until')
    stubs = {}
    for name in selected:
        address = int(kernel['exports'][name], 16)
        disassembler = Cs(CS_ARCH_ARM, CS_MODE_THUMB if address & 1 else CS_MODE_ARM)
        begin = address & ~1
        offset = cache.offset(begin, 48)
        instructions = []
        for ins in disassembler.disasm(cache.data[offset:offset + 48], begin):
            instructions.append({'address': hex(ins.address), 'bytes': ins.bytes.hex(),
                                 'instruction': ins.mnemonic + ' ' + ins.op_str})
            if ins.mnemonic == 'svc':
                break
        if not any(i['instruction'].startswith('svc ') for i in instructions):
            raise ValueError('No direct trap in ' + name)
        stubs[name] = {'address': hex(address), 'instructions_through_svc': instructions}
    signature_offset, signature_size = cache.unpack('<QQ', 40)
    if signature_offset + signature_size > len(cache.data):
        raise ValueError('Cache signature outside file')
    result = {
        'firmware': {'version': version['ProductVersion'], 'build': version['ProductBuildVersion'],
                     'provenance': 'Pinned local firmware; not assumed to be an unmodified IPSW',
                     'files_sha256': {name: digest for name, (_, digest) in expected.items()}},
        'cache_mappings': [{'address': hex(a), 'size': hex(n), 'file_offset': off,
                            'max_protection': mx, 'initial_protection': pr} for a, n, off, mx, pr in cache.maps],
        'cache_signature_bytes': signature_size,
        'native_stubs': stubs,
        'original_syscall_disassembly': disassembly,
        'original_kernel_thread_state_reference': {
            'source': 'Apple iPhone5,1 7.1.2 11D257 kernel, xnu-2423.10.71~1',
            'sha256': '6b45ff035f0ed18f2fe44b942a257359a7773cb7dbf4b432d9b3f2b04c710293',
            'recovery': 'thread_act MIG 3603/3604 -> thread_get/set_state -> machine_thread_get/set_state',
            'machine_thread_get_state': '0x8011b105', 'machine_thread_set_state': '0x8011b235',
            'flavor_list': [1, 2, 3, 4], 'flavor_list_128': 'KERN_INVALID_ARGUMENT',
            'exception_setter': 'count >= 3 accepts without reading input or modifying fault state',
            'validation': 'Executed against the linked kernel by abi-build'},
        'original_kernel_snapshot_reference': {
            'source': 'Apple iPhone5,1 7.1.2 11D257 kernel, same pinned SHA-256 as thread reference',
            'sysent': '0x80322614', 'sysent_record_bytes': 20,
            'memorystatus_control': '0x8027402d',
            'snapshot_header_bytes_arm32': 84, 'snapshot_entry_bytes_arm32': 72,
            'snapshot_entry_count_offset': 80,
            'validation': 'Syscall 440 executed in Unicorn with credential/copyout callbacks; size queries, short buffers, permissions, copy faults and successful consumption'},
        'original_kernel_pressure_filter_reference': {
            'source': 'Same pinned original Apple 11D257 kernel',
            'sysfilt_ops': '0x8032ef24', 'filter_number': -14,
            'filterops': '0x8033bff0', 'attach': '0x802721a5',
            'detach': '0x80272205', 'event': '0x80272251',
            'knote_offsets_arm32': {'saved_flags': 40, 'flags': 54, 'pending_flags': 56},
            'normal_hint': 1, 'pressure_hint': 2,
            'emitted_flags': {'normal': 1, 'pressure': 2},
            'critical_subscription': 'Bit 4 accepted; no CRITICAL event producer in this iOS jetsam filter',
            'validation': 'Original and linked filters executed in Unicorn; flag accumulation, EV_CLEAR, privilege errors and real knote list insertion/removal'},
        'original_resource_control_reference': {
            'source': 'Same pinned original Apple 11D257 kernel, syscall 446',
            'handler': '0x8026b301', 'self_pid_sentinel': -1,
            'flavors': {'1': '8-byte wakeup monitor flags/rate structure',
                        '2': 'CPU monitor flags passed directly in arg; CPUMON_MAKE_FATAL is 0x1000',
                        '3': 'Current thread CPU limit; requires pid=-1; low byte is percentage, upper 24 bits are milliseconds'},
            'public_source_difference': 'Public xnu-2422.115.4 has no flavor 3 and calls proc_find for all pids',
            'backend_calls': {'wakeup_monitor': '0x800ca539', 'thread_cpu_limit': '0x800cf629'},
            'wakeup_enable_execution': 'Original ARM execution confirms validation/default/fatal flag updates without programming a ledger limit; disable retains the limit/period for later GET',
            'disassembly': 'build/ios7-abi/reference/rlimit-arm32.txt',
            'native_kernel_status': 'Additive syscall with real ledger query/disable, packed thread CPU budgets and fatal task monitor handling',
            'backend_validation': 'Original/native ARM dispatch and CPU helper; native ledger getters/setters execute. Source ASan/UBSan covers refill, blocking, AST removal, limit precedence, exception wire and fatal termination; kernel services modeled',
            'error_safety': 'Allocation failure returns ENOMEM; invalid monitor periods return EINVAL instead of dividing by zero'},
        'vfs_purge_backend': {
            'syscall': 455, 'original_handler': '0x8013db85', 'arguments': 0,
            'privilege': 'root only; EPERM otherwise',
            'flow': 'vfs_iterate -> vnode_iterate(VNODE_WAIT | VNODE_ITERATE_ALL) -> ubc_msync(0, ubc_getsize, NULL, UBC_PUSHALL | UBC_INVALIDATE)',
            'file_size_bits': 64,
            'validation': 'Native source ASan/UBSan and original/native ARM callbacks; credentials, filesystem iteration and UBC sync modeled'},
        'spawn_attribute_layouts': {
            'legacy_userland_cache_sha256': legacy_digest,
            'provenance': 'Pinned local 10B329 cache read from pristine.hfs; kernel comparison uses the pinned original Apple 11D257 binary',
            '13': {'descriptor_bytes_arm32': 24, 'attribute_bytes_arm32': 72,
                   'jetsam_flags_offset': 60, 'priority_offset': 64, 'high_water_offset': 68,
                   'high_water_units': 'pages'},
            '14': {'descriptor_bytes_arm32': 32, 'attribute_bytes_arm32': 80,
                   'copied_attribute_prefix_bytes': 72, 'jetsam_flags_offset': 56,
                   'priority_offset': 60, 'high_water_offset': 64, 'high_water_units': 'MiB'},
            'original_posix_spawn': '0x8025d6b1',
            'validation': 'Real iOS 6/7 attr_init, jetsam/type setters and spawn encoders through syscall 244; original and linked parser prefixes execute with modeled allocation/copyin; stop before process creation',
            'jetsam_set_flag': 'Modern attributes require POSIX_SPAWN_JETSAM_SET; legacy attributes retain unconditional application',
            'background_limit': 'Configured RSS high-water limit is suspended while priority >= JETSAM_PRIORITY_FOREGROUND',
            'mac_extensions': 'Bounded nested import, policy-name lookup and actual static/dynamic credential-transition callbacks; interpreter vnode reference retained through transition and released during cleanup',
            'mac_wire': '8-byte allocation/count header plus 144-byte entries with 128-byte name and 64-bit pointer/length; descriptor and each data block bounded by one page',
            'mac_safety': 'Count checked by division before array walking; allocation/copy failure releases every imported payload; failed vnode reacquisition clears stale reference',
            'mac_validation': 'Real 11D257 attr_setmacpolicyinfo_np + spawn encoder, original/current ARM parser and cleanup in 10 cases; native helper failure/count checks in 9 cases and real policy dispatch in 5 cases, including no-extension legacy behavior; no process creation'},
        'layouts': {'13': {'commpage': '0xffff1000', 'shared_region': ['0x30000000', '0x40000000'],
                           'stack': '0x2fe00000', 'nesting_alignment': '0x100000'},
                    '14': {'commpage': '0xffff4000', 'shared_region': ['0x2c000000', '0x40000000'],
                           'stack': '0x2be00000', 'nesting_alignment': '0x400000'}},
        'additive_bsd_syscalls': {'440': 'memorystatus_control (commands 1-5)',
                                 '443': 'guarded_kqueue_np', '444': 'change_fdguard_np',
                                 '446': 'proc_rlimit_control', '447': 'connectx', '448': 'disconnectx',
                                 '449': 'peeloff', '450': 'socket_delegate', '452': 'proc_uuid_policy',
                                 '453': 'memorystatus_get_level', '454': 'system_override', '455': 'vfs_purge'},
        'original_bsd_syscall_holes': {'445': 'nosys', '451': 'nosys',
                                      'nosys_handler': '0x8027781d',
                                      'note': '451 telemetry is absent in this original iOS 7 kernel; it is not an unported live syscall'},
        'additive_mach_traps': {'15': 'mach_vm_map', '24': 'mach_port_construct', '25': 'mach_port_destruct',
                                '41': 'mach_port_guard', '42': 'mach_port_unguard'},
        'memorystatus_backend': {'priority_list_record_bytes_arm32': 24,
                                 'priority_properties_bytes_arm32': 12,
                                 'snapshot_header_bytes_arm32': 84,
                                 'snapshot_entry_bytes_arm32': 72,
                                 'snapshot_capacity': {'legacy': 128, 'modern': 192},
                                 'global_pressure_filter': -14, 'application_pressure_filter': -12,
                                 'application_pressure_policy': 'Foreground page drops and largest eligible background RSS >= 10 MiB with a 10 second cooldown',
                                 'pressure_producer': 'Embedded and desktop pageout scan, including blocked scans; asynchronous, 250 ms wake interval',
                                 'legacy_sysctl_layout_preserved': True,
                                 'limit_accounting': 'Real 64-bit footprint ledger limits; exact legacy page budgets and full int32 modern MiB inputs; background-only policy restores the boot default on foreground transition',
                                 'limit_queries': 'Active advisory policy is rounded up to MiB; inactive or missing policy reads the actual task ledger limit; old sysctl keeps page units with bounded int32 output',
                                 'snapshot_accounting': 'Modern current/rolling-peak footprint counts saturate uint32 pages; old snapshots and freeze decisions retain RSS',
                                 'scan_accounting': 'Exact footprint bytes, including sub-page IOKit charges, intentionally replace the original MiB-truncated comparison',
                                 'validation': 'ASan/UBSan and linked ARM policy/setters, actual task/ledger limits, complete snapshot collection, syscall copyout and victim queue removal; credentials, locks, allocation, RSS provider and exit services modeled',
                                 'pressure_accounting': 'Free, object-owned external and non-swappable purgeable pages'},
        'importance_backend': {
            'process_policy_syscall': 323, 'boost_policy': 7,
            'hold_action': 14, 'drop_action': 15,
            'port_opt_in': 'MPO_IMPORTANCE_RECEIVER / MACH_PORT_IMPORTANCE_RECEIVER',
            'spawn_policy': 'Native process-type mapping, adaptive CPU/I/O background cap and importance watchports',
            'accounting': 'Queued, in-transit, watched and user-owned assertions; internal counters use a leaf lock and 64-bit task totals',
            'policy_completion': 'After IPC port/space locks are released; preserve explicitly requested nice/background limits',
            'original_reference': 'Apple 11D257 syscall 323 at 0x802993f5; original routing compared in 16 cases with modeled counter service',
            'validation': 'Native source with ASan/UBSan; linked ARM task policy, receive externalization, syscall dispatch and port attributes'},
        'task_policy_reference': {
            'mig_routines': [3420,3421], 'set_server': '0x800e26b5', 'get_server': '0x800e2b15',
            'set_flavors': [1,8,9], 'get_flavors': [1,3,4,8,9], 'maximum_words': 16,
            'embedded_difference': 'Original iOS7 rejects TASK_SUPPRESSION_POLICY setters with KERN_INVALID_ARGUMENT; getters remain supported. Public desktop suppression setters are not evidence of this ARM interface.',
            'wire': 'Encoded QoS latency 0 or 0xFF0001..6; throughput 0 or 0xFE0001..6; defaults and capacity remain in/out; policy state requires root',
            'calculator': 'Actual original ARM creation-mode calculator verifies standard/adaptive I/O, TAL CPU/I/O background and foreground, boost and termination behavior; stops before scheduler/I/O side effects',
            'native_status': 'Actual native MIG and firmware clients, QoS/state getters, task calculator and TAL/nice/importance CPU dispatch plus I/O/GPU clients execute offline; thread scheduling and I/O wake recipients modeled. Original ARM timer priority/slop behavior has separate checks; desktop QoS window tables are not applied by that original path. Platform throughput feedback remains unverified.',
            'implementation': 'Apple requested/effective/pended structures, original diagnostic masks, inherited QoS and dirty initialization; legacy process-policy requests imported under task lock; advisory outputs use actual native state',
            'embedded_gpu': 'Background and unboosted adaptive daemons implicitly deny GPU access in original ARM; explicit DarwinBG alone does not imply this original calculator bit. Existing legacy NOGPU requests are retained.',
            'padding': 'Initialize unused and reserved output words instead of reproducing undefined original contents',
            'nice': 'Canonical BSD importance survives TAL/role transitions; arithmetic widened before clamping; existing requested maxima and thread restrictions preserved'},
        'socket_extension_backend': {
            'syscalls': {'447': 'connectx: 8 ARM32 words', '448': 'disconnectx: 3 words',
                         '449': 'peeloff: 2 words', '450': 'socket_delegate: 4 words'},
            'wire': 'Flat sockaddr lists (up to 64 entries each), uint32 association/connection IDs, optional 4-byte CID copyout',
            'state': 'Existing socket locks/references, cancellation/wait/nonblocking paths, MAC and socket filters',
            'protocols': 'IPv4/IPv6 TCP/UDP callbacks select matching addresses, bind interface/source without relocking, then invoke existing transport; private callbacks appended after legacy positional fields',
            'creation': 'Real/effective PID, 64-bit process identity and executable UUID set before protocol attach; normal/background creation retained',
            'peeloff': 'File flags/type and reserved-fd publication; socket close/ref rollback on failure',
            'original_quirks': 'CID copyout failures are ignored; datagram flag passed directly to address importer',
            'validation': 'Native source ASan/UBSan and original/current ARM syscall/backend comparison; current ARM socket creation executes with allocator/process/attach services modeled',
            'argument_import': 'Real iOS 7 connectx stub executed; its eighth word at SP+28 is imported by current ARM direct/indirect syscall copying; raw standalone probe has the same BSD stack tail and retains the Mach r8 convention',
            'transport_limitations': 'MPTCP full session/subflow transport and remaining modern network options need further offline verification; registration, authentication, options, packet checksums and shared socket lifetime are checked'},
        'socket_option_backend': {
            'options': ['SO_RESTRICTIONS', 'SO_DELEGATED', 'SO_DELEGATED_UUID'],
            'restrictions': 'Permanent OR of low three bits without root privilege; old DENYSET bit cannot clear restrictions',
            'identity': 'Kernel-owned sockets protected; process/UUID ownership and privilege 10001; self delegation clears association; successful changes invalidate UUID policy cache',
            'validation': 'Real original/current ARM sosetopt/sogetopt dispatch in 30 cases, plus source ASan/UBSan; locks, filters, copying and process services modeled'},
        'tcp_info_backend': {
            'legacy_bytes': 112, 'ios7_bytes': 208, 'conninfo_tcp_bytes': 212,
            'layout': 'Canonical modern statistics, convert by named fields for the frozen legacy boot ABI at socket/sysctl output',
            'statistics': 'Real aligned aggregate/cellular/Wi-Fi stores; TCP input/reassembly/output update counts; SYN timer retains retransmit count; interface subfamily supplied by IO80211',
            'limitations': 'Delegated virtual-interface classification is not implemented; sysctl tuple lookup modeled in source checks; no actual TCP traffic',
            'validation': 'Source ASan/UBSan for fill/conversion/sysctl/counter macro; original ARM and both native layouts execute TCP_INFO dispatch, 19 cases per layout; native auxiliary producer also executes'},
        'connection_query_backend': {
            'ioctls': ['SIOCGASSOCIDS', 'SIOCGCONNIDS', 'SIOCGCONNINFO'],
            'request_bytes': {'association': [8, 16], 'connection': [12, 16], 'info': [44, 64]},
            'protocols': 'Existing IPv4 and IPv6 INET control entry points; additive 32/64-bit requests without firmware switches',
            'behavior': 'No associations; CID 1 for connected sockets; closed PCB info, binding/error/interface fields and bounded addresses; commit request only on success',
            'original_quirk': 'Original clears auxiliary length before testing it, so TCP only reports type 1 and size 212 and does not copy auxiliary data',
            'validation': 'Real source ASan/UBSan wrappers/backends and original/current ARM protocol control in 180 cases; memory/user copy, time and process services modeled'},
        'original_uuid_policy_reference': {
            'syscall': 452, 'original_handler': '0x8029f3e1', 'word_count': 4,
            'add': 'Merge flags by OR for an existing UUID',
            'remove': 'Clear supplied bits; unlink only when original flags equal the supplied mask; wider masks can leave a zero-flag entry',
            'clear': 'Zero mask means 1; unlink entries fully covered by mask and clear matching bits on other entries',
            'public_source_difference': 'Public generic 2422 replaces ADD entries and removes/clears whole entries rather than using the ARM mask operations',
            'evidence': 'build/ios7-abi/checks/uuid-original.json: real ARM table mutations, hash collisions, privileges and copy faults; allocation/mutex/atomic/copy services modeled',
            'native_status': 'Additive syscall and real table mutations agree with original ARM; socket/PCB clients apply NO_CELLULAR and invalidate routes; effective UUID used for delegation; owner changes invalidate cached generation including misses',
            'validation': 'Source ASan/UBSan covers table limits, generation wrap and permanent user restriction; linked ARM table and native socket/PCB clients execute'},
        'system_override_backend': {
            'syscall': 454, 'original_handler': '0x80299d1d', 'wire': 'Two uint64 values, timeout in nanoseconds and flags 1/2',
            'behavior': 'Privilege 1003, validate flags, shared I/O and CPU assertion counts under mutex; interruptible timed wait returns success after cleanup; zero timeout remains an untimed interruptible wait',
            'clients': 'Existing low-priority I/O initial-window/update paths and scheduler CPU urgency reporting',
            'validation': 'ASan/UBSan nested assertions and real clients; original/current ARM 64-bit arguments, permissions, waits and overlapping counts'},
        'task_information_backend': {
            'original_task_info': '0x800caec1', 'original_task_subsystem': '0x8032d524',
            'original_task_info_server': '0x800e1429',
            'original_mig_max_words': 52, 'current_mig_max_words': 52,
            'additive_flavors': {'22': 'TASK_VM_INFO', '23': 'TASK_VM_INFO_PURGEABLE'},
            'original_vm_info_min_words': 36,
            'evidence': 'Pinned ARM task_info/MIG disassembly, real firmware client and original/current machine-code execution',
            'accounting': 'Per-mapping device/internal/external/reusable categories and atomic peaks; enter/reentry, replacement, remove, page-protect and reusable/reuse clients; volatile object and resident page-table walks; kernel internal/peak use resident/peak',
            'validation': 'ASan/UBSan backend and 64-bit wire totals; linked native task_info, generated MIG server and real atomic/reusable helpers; real firmware request/reply roundtrip',
            'limits': 'No VM compressor in this kernel: compressed/peak/lifetime remain zero in normal operation; footprint rolling maximum uses a separate ledger query'},
        'footprint_backend': {
            'ledger_order': 'Existing entries 0 through 6 preserved; iokit_mem / phys_footprint / phys_compressed appended at 7 / 8 / 9',
            'current_balance': 'ARM resident enter/reentry/removal paths pair phys_mem and phys_footprint; successful non-static IOKit map creation and root unmap pair iokit_mem and phys_footprint; compatible/submaps are not billed again',
            'queries': 'Real ledger_get_balance and get_task_phys_footprint retain 64-bit credits/debits; compressed ledger remains zero with no VM compressor',
            'rolling_maximum': 'Apple two-window rolling maximum with full 64-bit balances and serialized peak records; falling balances retain the window peak; stale windows expire; limit changes preserve peak history',
            'warnings': 'Apple ledger callback warning word and percentage limit; overflow-safe threshold math; AST warning rise/fall, violation suppression and rearm; CPU clients retain warning level zero',
            'validation': 'ASan/UBSan real mapping/IOMemoryMap lifecycle and ledger initialization; linked ARM real atomic credits/debits, rolling maxima, callbacks, VM-to-ledger bridges and allocation/query bounds',
            'memorystatus_clients': 'Policy setters and foreground transitions program actual task limits; priority lists read actual limits without advisory policy; modern snapshots and scans read 64-bit footprint balances/peaks while old RSS and page wire are retained'},
        'task_footprint_limit_backend': {
            'routine': 3435, 'current_end': 3439, 'original_end': 3439,
            'request_bytes': 36, 'reply_bytes': 40, 'original_server': '0x800e3a69',
            'permissions': 'Privilege 6002 through actual root/MAC checks; permission denial is KERN_NO_ACCESS',
            'semantics': 'MiB arguments; -1 restores the system default or infinity and retains the exception bit; original release accepts zero/other negative limits; positive arithmetic and boot defaults are widened to 64 bits',
            'callback': '80 percent warning; advisory exception bit 0x20; real ledger credit/AST scan -> warning/exception -> memorystatus callback; hard-limit victims move to the exit list with modern snapshot cause 6',
            'validation': 'Source ASan/UBSan, ARM32 C++ wire header, original/native ARM setter/privilege/MIG, actual firmware clients, native boot defaults and complete ledger callback chain; locks/IPL/AST delivery, recipients/snapshot services and process exit modeled',
            'configuration': 'SoC MASTER dependency and stale doconf cache repair; compare actual compiled conf copies and require CONFIG_JETSAM in osfmk and BSD'},
        'task_purgeable_backend': {
            'routine': 3438, 'statistics_bytes': 272, 'reply_bytes': 308,
            'source': 'Apple queue type/group indices for O(1) removal; volatile owner stored in existing vo_un2 union; per-task ownership count/disown before task free; resident byte multiplication widened to uint64_t',
            'verified': 'Source ASan/UBSan, ARM32 C++ header, original/current ARM statistics/MIG and actual firmware client; native real dirty-object constructor, queue operations, ownership transfer, purge selection and task disown',
            'arithmetic': 'Normal cases agree with original ARM, including >4GiB sums. Synthetic per-object resident counts exceeding 4GiB expose its 32-bit shift truncation; current code widens before multiplication.',
            'private_object_bytes': 152},
        'task_suspension_backend': {
            'routines': {'3436': 'task_suspend2', '3437': 'task_resume2'},
            'request_bytes': 24, 'suspend_reply_kernel_bytes': 44, 'suspend_reply_user_bytes': 40, 'resume_reply_bytes': 36,
            'behavior': 'One task hold per token, move-send-once resume port, referenced port conversion, consume token ref on resume; abandoned rights route through actual object destruction and send-once notification; IPC disable orphans port and task teardown releases receive right',
            'legacy': 'Existing task_suspend/task_resume count behavior and PID suspension guard preserved; new suspend uses wait(FALSE), existing calls retain wait(TRUE)',
            'validation': 'ASan/UBSan real hold/conversion/notification/disable/terminate source; original/current ARM backend and MIG boundaries; native object destruction, notify, disable and actual IPC body conversion; real firmware suspend/resume, invalid target and spent token roundtrips; IPC naming, allocation, locks and scheduling modeled'},
        'process_rusage_backend': {
            'original_proc_info': '0x802967dd', 'original_pid_rusage': '0x802975d5',
            'syscall': 336, 'callnum': 9,
            'flavor_bytes': {'0': 96, '1': 144, '2': 160},
            'accounting': 'Live task timers and 64-bit ledger balances; child/descendant totals, absolute start/exit time and four real VFS disk-byte accounting sites; no ABI switch',
            'cache': 'M_ZOMBIE holds rusage_superset with unchanged leading 72-byte legacy rusage; both exit paths initialize before publishing the extended cache; missing zombie cache returns ENOMEM',
            'permissions': 'MAC proc_check_proc_info at reserved slot 331, then effective UID or PRIV_GLOBAL_PROC_INFO; balanced live/zombie and credential references',
            'validation': 'ASan/UBSan actual collection, normal/vproc cache producer fragments and null VFS accounting contexts; original/current ARM syscall wrappers, live accounting in both profiles, legacy conversion/getrusage, real firmware client success/error roundtrips and raw payload protocol; kernel services modeled'},
        'syscall_table_comparison': {
            'entries': 456, 'original_active': 332, 'matching_active_metadata': 332,
            'additional_active_calls': 21, 'missing_original_calls': 0,
            'known_difference': None,
            'validation': 'All linked return categories, argument words and byte lengths compared with pinned original ARM table; additive NFS/SysV IPC/sendfile calls retained'},
        'host_uuid_backend': {
            'syscall': 142, 'words': 3, 'original_handler': '0x80279f41',
            'permissions': 'Original ARM SPI=0 checks hw.uuid via MAC policy slot 325; nonzero SPI bypasses this check. Legacy two-word boot ABI retains its prior behavior and ignores the unspecified third register.',
            'scope': 'Third SPI argument selected only on ARM_USER_ABI boards; generic two-word interface unchanged',
            'validation': 'Source ASan/UBSan plus original/current ARM timeout/permission/copy paths, real native static/dynamic MAC dispatch and actual iOS6/iOS7 firmware wrappers including iOS7 privacy callback fallback; IOKit services, policy callbacks and copying modeled'},
        'iopolicy_backend': {
            'syscall': 322, 'words': 2, 'wire_bytes': 12, 'original_handler': '0x8026af91',
            'tiers': {'important': 0, 'standard': 1, 'utility': 2, 'throttle': 3},
            'semantics': 'Requested process/thread policies remain independent of the effective floor. Passive is independent of the I/O tier and does not open a busy window for lower tiers. Embedded DARWIN_BG scope returns ENOTSUP.',
            'vfs': 'Root-only 16-bit flag updates preserve adjacent fields; actual HFS case-sensitive lookup behavior has not been established.',
            'legacy': 'Existing disk-policy entry points and boolean buffer restrictions retained; syscall additions are unconditional. proc/buf/bufattr size and existing offsets unchanged.',
            'validation': '53 original/native syscall cases, 48 real iOS6/iOS7 firmware clients, native spec_strategy/driver attribute queries/buf_biodone lifecycle and reference balances; copying, locks, clock, driver and scheduling recipients modeled.',
            'limits': 'Existing common throttle-window/period algorithm retained; original per-tier timing and physical storage throughput are not verified.'},
        'arm_timer_backend': {
            'mach_trap': 90, 'original_trap_table': '0x8032200c', 'original_wait_entry': '0x800b81b9',
            'original_timer_entry': '0x800d1aa5',
            'semantics': 'The observed embedded ARM timer entry uses priority >=97 and critical urgency to suppress slop, otherwise min(delta/8, initialized common cap). Changing task latency QoS alone does not change this original path; desktop QoS window tables are not an ARM ABI prerequisite.',
            'fixes': 'Preserve existing timer_call_enter/enter1 flags and precise soft deadlines; exempt real-time threads and saturate hard-deadline addition rather than wrapping large user deadlines into an immediate timer.',
            'validation': '144 original/native arithmetic/priority/QoS vectors; actual Mach90 trap and 30 iOS6/iOS7 firmware wait clients; real ARM event timer expiry/requeue/cancel source regression. Original clock/cap initialization, IRQ exclusion, queue and scheduling recipients modeled.',
            'internal_rounding': 'The original private soft-deadline bit0 marker is normalized for comparison; this kernel retains its existing exact deadlines/flag representation.'},
        'codesign_backend': {
            'syscalls': [169, 170], 'additive_operations': [9, 10, 11],
            'representation': 'Canonical current code-signing flags internally; Darwin13 status words translated at the user boundary, Darwin14 current words returned directly. New operation9 uses its current flag assignments in both profiles.',
            'integration': 'kern_cs.c selected through BSD conf/files; existing global enforcement configuration plus per-process requests feed actual VM validation conditions. Exec inherits all three policy classes; fork clears the canonical killed bit. Native blob and bounded CodeDirectory identity parsing used by the new operations.',
            'validation': 'Original Darwin13:72 cases, original Darwin14:119 cases; both native profiles:119 cases each,8 native enforcement configurations and14 actual iOS6/iOS7 firmware wrapper calls per build. Host ASan/UBSan executes actual handlers/parser/exec/fork fragments and VM conditions.',
            'boundaries': 'Original inline process lookup/reference cleanup and original blob/identity recipients modeled; native process table, vnode storage, locks, ABI descriptor and libc errno recipients modeled. Full process creation and VM faults not executed. Original iOS7 embedded enforcement function is compiled constant true; this port retains its existing global policy configuration.'},
        'mptcp_data_work': {
            'native': 'Actual usr_send, mapping insertion/output, sbdrop and metadata adjustment, input workloop, duplicate/overlap/out-of-order cleanup, path selection and failover executed. IPv4/IPv6 connectx calls real address selection, key pool/SHA-1, MP_CAPABLE, connected/MPSTATUS work, queued join resumption and post-connect data/ACK retirement.',
            'fixes': 'Guard emptied send queues and exhausted mapping chains; count only accepted bytes in contiguous mappings and relative sequence; release out-of-order receive tails and duplicate freelists; select a healthy path ahead of stalled candidates.',
            'boundaries': 'TCP socket creation/connect/send/receive, selected option effects, mbuf backing/copies, buffer append and scheduler/locks modeled. Complete TCP input/output and all connected-subflow teardown paths remain unverified.'},
        'mptcp_timer_work': {
            'native': 'Actual wrapping-clock conversion, independent timer start/cancel/dispatch, mapped retransmissions, retry limit, no-subflow timeout close and multipath domain callout/rearming execute. Data ACK progress restarts or cancels the guard and signals actual worker queue retirement; duplicate ACK does not signal.',
            'fixes': 'Correct microseconds-to-ticks and nrto sysctl storage; retain deadlines and retry budget on repeated starts; reselect and rewind a subflow on retry; guard signed retry overflow and zero/huge intervals; arm after TCP send queue drains; wake worker on Data ACK progress.',
            'boundaries': 'Clock, timeout queue, TCP send/receive endpoints, mbuf backing and locks modeled. Complete TCP packet exchange, DATA_FIN-only retransmission and outgoing FASTCLOSE remain unverified. Connected timeout and graceful/received FASTCLOSE disposal have separate native close checks.'},
        'mptcp_close_work': {
            'native': 'Original ARM close state machine 0x801c20a1 and native core agree on80 state/event combinations. Actual native usr_disconnect, DSS DATA_FIN/64-bit DATA ACK parsing, TIME_WAIT timer, received FASTCLOSE worker/reset recipient, connected and pending subflow deletion, auth removal, callback clearing, key release, worker termination and PCB GC disposal execute.',
            'fixes': 'Arm TIME_WAIT on entry and close on expiry without inventing a timeout error; defer final DATA ACK and received FASTCLOSE cleanup to worker with proper locks; clear timers on close; decrement MP_CAPABLE counter when force-deleting a connected subflow. The new private pending bit is distinct from existing 64-bit ACK bit.',
            'boundaries': 'TCP socket creation/connect/shutdown/disconnect/close and reset transmission are recipients; clock, mbuf/zone backing, locks and scheduler modeled. Sequential actual close/dispose verified; concurrent callbacks, full TCP exchange and outgoing FASTCLOSE not verified.'},
        'sigpup_backend': {
            'interfaces': 'Additive csops20/install and21/drop in both profiles; operation22 retains original EINVAL.24-byte table with64-bit data/length/path; pointers exceeding native user_addr_t rejected before narrowing.',
            'integration': 'Original kern_cs/vfs_vnops/ubc/startup module structure, private provider export and first-valid-provider registration; read-only root-owned root-volume cache mapping, validated publication/rollback, bounded CodeDirectory attachment, permanent in-use map ownership and normal blob cleanup retained.',
            'page_validation': 'Removed legacy _NOTYET branch that zeroed both hashes. Actual SHA1UpdateUsePhysicalAddress now distinguishes intact/changed pages, including257-byte final-page coverage and ignored trailing padding; existing global/per-process enforcement policy remains.',
            'validation': 'Host ASan/UBSan;18 original pre-init absent-provider cases,18 native absent-provider and3 invalid-provider cases per profile; native install failures, guarded provider ranges, publication failure rollback, actual SHA1 CDHash/csops5/10/11 and full/partial page validation in both profiles.',
            'boundaries': 'Provider validation/lookup, filesystem, VM map/signed-bit services, allocations, credentials and locks modeled. Actual Apple provider and real firmware install consumer/orchestration remain unverified; empty pre-init pointer does not establish runtime provider absence.'},
        'unsupported': ['Platform throughput feedback remains unverified; original embedded suppression setter is intentionally unsupported',
                        'MPTCP end-to-end TCP transport, DATA_FIN-only retransmission, outgoing FASTCLOSE, concurrent callbacks during connected teardown and remaining modern network options',
                        'SigPUP Apple provider and actual firmware install consumer/orchestration remain unverified; interface/mapping/blob/page-hash paths have offline checks',
                        'iOS 7 graphics/IOKit client selector compatibility has not been validated'],
        'hardware_executed': False, 'firmware_booted': False,
    }
    save('analysis.json', result)
    print('ABI evidence:', OUT / 'analysis.json', flush=True)
    return result


def payload():
    directory = OUT / 'payload'
    directory.mkdir(parents=True, exist_ok=True)
    objects = []
    for suffix in ('c', 'S'):
        source = ROOT / ('tools/payload/nexus7-abi-probe.' + suffix)
        obj = directory / ('probe-' + suffix + '.o')
        run(os.environ.get('NEXUS7_CLANG', 'clang'), '-target', 'armv7-apple-ios6.0',
            '-marm', '-Os', '-ffreestanding', '-fno-builtin', '-fno-stack-protector',
            '-Wall', '-Wextra', '-Werror', '-c', source, '-o', obj)
        objects.append(obj)
    output = directory / 'nexus7-abi-probe'
    run(TOOLCHAIN / 'arm-apple-darwin11-ld', '-arch', 'armv7', '-static',
        '-e', '_start', '-iphoneos_version_min', '6.0', '-segalign', '0x1000',
        '-no_encryption', '-o', output, *objects)
    data = output.read_bytes()
    if struct.unpack_from('<4I', data) != (0xfeedface, 12, 9, 2):
        raise ValueError('Expected ARMv7 executable')
    save('payload.json', {'path': str(output), 'sha256': sha(output), 'libc_dependency': False,
                          'installed': False, 'hardware_executed': False})
    print('Offline payload:', output, flush=True)
    return output


def check():
    OUT.mkdir(parents=True, exist_ok=True)
    save('checks.json', {'passed': False, 'hardware_executed': False})
    run(sys.executable, ROOT / 'tools/tests/test-ios-abi.py')
    for name in ('test-ios-task-info.py', 'test-ios-pressure.py', 'test-ios-spawn.py', 'test-ios-spawn-mac.py', 'test-ios-importance.py', 'test-ios-vfs.py',
                 'test-ios-resource.py', 'test-ios-footprint.py', 'test-ios-ledger.py', 'test-ios-footprint-limit.py', 'test-ios-memorystatus.py', 'test-ios-task-policy.py', 'test-ios-iopolicy.py', 'test-ios-timers.py', 'test-arm-event-timer.py', 'test-ios-rusage.py', 'test-ios-hostuuid.py', 'test-ios-suspension.py', 'test-ios-purgeable.py', 'test-ios-socket.py', 'test-ios-uuid.py', 'test-ios-sockopts.py', 'test-ios-tcp-info.py', 'test-ios-conninfo.py', 'test-ios-overrides.py', 'test-ios-flow-divert.py', 'test-ios-mptcp.py',
                 'test-ios-codesign.py', 'test-ios-sigpup.py', 'test-ios-mptcp-timers.py', 'test-nexus7-conf-cache.py', 'test-ipc-kernel-message-copy.py', 'test-arm-thread-state-abi-selection.py', 'test-arm-commpage-sharing.py',
                 'test-arm-pmap-nest.py', 'test-arm-pmap-enter.py', 'test-arm-pmap-remove.py', 'test-arm-pmap-refmod.py', 'test-arm-signal-frame.py'):
        run(sys.executable, ROOT / 'tools/tests' / name)
    run('bash', '-n', ROOT / 'tools/run-nexus7.sh', ROOT / 'tools/build-nexus7.sh')
    payload()
    save('checks.json', {'passed': True, 'source_tests': True, 'payload_linked': True,
                         'task_vm_info_source_tests': True,
                         'pressure_source_tests': True,
                         'spawn_source_tests': True,
                         'mac_spawn_source_tests': True,
                         'importance_source_tests': True,
                         'vfs_purge_source_tests': True,
                         'resource_control_source_tests': True,
                         'footprint_source_tests': True,
                         'ledger_peaks_source_tests': True,
                         'footprint_limit_source_tests': True,
                         'memorystatus_footprint_source_tests': True,
                         'original_task_policy_reference_checked': True,
                         'task_policy_source_tests': True,
                         'iopolicy_source_tests': True,
                         'arm_timer_source_tests': True,
                         'configuration_cache_checked': True,
                         'rusage_source_tests': True,
                         'host_uuid_source_tests': True,
                         'task_suspension_source_tests': True,
                         'task_purgeable_source_tests': True,
                         'socket_extension_source_tests': True,
                         'socket_option_source_tests': True,
                         'tcp_info_source_tests': True,
                         'connection_query_source_tests': True,
                         'original_uuid_policy_reference_checked': True,
                         'uuid_policy_source_tests': True,
                         'system_override_source_tests': True,
                         'flow_divert_source_and_reference_checked': True,
                         'mptcp_foundation_source_and_reference_checked': True,
                         'codesign_source_checked': True,
                         'mptcp_timer_source_checked': True,
                         'sigpup_source_checked': True,
                         'ipc_message_copy_source_tests': True,
                         'hardware_executed': False, 'firmware_booted': False})


def linked_check():
    default = os.environ.get('NEXUS7_ABI_DEFAULT', '13')
    if default not in ('13', '14'):
        raise ValueError('NEXUS7_ABI_DEFAULT must be 13 or 14')
    objects = OUT / ('objects' if default == '13' else 'objects-default14')
    kernel = objects / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7/mach_kernel.sys'
    save('linked-checks.json', {'passed': False, 'hardware_executed': False})
    run(sys.executable, ROOT / 'tools/tests/test-ios-abi.py', '--kernel', kernel,
        '--default', default)
    run(sys.executable, ROOT / 'tools/tests/test-ios-task-info.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-spawn.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-spawn-mac.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-importance.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-task-policy.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-iopolicy.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-timers.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-vfs.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-resource.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-footprint.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-ledger.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-footprint-limit.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-memorystatus.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-rusage.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-hostuuid.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-suspension.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-purgeable.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-socket.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-uuid.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-sockopts.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-tcp-info.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-conninfo.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-overrides.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-flow-divert.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-mptcp.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-mptcp-wire.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-mptcp-session.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-mptcp-transport.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-mptcp-connect.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-mptcp-timers.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-mptcp-close.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-codesign.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/tests/test-ios-sigpup.py', '--kernel', kernel)
    result = {'passed': True, 'kernel': str(kernel),
              'kernel_sha256': sha(kernel), 'default_user_darwin': int(default),
              'firmware_mig_encoders_checked': True,
              'native_ipc_descriptor_conversion_checked': True,
              'memorystatus_arm32_wire_checked': True,
              'memorystatus_snapshot_arm32_wire_checked': True,
              'original_kernel_snapshot_reference_checked': True,
              'original_kernel_pressure_filter_reference_checked': True,
              'pressure_filter_arm32_checked': True,
              'payload_main_protocol_modeled': True,
              'firmware_spawn_encoder_checked': True,
              'original_kernel_spawn_parser_prefix_checked': True,
              'native_spawn_parser_prefix_checked': True,
              'native_mac_spawn_checked': True,
              'original_and_native_task_vm_info_checked': True,
              'native_importance_arm32_checked': True,
              'native_task_policy_clients_checked': True,
              'native_iopolicy_clients_checked': True,
              'native_arm_timer_clients_checked': True,
              'native_flow_divert_clients_checked': True,
              'native_mptcp_foundation_checked': True,
              'native_mptcp_wire_checked': True,
              'native_mptcp_session_lifecycle_checked': True,
              'native_mptcp_data_work_checked': True,
              'native_mptcp_connection_work_checked': True,
              'native_mptcp_timers_checked': True,
              'native_mptcp_close_checked': True,
              'native_codesign_abi_checked': True,
              'native_sigpup_checked': True,
              'native_importance_send_options_checked': True,
              'native_importance_kernel_receive_checked': True,
              'original_and_native_vfs_purge_checked': True,
              'original_and_native_resource_controls_checked': True,
              'native_footprint_accounting_checked': True,
              'native_ledger_peaks_and_warnings_checked': True,
              'original_and_native_footprint_limits_checked': True,
              'native_memorystatus_footprint_clients_checked': True,
              'original_and_native_rusage_checked': True,
              'original_and_native_host_uuid_checked': True,
              'original_and_native_task_suspension_checked': True,
              'original_and_native_task_purgeable_checked': True,
              'original_and_native_socket_extensions_checked': True,
              'original_and_native_uuid_policy_checked': True,
              'original_and_native_socket_options_checked': True,
              'original_and_native_tcp_info_checked': True,
              'original_and_native_connection_queries_checked': True,
              'original_and_native_system_override_checked': True,
              'original_process_policy_routing_checked': True,
              'original_syscall_holes_preserved': True,
              'full_syscall_table_reference_checked': True,
              'hardware_executed': False, 'firmware_booted': False}
    save('linked-checks.json', result)
    save('linked-checks-default' + default + '.json', result)


def build():
    baseline = OUT / 'before/README.md'
    if not baseline.exists():
        baseline.parent.mkdir(parents=True, exist_ok=True)
        baseline.write_bytes((ROOT / 'README.md').read_bytes())
    save('final-audit.json', {'passed': False, 'reason': 'Build in progress', 'hardware_executed': False})
    analyze()
    check()
    default = os.environ.get('NEXUS7_ABI_DEFAULT', '13')
    if default not in ('13', '14'):
        raise ValueError('NEXUS7_ABI_DEFAULT must be 13 or 14')
    objects = OUT / ('objects' if default == '13' else 'objects-default14')
    environment = dict(os.environ, NEXUS7_OBJROOT=str(objects), NEXUS7_BUILD_ROOT=str(OUT / 'kernel'),
                       NEXUS7_UART_PHYS='0x70006000')
    save('build.json', {'passed': False, 'hardware_executed': False})
    log = OUT / 'build-console.log'
    inputs = kernel_inputs()
    save('kernel-inputs-default' + default + '.json', inputs)
    with log.open('w') as output:
        run(ROOT / 'tools/build-nexus7.sh', env=environment, stdout=output, stderr=subprocess.STDOUT)
    if inputs != kernel_inputs():
        raise RuntimeError('Kernel sources changed during compilation; rerun abi-build for a consistent image')
    configuration_components = verify_kernel_configuration(objects)
    debug_kernel = objects / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7/mach_kernel.sys'
    kernel = objects / 'DEVELOPMENT_ARM_TEGRA30_NEXUS7/mach_kernel'
    linked_check()
    run(sys.executable, ROOT / 'tools/test-xnu-shim.py', '--kernel', kernel)
    run(sys.executable, ROOT / 'tools/test-xnu-shim-qemu.py',
        env=dict(os.environ, SHIM_OUT=str(ROOT / 'build/shim-qemu-virt')))
    shim = OUT / 'shim'
    environment.update(SHIM_PLATFORM='nexus7', SHIM_UART_PHYS='0x70006000', SHIM_OUT=str(shim))
    run(ROOT / 'tools/build-xnu-shim.sh', env=environment)
    bundles = []
    packaged_hashes = []
    for darwin, ios in ((13, 6), (14, 7)):
        output = OUT / ('bundle-ios' + str(ios))
        run(sys.executable, ROOT / 'tools/package-xnu-boot.py', '--kernel', kernel,
            '--shim', shim / 'xnu-shim.bin', '--kernel-uart', 'UARTA',
            '--memory-mib', os.environ.get('NEXUS7_MEMORY_MIB', '1024'),
            '--bootargs', 'debug=0x8 keepsyms=1 serial=1 rd=disk0s2 arm_user_darwin=' + str(darwin),
            '--out', output)
        bundles.append(str(output))
        packaged_hashes.append(sha(output / 'xnu-kernel'))
    if packaged_hashes != [sha(kernel)] * 2:
        raise ValueError('Firmware bundles do not contain the same kernel')
    result = {'passed': True, 'kernel': str(kernel), 'kernel_sha256': sha(kernel),
                        'default_user_darwin': int(default), 'bundles': bundles,
                        'debug_kernel': str(debug_kernel), 'debug_kernel_sha256': sha(debug_kernel),
                        'packaged_kernel_sha256': packaged_hashes,
                        'kernel_source_count': len(inputs),
                        'configuration_inputs_verified': True,
                        'configuration_components': configuration_components,
                        'kernel_source_sha256': hashlib.sha256(json.dumps(inputs, sort_keys=True).encode()).hexdigest(),
                        'linked_default_and_overrides_verified': True,
                        'shim_host_checked': True, 'shim_qemu_synthetic_checked': True,
                        'one_kernel_for_both_layouts': True, 'hardware_executed': False,
                        'firmware_booted': False}
    retained = []
    for bundle in bundles:
        destination = OUT / ('default' + default) / Path(bundle).name
        shutil.copytree(bundle, destination, dirs_exist_ok=True)
        if sha(destination / 'xnu-kernel') != result['kernel_sha256']:
            raise ValueError('Retained firmware bundle kernel changed')
        retained.append(str(destination))
    save('build-default' + default + '.json', dict(result, bundles=retained))
    save('build.json', result)
    print('Offline ABI build:', OUT / 'build.json', flush=True)
    audit(allow_stale=True)


def audit(allow_stale=False):
    save('final-audit.json', {'passed': False, 'hardware_executed': False})
    inputs = kernel_inputs()
    digest = hashlib.sha256(json.dumps(inputs, sort_keys=True).encode()).hexdigest()
    builds, stale = [], []
    for default in ('13', '14'):
        path = OUT / ('build-default' + default + '.json')
        result = json.loads(path.read_text()) if path.exists() else {}
        if not result.get('passed') or result.get('kernel_source_sha256') != digest:
            stale.append(default)
        builds.append(result)
    if stale:
        save('final-audit.json', {'passed': False, 'stale_defaults': stale,
                                 'kernel_source_sha256': digest, 'hardware_executed': False})
        if allow_stale:
            print('Cross-default audit needs a current build for default(s): ' + ', '.join(stale), flush=True)
            return
        raise RuntimeError('Rebuild stale ABI default(s): ' + ', '.join(stale))
    checks = json.loads((OUT / 'checks.json').read_text())
    if not all(checks.get(field) for field in ('passed', 'task_vm_info_source_tests', 'mac_spawn_source_tests', 'importance_source_tests', 'vfs_purge_source_tests',
            'resource_control_source_tests', 'footprint_source_tests', 'ledger_peaks_source_tests', 'footprint_limit_source_tests', 'memorystatus_footprint_source_tests', 'original_task_policy_reference_checked', 'task_policy_source_tests', 'iopolicy_source_tests', 'arm_timer_source_tests', 'configuration_cache_checked', 'rusage_source_tests', 'host_uuid_source_tests', 'task_suspension_source_tests', 'task_purgeable_source_tests', 'socket_extension_source_tests', 'original_uuid_policy_reference_checked',
            'uuid_policy_source_tests', 'socket_option_source_tests', 'tcp_info_source_tests',
            'connection_query_source_tests', 'system_override_source_tests', 'flow_divert_source_and_reference_checked', 'mptcp_foundation_source_and_reference_checked', 'codesign_source_checked', 'mptcp_timer_source_checked', 'sigpup_source_checked')):
        raise RuntimeError('ABI source checks are incomplete')
    task_policy = json.loads((OUT / 'checks/taskpolicy-original.json').read_text())
    if not (task_policy.get('passed') and task_policy.get('reference_sha256') ==
            '6b45ff035f0ed18f2fe44b942a257359a7773cb7dbf4b432d9b3f2b04c710293' and
            len(task_policy.get('set_cases',[]))==158 and len(task_policy.get('get_cases',[]))==128 and
            len(task_policy.get('calculator_cases',[]))==14 and len(task_policy.get('firmware_client_cases',[]))==11 and
            task_policy.get('suppression_setter_error')==4):
        raise RuntimeError('Original ARM task-policy ABI evidence is incomplete')
    iopolicy = json.loads((OUT / 'checks/iopolicy-original.json').read_text())
    if not (iopolicy.get('passed') and iopolicy.get('reference_sha256') ==
            '6b45ff035f0ed18f2fe44b942a257359a7773cb7dbf4b432d9b3f2b04c710293' and
            iopolicy.get('original_vfs_atomic16_executed') and len(iopolicy.get('cases', [])) == 53 and
            len(iopolicy.get('firmware_client_cases', [])) == 48):
        raise RuntimeError('Original ARM I/O policy evidence is incomplete')
    timers = json.loads((OUT / 'checks/timers-original.json').read_text())
    if not (timers.get('passed') and timers.get('reference_sha256') ==
            '6b45ff035f0ed18f2fe44b942a257359a7773cb7dbf4b432d9b3f2b04c710293' and
            len(timers.get('coalescing_cases', [])) == 144 and len(timers.get('firmware_client_cases', [])) == 30 and
            timers.get('original_saturates_deadline') and timers.get('original_rt_priority_disables_slop') and
            timers.get('original_latency_qos_does_not_change_slop')):
        raise RuntimeError('Original embedded ARM timer evidence is incomplete')
    records = []
    for default, result in zip(('13', '14'), builds):
        if (result['kernel_source_count'] != len(inputs) or sha(result['kernel']) != result['kernel_sha256'] or
                sha(result['debug_kernel']) != result['debug_kernel_sha256']):
            raise RuntimeError('ABI kernel artifact mismatch for default ' + default)
        if json.loads((OUT / ('kernel-inputs-default' + default + '.json')).read_text()) != inputs:
            raise RuntimeError('ABI input manifest mismatch for default ' + default)
        objects = OUT / ('objects' if default == '13' else 'objects-default14')
        if not result.get('configuration_inputs_verified') or verify_kernel_configuration(objects) != result.get('configuration_components'):
            raise RuntimeError('Compiled configuration is unverified for default ' + default)
        linked = json.loads((OUT / ('linked-checks-default' + default + '.json')).read_text())
        if not (linked.get('passed') and linked.get('original_and_native_vfs_purge_checked') and
                linked.get('original_and_native_resource_controls_checked') and
                linked.get('native_footprint_accounting_checked') and
                linked.get('native_ledger_peaks_and_warnings_checked') and
                linked.get('original_and_native_footprint_limits_checked') and
                linked.get('native_memorystatus_footprint_clients_checked') and
                linked.get('original_and_native_rusage_checked') and
                linked.get('original_and_native_host_uuid_checked') and
                linked.get('original_and_native_task_suspension_checked') and
                linked.get('original_and_native_task_purgeable_checked') and
                linked.get('original_and_native_socket_extensions_checked') and
                linked.get('original_and_native_uuid_policy_checked') and
                linked.get('original_and_native_socket_options_checked') and
                linked.get('original_and_native_tcp_info_checked') and
                linked.get('original_and_native_connection_queries_checked') and
                linked.get('original_and_native_system_override_checked') and
                linked.get('native_importance_kernel_receive_checked') and
                linked.get('native_task_policy_clients_checked') and
                linked.get('native_iopolicy_clients_checked') and
                linked.get('native_arm_timer_clients_checked') and
                linked.get('native_flow_divert_clients_checked') and
                linked.get('native_mptcp_foundation_checked') and
                linked.get('native_mptcp_wire_checked') and
                linked.get('native_mptcp_session_lifecycle_checked') and
                linked.get('native_mptcp_data_work_checked') and
                linked.get('native_mptcp_connection_work_checked') and
                linked.get('native_mptcp_timers_checked') and
                linked.get('native_mptcp_close_checked') and
                linked.get('native_codesign_abi_checked') and
                linked.get('native_sigpup_checked') and
                linked.get('native_mac_spawn_checked') and
                linked.get('original_and_native_task_vm_info_checked') and
                linked.get('full_syscall_table_reference_checked') and
                linked.get('kernel_sha256') == result['debug_kernel_sha256']):
            raise RuntimeError('ABI linked checks do not match default ' + default)
        objects = 'objects' if default == '13' else 'objects-default14'
        for kind in ('syscalls', 'taskinfo', 'spawnmac', 'importance', 'taskpolicy', 'iopolicy', 'timers', 'vfs', 'resource', 'footprint', 'ledger', 'footprintlimit', 'memorystatus', 'rusage', 'hostuuid', 'suspension', 'purgeable', 'socket', 'uuid', 'sockopts', 'tcpinfo', 'conninfo', 'overrides', 'flowdivert', 'mptcp', 'mptcpwire', 'mptcpsession', 'mptcptransport', 'mptcpconnect', 'mptcptimer', 'mptcpclose', 'codesign', 'sigpup'):
            detail = json.loads((OUT / 'checks' / (kind + '-linked-' + objects + '.json')).read_text())
            if not detail.get('passed') or detail.get('kernel_sha256') != result['debug_kernel_sha256']:
                raise RuntimeError(kind + ' linked checks are stale for default ' + default)
            if kind == 'flowdivert' and not (detail.get('native_control_registration_and_token_executed') and
                    detail.get('native_tcp4_tcp6_data_and_lifetime_executed') and detail.get('native_uuid_policy_and_dns_executed') and
                    detail.get('native_software_sha1_verified') and detail.get('native_protosw_base_and_layouts_checked') and
                    len(detail.get('firmware_client_cases', [])) == 12 and detail.get('counts', {}).get('connect_data_read_transfer_close') == 2 and
                    detail.get('counts', {}).get('reference_socket_option_errors') == 9 and
                    detail.get('counts', {}).get('native_failure_cases') == 3 and detail.get('counts', {}).get('close_interleaving_cases') == 1):
                raise RuntimeError('Native Flow Divert protocol, data lifetime and clients were not checked for default ' + default)
            if kind == 'mptcp' and not (detail.get('native_sha1_executed') and
                    detail.get('registration', {}).get('flags') == 0x318c and
                    len(detail.get('authentication', [])) == 12 and
                    len(detail.get('socket_options', [])) == 304 and
                    detail.get('disconnect', {}).get('cases') == 3 and
                    detail.get('socket_close', {}).get('cases') == 4 and
                    detail.get('checksums', {}).get('mbuf_and_pseudoheader_cases') == 388 and
                    detail.get('checksums', {}).get('dss_roundtrips') == 14 and
                    detail.get('full_transport_verified') is False):
                raise RuntimeError('MPTCP registration/authentication/packet foundation was not checked for default ' + default)
            if kind == 'mptcpwire' and not (detail.get('guard_pages_enabled') and
                    detail.get('native_software_sha1_executed') and
                    len(detail.get('handshakes', [])) == 12 and
                    detail.get('malformed_capable') == 26 and
                    len(detail.get('join', [])) == 4 and len(detail.get('dss', [])) == 16 and
                    detail.get('data_fin') == {'ordered': 1, 'duplicate': 1, 'malformed': 16} and
                    len(detail.get('failure_options', {}).get('accepted', [])) == 5 and
                    detail.get('failure_options', {}).get('ignored') == 44 and
                    len(detail.get('fastclose', {}).get('validation', [])) == 6 and
                    detail.get('fastclose', {}).get('malformed') == 39 and
                    detail.get('fastclose', {}).get('output_space_cases') == 6 and
                    detail.get('full_transport_verified') is False):
                raise RuntimeError('MPTCP v0 packet, authentication and failure cases were not checked for default ' + default)
            if kind == 'mptcpsession' and not (detail.get('lifecycle') == {
                    'created': 1, 'live_gc': 1, 'busy_gc': 1, 'detached': 1,
                    'worker_terminated': 1, 'disposed': 1, 'dirty_allocation_cleared': True} and
                    detail.get('failures') == ['reserve', 'zone', 'limit', 'thread'] and
                    detail.get('full_transport_verified') is False):
                raise RuntimeError('MPTCP session creation/worker/GC lifecycle was not checked for default ' + default)
            if kind == 'mptcptransport' and not (detail.get('native_user_send_mapping_retirement_and_worker_executed') and
                    detail.get('native_sbdrop_and_mapping_adjustment_executed') and
                    detail.get('output') == {'mappings': 3, 'rollover': True, 'full_ack_retirement': True} and
                    detail.get('input') == ['ordered', 'duplicate', 'overlap', 'future', 'future_chain', 'duplicate_future_chain'] and
                    detail.get('failover') == {'failed_path_preserved_sequence': True, 'alternate_path_sent': 2} and
                    detail.get('partial_ack') == {'partial_drop': 4, 'sent': 12, 'retired': 16} and
                    detail.get('user_send') == {'sent': 11, 'acknowledged': True, 'errors': 6} and
                    len(detail.get('selection', [])) == 8 and detail.get('full_transport_verified') is False):
                raise RuntimeError('MPTCP data mapping, worker input, ACK retirement and failover were not checked for default ' + default)
            if kind == 'mptcpconnect' and not (
                    [c.get('family') for c in detail.get('cases', [])] == [2, 30] and
                    all(c.get('native_token_and_idsn_initialized') and c.get('worker_established') and
                        c.get('pending_join_resumed') and c.get('connected_data_sent') == 14 and
                        c.get('connected_data_retired') for c in detail['cases']) and
                    detail.get('full_transport_verified') is False):
                raise RuntimeError('MPTCP IPv4/IPv6 connectx, key pool, establishment and pending work were not checked for default ' + default)
            if kind == 'mptcptimer' and not (detail.get('actual_timer_dispatch_and_mapped_retransmission_executed') and
                    detail.get('retransmit') == {'initial_mappings': 2, 'retransmitted_mappings': 6,
                        'partial_ack_restarts': True, 'full_ack_cancels': True, 'exact_deadline': True,
                        'repeated_start_preserves_deadline': True, 'data_ack_wakes_worker': True,
                        'duplicate_ack_no_wakeup': True, 'worker_retires_queue': True} and len(detail.get('clocks', [])) == 15 and
                    detail.get('independent') == {'independent_cancel': True, 'timewait_expires': True,
                        'empty_window_not_armed': True} and
                    detail.get('limit') == {'retries': 3, 'timeout_dispatch': 1, 'no_repeated_drop': True} and
                    detail.get('backpressure') == {'tcp_pending_not_armed': True,
                        'tcp_ack_worker_armed': True, 'data_retransmitted': True} and
                    detail.get('wrapping_clock') == {'wrap_safe_deadline': True, 'retransmissions': 1} and
                    detail.get('actual_drop') == {'no_subflow_timeout_close_executed': True, 'socket_error': 60} and
                    detail.get('scheduler_bridge') == {'actual_domain_callouts': 3, 'rearmed': 2,
                        'duplicate_schedule_prevented': True, 'full_ack_stops': True} and
                    detail.get('configuration_edges') == {'zero_interval_one_tick': True,
                        'huge_interval_saturates': True, 'retry_counter_no_signed_overflow': True} and
                    detail.get('full_transport_verified') is False):
                raise RuntimeError('MPTCP clock/timer/Data ACK/retransmission/domain-callout cases were not checked for default ' + default)
            if kind == 'mptcpclose' and not (detail.get('actual_connected_subflow_teardown_executed') and
                    detail.get('actual_worker_termination_and_pcb_disposal_after_close_executed') and
                    detail.get('original_reference_sha256') == '6b45ff035f0ed18f2fe44b942a257359a7773cb7dbf4b432d9b3f2b04c710293' and
                    detail.get('original_state_machine_entry') == '0x801c20a1' and
                    len(detail.get('original_state_machine_cases', [])) == 80 and
                    detail.get('native_state_machine_cases') == 80 and
                    [(c.get('family'), c.get('pending'), c.get('tcp_sockets_closed')) for c in detail.get('timeout', [])] ==
                        [(2, False, 1), (2, True, 2), (30, False, 1), (30, True, 2)] and
                    [(c.get('family'), c.get('simultaneous'), c.get('duplicate_fin_preserves_deadline')) for c in detail.get('timewait', [])] ==
                        [(2, False, True), (2, True, True), (30, False, True), (30, True, True)] and
                    detail.get('last_ack') == [{'family': 2, 'final_data_ack_closes': True}, {'family': 30, 'final_data_ack_closes': True}] and
                    [(c.get('family'), c.get('pending'), c.get('receiving_path_reset'), c.get('tcp_sockets_closed')) for c in detail.get('fastclose', [])] ==
                        [(2, False, True, 1), (2, True, True, 2), (30, False, True, 1), (30, True, True, 2)] and
                    detail.get('concurrent_transport_verified') is False and detail.get('full_transport_verified') is False):
                raise RuntimeError('MPTCP connected/pending-subflow timeout, TIME_WAIT, final ACK and FASTCLOSE cleanup were not checked for default ' + default)
            if kind == 'codesign' and not (detail.get('native_blob_identity_parser_and_enforcement_executed') and
                    [(c.get('original'), c.get('profile'), len(c.get('cases', []))) for c in detail.get('cases', [])] ==
                    [(True, 13, 72), (True, 14, 119), (False, 13, 119), (False, 14, 119)] and
                    len(detail.get('firmware_client_cases', [])) == 14 and
                    len(detail.get('native_enforcement_cases', [])) == 8 and
                    detail.get('original_darwin14_enforcement_compiled_enabled')):
                raise RuntimeError('Code-signing status layouts, additive operations, original handlers and firmware clients were not checked for default ' + default)
            if kind == 'sigpup' and not (detail.get('native_provider_mapping_blob_and_page_hash_paths_executed') and
                    detail.get('reference', {}).get('kernel_sha256') == '6b45ff035f0ed18f2fe44b942a257359a7773cb7dbf4b432d9b3f2b04c710293' and
                    len(detail.get('reference', {}).get('cases', [])) == 18 and
                    detail['reference'].get('provider_initialization_executed') is False and
                    detail.get('absent') == [{'profile': 13, 'absent_provider_cases': 18, 'invalid_provider_cases': 3},
                        {'profile': 14, 'absent_provider_cases': 18, 'invalid_provider_cases': 3}] and
                    [c.get('profile') for c in detail.get('cases', [])] == [13, 14] and
                    all(len(c.get('failures', [])) == 9 and all(c.get(k) for k in (
                        'unprivileged_install_rejected', 'large_path_rejected', 'size_overflow_rejected',
                        'failed_validation_unmapped', 'provider_immutable', 'negative_cache_reload',
                        'native_sha1_cdhash', 'native_blob_identity_queries', 'mapped_bytes_retained_after_blob_free')) and
                        c.get('guarded_provider_ranges') == 2 and c.get('failed_blob_publication_rolled_back') == 2 and
                        c.get('page_checks') == [{'corrupt': False, 'validated': True, 'tainted': False},
                            {'corrupt': True, 'validated': True, 'tainted': True}] for c in detail['cases']) and
                    [(c.get('profile'), c.get('code_limit'), c.get('cases')) for c in detail.get('partial_pages', [])] ==
                        [(p, 257, [{'kind': 'valid', 'tainted': False}, {'kind': 'padding_changed', 'tainted': False},
                            {'kind': 'covered_changed', 'tainted': True}]) for p in (13, 14)] and
                    detail.get('apple_sigpup_provider_verified') is False and
                    detail.get('actual_firmware_sigpup_consumer_verified') is False):
                raise RuntimeError('SigPUP provider/install/map/blob/page-hash cases and explicit provider/firmware limits were not checked for default ' + default)
            if kind == 'resource':
                profiles = [entry.get('profile') for entry in detail['reference_and_native']
                            if not entry['original'] and len(entry.get('exceptions', [])) == 1]
                if sorted(profiles) != [13, 14]:
                    raise RuntimeError('Resource exception layouts were not checked for default ' + default)
            if kind == 'footprint' and not (detail.get('native_accounting_executed') and
                    detail.get('native_iokit_ledger_bridge_executed') and
                    len(detail.get('template_entries', [])) == 10 and len(detail.get('cases', [])) == 8):
                raise RuntimeError('Native footprint ledger accounting was not checked for default ' + default)
            if kind == 'ledger' and not (detail.get('native_rolling_peaks_executed') and
                    detail.get('native_warning_callbacks_executed') and detail.get('native_dirty_initialization_executed') and
                    len(detail.get('cases',[]))==8):
                raise RuntimeError('Native rolling ledger peaks/warnings were not checked for default ' + default)
            if kind == 'footprintlimit':
                entries = detail.get('reference_and_native', [])
                if len(entries)!=2 or entries[0]['backend_cases']!=entries[1]['backend_cases'] or entries[0]['mig_cases']!=entries[1]['mig_cases'] or not any(
                        not entry['original'] and entry.get('native_ledger_and_privilege_executed') and entry.get('native_memorystatus_callback_executed') and
                        len(entry.get('backend_cases',[]))==7 and len(entry.get('mig_cases',[]))==7 and len(entry.get('firmware_client_cases',[]))==5 and
                        len(entry.get('native_cases',[]))==6 and len(entry.get('boot_cases',[]))==5 and
                        entry['native_cases'][-1].get('fatal_exit') for entry in entries):
                    raise RuntimeError('Footprint limits/MIG/ledger callback chain was not checked for default ' + default)
            if kind == 'memorystatus' and not (detail.get('native_policy_and_task_limits_executed') and
                    detail.get('native_ledger_accounting_executed') and detail.get('native_snapshot_collection_executed') and
                    detail.get('native_highwater_scan_and_queue_executed') and len(detail.get('cases',[]))==11 and
                    all(entry.get('actual_queue_removal') for entry in detail['cases'] if entry.get('snapshot_cause'))):
                raise RuntimeError('Memorystatus footprint policy/snapshot/scan clients were not checked for default ' + default)
            if kind == 'taskpolicy' and not (detail.get('native_mig_and_policy_executed') and
                    detail.get('native_calculator_executed') and detail.get('native_cpu_io_gpu_clients_executed') and
                    detail.get('native_task_reference_release_executed') and len(detail.get('set_cases',[]))==158 and
                    len(detail.get('get_cases',[]))==128 and len(detail.get('calculator_cases',[]))==14 and
                    len(detail.get('firmware_client_cases',[]))==11 and len(detail.get('native_cases',[]))==8):
                raise RuntimeError('Native task-policy protocol/calculator/clients were not checked for default ' + default)
            if kind == 'iopolicy' and not (detail.get('native_iopolicysys_and_requested_policy_executed') and
                    detail.get('native_vfs_atomic16_executed') and detail.get('native_spec_strategy_and_buffer_completion_executed') and
                    detail.get('native_four_tier_and_passive_executed') and detail.get('native_throttle_queue_and_timer_executed') and len(detail.get('native_cases', [])) == 6 and
                    detail.get('handler_cases') == iopolicy['cases'] and detail.get('firmware_client_cases') == iopolicy['firmware_client_cases'] and
                    all(d.get('existing_offsets_preserved') for d in detail.get('layouts', {}).values()) and len(detail.get('layouts', {})) == 3):
                raise RuntimeError('Native I/O policies/buffer lifecycle/clients were not checked for default ' + default)
            if kind == 'timers' and not (detail.get('native_timer_entry_and_arm_slop_executed') and
                    detail.get('native_mach_wait_trap_and_firmware_executed') and detail.get('native_rt_exemption_and_saturation_executed') and
                    len(detail.get('coalescing_cases', [])) == 144 and len(detail.get('native_cases', [])) == 2 and
                    detail.get('firmware_client_cases') == timers['firmware_client_cases']):
                raise RuntimeError('Native ARM timer/wait clients were not checked for default ' + default)
            if kind == 'rusage':
                native=[entry for entry in detail['reference_and_native'] if not entry['original']]
                if sorted(entry['profile'] for entry in native)!=[13,14] or not all(
                        entry.get('syscall_entry_executed') and entry.get('native_task_power_and_ledger_executed') and
                        len(entry.get('native_live_cases',[]))==3 and len(entry.get('firmware_client_cases',[]))==4 and
                        len(entry.get('legacy_cases',[]))==3 for entry in native):
                    raise RuntimeError('Native PIDRUSAGE accounting/client paths were not checked for default ' + default)
            if kind == 'syscalls' and not (detail.get('entries')==456 and detail.get('original_active_calls')==332 and
                    len(detail.get('matching_active_metadata',[]))==332 and detail.get('missing_original_calls')==[] and
                    detail.get('known_differences')==[]):
                raise RuntimeError('Full syscall table comparison was not checked for default ' + default)
            if kind == 'hostuuid':
                native=[entry for entry in detail['reference_and_native'] if not entry['original']]
                if sorted(entry['profile'] for entry in native)!=[13,14] or not all(
                        entry.get('native_mac_policy_dispatch') and len(entry.get('cases',[]))==len(entry.get('firmware_client_cases',[]))+31 and
                        len(entry.get('firmware_client_cases',[]))==(4 if entry['profile']==14 else 3) for entry in native):
                    raise RuntimeError('Native host UUID permissions/client paths were not checked for default ' + default)
            if kind == 'suspension' and not any(not entry['original'] and
                    entry.get('native_token_backend_executed') and entry.get('native_copyout_body_executed') and
                    len(entry.get('backend_cases',[]))==4 and len(entry.get('mig_cases',[]))==6 and
                    len(entry.get('native_notification_cases',[]))==2 and len(entry.get('firmware_client_cases',[]))==4
                    for entry in detail['reference_and_native']):
                raise RuntimeError('Native task suspension lifetime/client paths were not checked for default ' + default)
            if kind == 'purgeable':
                entries=detail.get('reference_and_native',[])
                if len(entries)!=2 or entries[0]['statistics_cases']!=entries[1]['statistics_cases'] or not any(
                        not entry['original'] and entry.get('native_producers_executed') and entry.get('vm_object_bytes')==152 and
                        len(entry.get('statistics_cases',[]))==4 and len(entry.get('native_cases',[]))==5 and
                        len(entry.get('mig_cases',[]))==7 and len(entry.get('firmware_client_cases',[]))==4 and
                        entry['overflow_case']['fifo_group7_bytes']==0x200000000 for entry in entries) or not any(
                        entry['original'] and entry['overflow_case']['fifo_group7_bytes']==0x100000000 for entry in entries):
                    raise RuntimeError('Native purgeable ownership/statistics/client paths were not checked for default ' + default)
            if kind == 'taskinfo' and not any(not entry['original'] and
                    entry.get('native_task_info_executed') and entry.get('page_walk_executed') and
                    entry.get('volatile_walk_executed') and len(entry.get('task_info_cases', [])) == 15 and
                    len(entry.get('mig_cases', [])) == 7 and len(entry.get('firmware_client_cases', [])) == 3 and
                    len(entry.get('native_accounting_cases', [])) == 8 and len(entry.get('native_reusable_cases', [])) == 3
                    for entry in detail['reference_and_native']):
                raise RuntimeError('Native task VM information was not checked for default ' + default)
            if kind == 'spawnmac' and (not detail.get('firmware_encoder', {}).get('executed') or not any(not entry['original'] and
                    entry.get('native_parser_executed') and len(entry.get('samples', [])) == 10 and
                    len(entry.get('native_helper_cases', [])) == 9 and
                    len(entry.get('native_policy_cases', [])) == 5
                    for entry in detail['reference_and_native'])):
                raise RuntimeError('Native MAC spawn backend was not checked for default ' + default)
            if kind == 'socket' and not any(not entry['original'] and
                    entry.get('native_factory_executed') and
                    sorted(case['target_pid'] for case in entry.get('identity_cases', [])) == [42, 100]
                    and sorted(case['indirect'] for case in entry.get('eight_word_argument_import', [])) == [False, True]
                    and len(entry.get('inet_protocol_cases', [])) == 16
                    for entry in detail['reference_and_native']):
                raise RuntimeError('Native socket identity/argument backend was not checked for default ' + default)
            if kind == 'socket' and not detail.get('firmware_connectx_encoder', {}).get('stack_restored'):
                raise RuntimeError('Firmware connectx encoder was not checked for default ' + default)
            if kind == 'uuid' and len(detail.get('native_network_policy_cases', [])) != 5:
                raise RuntimeError('Native UUID network policy was not checked for default ' + default)
            if kind == 'sockopts' and not any(not entry['original'] and
                    entry.get('native_option_dispatch_executed') and
                    entry.get('native_identity_cache_invalidation_checked') and
                    len(entry.get('samples', [])) == 30 for entry in detail['reference_and_native']):
                raise RuntimeError('Native socket options were not checked for default ' + default)
            if kind == 'tcpinfo' and not any(not entry['original'] and
                    entry.get('native_option_dispatch_executed') and
                    entry.get('native_auxiliary_fill_checked') and
                    sorted(set(case['profile'] for case in entry.get('samples', []))) == [13, 14]
                    and len(entry['samples']) == 38 for entry in detail['reference_and_native']):
                raise RuntimeError('Native TCP_INFO layouts were not checked for default ' + default)
            if kind == 'conninfo' and not any(not entry['original'] and
                    entry.get('native_protocol_control_executed') and
                    len(entry.get('samples', [])) == 180 for entry in detail['reference_and_native']):
                raise RuntimeError('Native connection queries were not checked for default ' + default)
        for ios, layout in ((6, 13), (7, 14)):
            bundle = OUT / ('default' + default) / ('bundle-ios' + str(ios))
            _audit_bundle(bundle, result['kernel_sha256'], layout)
        records.append({'default': int(default), 'kernel_sha256': result['kernel_sha256'],
                        'debug_kernel_sha256': result['debug_kernel_sha256'],
                        'same_kernel_in_ios6_and_ios7_bundles': True, 'vfs_purge_checked': True,
                        'resource_controls_checked': True, 'socket_extensions_checked': True,
                        'footprint_limits_checked': True, 'memorystatus_footprint_clients_checked': True,
                        'task_policy_clients_checked': True, 'iopolicy_clients_checked': True, 'arm_timer_clients_checked': True, 'flow_divert_clients_checked': True, 'mptcp_foundation_checked': True,
                        'mptcp_data_work_checked': True, 'mptcp_connect_work_checked': True,
                        'mptcp_native_timers_checked': True, 'mptcp_connected_close_checked': True,
                        'codesign_abi_checked': True, 'sigpup_abi_checked': True})
    current = json.loads((OUT / 'build.json').read_text())
    if not current.get('passed'):
        raise RuntimeError('The most recent ABI build has not passed')
    for ios, layout in ((6, 13), (7, 14)):
        _audit_bundle(OUT / ('bundle-ios' + str(ios)), current['kernel_sha256'], layout)
    references = json.loads((ROOT / 'analysis/ios7-abi-reference.json').read_text())['files']
    for entry in references:
        if sha(OUT / 'reference/xnu-2422.115.4' / entry['path']) != entry['sha256']:
            raise RuntimeError('Pinned source reference changed: ' + entry['path'])
    if (ROOT / 'README.md').read_bytes() != (OUT / 'before/README.md').read_bytes():
        raise RuntimeError('README differs from the task baseline')
    if inputs != kernel_inputs():
        raise RuntimeError('Kernel sources changed during the ABI audit')
    save('final-audit.json', {'passed': True, 'kernel_source_sha256': digest,
                             'kernel_source_count': len(inputs), 'builds': records,
                             'reference_files_verified': len(references),
                             'README_matches_task_baseline': True,
                             'hardware_executed': False, 'firmware_booted': False})
    print('Cross-default artifacts, linked checks, bundle hashes and README baseline verified.', flush=True)


def _audit_bundle(bundle, kernel_hash, layout):
    manifest = json.loads((bundle / 'manifest.json').read_text())
    if ('arm_user_darwin=' + str(layout) not in manifest['bootargs'].split() or
            manifest['files']['xnu-kernel']['sha256'] != kernel_hash):
        raise RuntimeError('ABI bundle layout/kernel mismatch: ' + str(bundle))
    for name, entry in manifest['files'].items():
        path = bundle / name
        if path.stat().st_size != entry['size'] or sha(path) != entry['sha256']:
            raise RuntimeError('ABI bundle artifact changed: ' + str(path))
    for line in (bundle / 'SHA256SUMS').read_text().splitlines():
        digest, name = line.split(maxsplit=1)
        if sha(bundle / name.lstrip('*')) != digest:
            raise RuntimeError('ABI bundle checksum mismatch: ' + str(bundle / name))


if __name__ == '__main__':
    actions = {'abi-analyze': analyze, 'abi-check': check, 'abi-payload': payload, 'abi-audit': audit,
               'abi-linked-check': linked_check, 'abi-build': build}
    if len(sys.argv) != 2 or sys.argv[1] not in actions:
        raise SystemExit('Use tools/run-nexus7.sh abi-analyze|abi-check|abi-payload|abi-linked-check|abi-build|abi-audit')
    actions[sys.argv[1]]()
