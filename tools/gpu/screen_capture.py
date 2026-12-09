"""Read back actual LCD scanout, staging large captures on the target HFS volume."""
import argparse
import base64
from collections import Counter
import datetime
import fcntl
import hashlib
import importlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import time
import zlib


def decode(data, output, source):
    try:
        return _decode(data, output, source)
    except (RuntimeError, ValueError) as first:
        # The serial console can also use a bare CR between complete lines.
        # Try that interpretation only when the original stream fails; the
        # PNG length, stream CRC and every chunk CRC still have to agree.
        lines=data.replace(b'\r\n',b'\n').replace(b'\r',b'\n')
        if lines==data.replace(b'\r',b''):raise
        try:return _decode(lines, output, source)
        except (RuntimeError, ValueError):raise first


def decode_previews(data, output, source):
    records=re.findall(rb'N7_SCREEN_BEGIN [^\r\n]*.*?N7_SCREEN_END bytes=\d+ crc=[0-9a-fA-F]+',data,re.S)
    if len(records)!=data.count(b'N7_SCREEN_BEGIN'):
        raise RuntimeError('Incomplete UI evidence capture: '+str(source))
    return [decode(record,output,source) for record in records]


def check_decoder():
    import contextlib,io,tempfile
    def chunk(kind,data):
        return struct.pack('>I',len(data))+kind+data+struct.pack('>I',zlib.crc32(kind+data))
    png=(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',2,1,8,2,0,0,0))+
         chunk(b'IDAT',zlib.compress(b'\0\xff\0\0\0\xff\0'))+chunk(b'IEND',b''))
    encoded=base64.b64encode(png);split=len(encoded)//2
    head=('N7_SCREEN_BEGIN bytes=%d width=2 height=1 row=4\n'%len(png)).encode()
    end=('N7_SCREEN_END bytes=%d crc=%08x\n'%(len(png),zlib.crc32(png))).encode()
    bare=head+b'N7_SCREEN_DATA '+encoded[:split]+b'\rN7_SCREEN_DATA '+encoded[split:]+b'\r'+end
    mux=(head+b'N7_SCREEN_DATA '+encoded[:split]+b'\r[tegra-usb] Mux tx bytes=4\r\n\r'+encoded[split:]+b'\n'+end)
    with tempfile.TemporaryDirectory(prefix='nexus7-capture-check-') as temp,contextlib.redirect_stdout(io.StringIO()):
        output=Path(temp);paths=decode_previews(bare+mux,output,'modeled UART')
        assert len(paths)==2 and all(p.read_bytes()==png for p in paths)
        for bad in (bare.replace(end,b'N7_SCREEN_END bytes=1 crc=00000000\n'),bare[:-len(end)],
                    bare.replace(b'width=2',b'width=3'),bare.replace(encoded[:split],b'A'*split)):
            try:decode_previews(bad,output,'corrupted UART')
            except (RuntimeError,ValueError):pass
            else:raise AssertionError('Corrupted capture accepted')
    print('PASS: multiple scanout PNGs, bare-CR framing, interrupted base64, length/stream/chunk CRC and geometry rejection')


