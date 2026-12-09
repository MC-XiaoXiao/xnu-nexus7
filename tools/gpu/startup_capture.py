"""Read bounded diagnostic startup thumbnails through the unified runner."""
import datetime
import json
from pathlib import Path
import re
import struct
import zlib
from usb_ssh import run, device_run


def png(path, width, height, rgb):
    def chunk(kind, data):
        return struct.pack('>I', len(data))+kind+data+struct.pack('>I', zlib.crc32(kind+data))
    rows = b''.join(b'\0'+rgb[y*width*3:(y+1)*width*3] for y in range(height))
    path.write_bytes(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR', struct.pack('>2I5B', width, height, 8, 2, 0, 0, 0))+
                     chunk(b'IDAT', zlib.compress(rows))+chunk(b'IEND', b''))


def capture(root):
    root = Path(root).resolve()
    out = root / 'build/gpu-device/screens' / ('startup-' + datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ'))
    out.mkdir(parents=True)
    text = run(root, '/usr/bin/nexus7-mobilefb-probe frames', capture=True)
    (out / 'capture.log').write_text(text)
    timebase = re.search(r'^N7_TIMEBASE numer=(\d+) denom=(\d+)$', text, re.M)
    if not timebase or not int(timebase[2]):
        raise RuntimeError('Missing startup capture timebase')
    rows = []
    sheet_width, sheet_height = 8*160, 8*280
    sheet = bytearray([32])*(sheet_width*sheet_height*3)
    digits = ('111101101101111','010110010010111','111001111100111','111001111001111',
              '101101111001001','111100111001111','111100111101111','111001001001001',
              '111101111101111','111101111001111')
    for match in re.finditer(r'^N7_IMAGE frame=(\d+) hex=([0-9a-f]+)$', text, re.M):
        data = bytes.fromhex(match[2])
        if len(data) != 40984:
            raise RuntimeError('Invalid startup image byte count')
        version, width, height, frame, ticks = struct.unpack_from('<4IQ', data)
        if (version, width, height) != (1, 80, 128) or frame != len(rows)+32 or frame != int(match[1]) or frame >= 96:
            raise RuntimeError('Invalid startup image identity/geometry')
        bgra = data[24:]
        rgb = bytes(value for i in range(0,len(bgra),4) for value in (bgra[i+2],bgra[i+1],bgra[i]))
        path = out / ('frame-%02d.png' % frame)
        png(path,width,height,rgb)
        seconds = ticks * int(timebase[1]) / int(timebase[2]) / 1e9
        x, y = len(rows) % 8 * 160, len(rows) // 8 * 280
        for sy in range(256):
            row = b''.join(rgb[((sy//2)*width+sx//2)*3:((sy//2)*width+sx//2)*3+3] for sx in range(160))
            offset = ((y+24+sy)*sheet_width+x)*3
            sheet[offset:offset+len(row)] = row
        for column, digit in enumerate('%02d' % frame):
            for bit, on in enumerate(digits[int(digit)]):
                if on == '1':
                    for dy in range(2):
                        for dx in range(2):
                            offset = ((y+6+bit//3*2+dy)*sheet_width+x+4+column*8+bit%3*2+dx)*3
                            sheet[offset:offset+3] = b'\xff'*3
        rows.append({'frame': frame, 'seconds': seconds, 'path': str(path)})
    if not rows:
        raise RuntimeError('No diagnostic startup images; use the kernel conf capture option')
    png(out/'contact-sheet.png',sheet_width,sheet_height,sheet)
    report = {'device_run': device_run(root), 'images': rows,
              'limitations': ['Instrumented startup; thumbnails are sampled before DC scanout.',
                              '80x128 thumbnails cannot establish optical tearing or animation frame rate.']}
    (out / 'capture.json').write_text(json.dumps(report, indent=2)+'\n')
    print('Startup frame capture:', out / 'contact-sheet.png', flush=True)