def _decode(data, output, source):
    text = data.decode('ascii', errors='replace').replace('\r', '')
    # USBMux diagnostics can interrupt a UART write even inside a base64
    # token. Remove only that known complete kernel line; PNG length, stream
    # CRC and each chunk CRC below still prove exact pixel-byte recovery.
    text = re.sub(r'\[tegra-usb\] Mux [^\n]*\n', '', text)
    begin = re.search(r'^N7_SCREEN_BEGIN ([^\n]+)\n', text, re.M)
    end = re.search(r'^N7_SCREEN_END bytes=(\d+) crc=([0-9a-fA-F]+)$', text, re.M)
    if not begin or not end or begin.end() > end.start():
        error = re.search(r'N7_SCREEN_ERROR[^\n]*', text)
        raise RuntimeError(error.group() if error else 'Incomplete scanout capture: ' + str(source))
    metadata = {key: int(value, 16 if key in ('options', 'scanout', 'command', 'pwm', 'panel') else 10)
                for key, value in re.findall(r'(\w+)=([0-9a-fA-F]+)(?:\s|$)', begin[1])}
    sequence = re.search(r'vblank=(\d+),(\d+)', begin[1])
    if sequence:
        metadata['vblank'] = int(sequence[1]) + (int(sequence[2]) << 32)
    encoded = ''.join(re.findall(r'^N7_SCREEN_DATA ([A-Za-z0-9+/=]+)$',
                                text[begin.end():end.start()], re.M))
    png = base64.b64decode(encoded, validate=True)
    if (len(png) != int(end[1]) or len(png) != metadata['bytes'] or
            zlib.crc32(png) != int(end[2], 16)):
        raise RuntimeError('Incomplete/corrupted scanout PNG: snapshot CRC did not match')
    if png[:8] != b'\x89PNG\r\n\x1a\n' or len(png) > 4 * 1024 * 1024:
        raise RuntimeError('Invalid scanout PNG signature/size')
    offset, packed, seen = 8, bytearray(), []
    while offset < len(png):
        if offset + 12 > len(png):
            raise RuntimeError('Truncated PNG chunk')
        size = struct.unpack_from('>I', png, offset)[0]
        kind = png[offset+4:offset+8]
        payload = png[offset+8:offset+8+size]
        if offset + size + 12 > len(png):
            raise RuntimeError('Truncated PNG chunk')
        crc = struct.unpack_from('>I', png, offset+8+size)[0]
        if zlib.crc32(kind + payload) != crc:
            raise RuntimeError('PNG chunk CRC mismatch')
        if kind == b'IHDR':
            if struct.unpack('>IIBBBBB', payload) != (metadata['width'], metadata['height'], 8, 2, 0, 0, 0):
                raise RuntimeError('Scanout PNG geometry/format mismatch')
        elif kind == b'IDAT':
            packed.extend(payload)
        elif kind != b'IEND' or size:
            raise RuntimeError('Unexpected scanout PNG chunk')
        seen.append(kind)
        offset += size + 12
    if seen != [b'IHDR', b'IDAT', b'IEND']:
        raise RuntimeError('Invalid scanout PNG chunk sequence')
    row = metadata['width'] * 3 + 1
    expected = row * metadata['height']
    inflater = zlib.decompressobj()
    raw = inflater.decompress(packed, expected + 1)
    if len(raw) != expected or not inflater.eof or inflater.unused_data:
        raise RuntimeError('Scanout PNG pixel stream size mismatch')
    colors, digest = Counter(), hashlib.sha256()
    for y in range(metadata['height']):
        scanline = raw[y*row:(y+1)*row]
        if scanline[0] != 0:
            raise RuntimeError('Unexpected scanout PNG row filter')
        rgb = scanline[1:]
        digest.update(rgb)
        colors.update(zip(rgb[0::3], rgb[1::3], rgb[2::3]))
    output.mkdir(parents=True, exist_ok=True)
    stem = datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')
    path = output / (stem + '.png')
    path.write_bytes(png)
    metadata.update(source='active DC bank, owned scanout; BGRA scanout converted to RGB565 only for capture',
                    capture_log=str(source), png=str(path), sha256=hashlib.sha256(png).hexdigest(),
                    pixel_sha256=digest.hexdigest(), unique_colors=len(colors),
                    largest_color_pixels=max(colors.values()),
                    common_colors=[{'rgb': rgb, 'pixels': count} for rgb, count in colors.most_common(8)],
                    snapshot_crc_verified=True, png_chunks_verified=True,
                    panel_physical_evidence='User confirmed full color bars earlier; this capture has no camera observation.')
    path.with_suffix('.json').write_text(json.dumps(metadata, indent=2) + '\n')
    print('Active LCD scanout captured:', path, flush=True)
    print(json.dumps(metadata, indent=2), flush=True)
    return path


def execute(setup, commands, log_path):
    """Use the existing sole console owner, or acquire it when no monitor is active."""
    # Enqueue and its completion/log boundary form one transaction. Two host
    # callers must not both use the previous queue length as their own index.
    with (setup.OUT/'console-command.lock').open('w') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX)
        return _execute(setup,commands,log_path)


def _execute(setup, commands, log_path):
    active = setup.OUT / 'active-console.json'
    if active.exists():
        record = json.loads(active.read_text())
        os.kill(record['pid'], 0)
        directory = Path(record['directory'])
        serial = directory / 'serial.log'
        # Earlier queued commands may emit another capture header. Wait for
        # them before choosing this capture's log boundary, so their output
        # cannot be mistaken for the PNG sent by our command.
        previous = len(json.loads((directory / 'commands.json').read_text()))
        completed = directory / 'completed.json'
        finished = json.loads(completed.read_text())['count'] if completed.exists() else 0
        startup = 180 if not (directory / 'results.json').exists() else 0
        until = time.monotonic() + startup + 180 * max(1, previous - finished)
        while finished < previous:
            if not active.exists():
                raise RuntimeError('Device console stopped before pending commands completed: ' + str(serial))
            if time.monotonic() >= until:
                raise RuntimeError('Timed out waiting for pending console commands: ' + str(serial))
            time.sleep(.25)
            finished = json.loads(completed.read_text())['count'] if completed.exists() else 0
        start = serial.stat().st_size
        target = previous + len(commands)
        setup.enqueue(commands)
        # Include paced command/wrapper staging and readback, in addition
        # to the native execution's own timeout.
        # A request can be queued while the console owner is still booting
        # and preparing bash, even when no earlier user command is queued.
        until = time.monotonic() + startup + 180 * len(commands)
        while time.monotonic() < until:
            completed = directory / 'completed.json'
            rebooted = setup.is_reboot_command(commands[-1]) and not active.exists()
            if rebooted or (completed.exists() and json.loads(completed.read_text())['count'] >= target):
                with serial.open('rb') as stream:
                    stream.seek(start)
                    data = stream.read()
                log_path.write_bytes(data)
                return data
            if not active.exists():
                raise RuntimeError('Device console stopped before capture commands completed: ' + str(serial))
            time.sleep(.25)
        raise RuntimeError('Timed out waiting for capture commands: ' + str(serial))
    with log_path.open('wb') as log:
        console = setup.Console(setup.PORT, log)
        try:
            console.write(b'\x03\r\n')
            data, until = b'', time.monotonic() + 15
            retry = time.monotonic() + 1
            while time.monotonic() < until:
                data += console.read(.2)
                if setup.PROMPT.search(data) or setup.U.PROMPT.search(data):
                    break
                if time.monotonic() >= retry:
                    console.write(b'\r\n')
                    retry = time.monotonic() + 1
            if not setup.PROMPT.search(data):
                raise RuntimeError('Screen capture requires the native userland console')
            console.prepare_shell()
            for command in commands:
                data += setup.command(console, command, 90)
            return data
        finally:
            console.close()


def native_awake(command):
    # A console process's GSEventResetIdleTimer did not keep the panel on.
    # Reissue the native undim request while taking/transmitting the snapshot;
    # preserve navigation and the user's idle preferences. The subshell owns
    # cleanup, and the wake loop is bounded even if the console disconnects.
    return ('( for n7_wake_round in {1..60}; do '
            '/usr/bin/nexus7-mobilefb-probe undim >/dev/null 2>&1; sleep 3; '
            'done </dev/null >/dev/null 2>&1 & n7_capture_awake=$!; '
            'trap \'kill "$n7_capture_awake" 2>/dev/null || :\' EXIT; ' + command + ' )')


def capture(root, arguments=()):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--log', type=Path, help='decode an already collected capture without accessing hardware')
    parser.add_argument('--collect-only', action='store_true', help='read staged captures while already in U-Boot')
    parser.add_argument('--wake', action='store_true', help='request normal framebuffer power-on before capturing')
    parser.add_argument('--home', action='store_true', help='dispatch a native Home button press before capturing')
    parser.add_argument('--undim', action='store_true', help='wake through SpringBoard without navigating Home')
    parser.add_argument('--preview', action='store_true', help='read a half-size live scanout over UART without rebooting')
    parser.add_argument('--preview-scale',type=int,choices=(2,4),default=2,
                        help='sample spacing for a live UART preview; full captures remain 800x1280')
    parser.add_argument('--legacy',action='store_true',help='diagnose the original chunk-read path instead of mapping')
    parser.add_argument('--count', type=int, default=1)
    parser.add_argument('--interval', type=int, default=5)
    args = parser.parse_args(arguments)
    root = Path(root).resolve()
    output = root / 'build/gpu-device/screens'
    if args.log:
        return [decode(args.log.read_bytes(), output, args.log)]
    if not 1 <= args.count <= 32 or not 1 <= args.interval <= 30 or args.count*args.interval>60:
        raise ValueError('Capture count must be1..32; interval1..30 seconds; burst at most60 seconds')
    sys.path.insert(0, str(root / 'tools'))
    setup = importlib.import_module('setup-userland')
    directory = output / datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ')
    directory.mkdir(parents=True)
    if args.preview:
        if args.collect_only or args.count!=1 or args.wake:
            raise ValueError('Live preview requires count1 and native Home/undim wake, without collect-only/forced power')
        wake = '/usr/bin/nexus7-mobilefb-probe undim && ' if args.undim else ''
        if args.home:
            wake = '/usr/bin/nexus7-mobilefb-probe home && sleep 7 && '
        source=directory/'preview-console.log'
        mode='thumbnail' if args.preview_scale==2 else 'miniature'
        if args.legacy:mode='legacy-'+mode
        command=wake+'/usr/bin/nexus7-mobilefb-probe '+mode
        if args.undim or args.home:
            command=native_awake(command)
        for attempt in range(2):
            current=source if not attempt else directory/'preview-retry-console.log'
            from usb_ssh import available,run as remote
            if available(root):
                try:
                    data=remote(root,command,capture=True).encode()
                except subprocess.CalledProcessError as error:
                    current.write_text(error.stdout or '')
                    raise RuntimeError('Native preview failed; target output: '+str(current)) from error
                current.write_bytes(data)
            else:
                data=execute(setup,[command],current)
            try:return [decode(data,output,current)]
            except RuntimeError as error:
                if attempt or 'CRC' not in str(error):raise
                print('Live UART snapshot CRC failed; retrying one complete snapshot',flush=True)
    if not args.collect_only:
        if args.legacy and args.wake:
            raise ValueError('Legacy diagnostic captures use native --undim, without forced power')
        mode = 'legacy-capture' if args.legacy else 'wake-capture' if args.wake else 'capture'
        # Run the complete burst on the target. UART staging between frames
        # used to stretch a one-second interval to tens of seconds and miss
        # transient native UI frames. Wake once, preserving subsequent state.
        indices = ' '.join(map(str, range(args.count)))
        path = '/private/var/tmp/nexus7-screen-$n.log'
        wake = '/usr/bin/nexus7-mobilefb-probe home && sleep 7 && ' if args.home else ''
        if args.undim:
            wake = '/usr/bin/nexus7-mobilefb-probe undim && sleep 7 && '
        commands = [wake + 'for n in ' + indices + '; do /usr/bin/nexus7-mobilefb-probe ' +
                    mode + ' > ' + path + ' || break; sleep ' + str(args.interval) + '; done',
                    'for n in ' + indices + '; do [ -f ' + path + ' ] || break; head -1 ' + path + '; tail -1 ' + path + '; done']
        if args.undim or args.home:
            commands[0]=native_awake(commands[0])
        data = execute(setup, commands, directory / 'capture-console.log')
        valid = data.count(b'N7_SCREEN_BEGIN')
        if (valid and valid < args.count and data.count(b'N7_SCREEN_END') == valid and
                b'N7_SCREEN_ERROR status=e00002d8' in data):
            print('Native display powered down during burst; collecting', valid, 'completed snapshots', flush=True)
            args.count = valid
        if valid != args.count or data.count(b'N7_SCREEN_END') != args.count:
            raise RuntimeError('Capture failed; see ' + str(directory / 'capture-console.log'))
        execute(setup, ['/usr/bin/nexus7-mobilefb-probe surfaces > /private/var/tmp/nexus7-surface-state.log',
                        'exec /sbin/nexus7-reboot'], directory / 'reboot-console.log')
    paths = []
    with setup.ums() as partition:
        for index in range(args.count):
            name = 'nexus7-screen-' + str(index) + '.log'
            data = setup.volume(partition, 'cat', '/private/var/tmp/' + name)
            source = directory / name
            source.write_bytes(data)
            paths.append(decode(data, output, source))
        source = directory / 'nexus7-surface-state.log'
        source.write_bytes(setup.volume(partition, 'cat', '/private/var/tmp/' + source.name))
    (directory / 'captures.json').write_text(json.dumps([str(p) for p in paths], indent=2) + '\n')
    return paths
