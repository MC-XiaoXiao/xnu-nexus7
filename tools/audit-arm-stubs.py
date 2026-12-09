#!/usr/bin/env python3
"""Inventory panic stubs and object references in one ARM kernel build.

Object references establish link-time reachability, not runtime execution.
Includes data declarations separately: a successful link can hide a data stub.
"""
import argparse
import json
from pathlib import Path
import re
import subprocess

root = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--filelist', type=Path, required=True)
p.add_argument('--nm', required=True)
p.add_argument('--output', type=Path, required=True)
a = p.parse_args()
stubs = re.findall(r'^UNIMPLEMENTED_STUB\((\w+)\)',
                   (root/'xnu/osfmk/arm/stubs.s').read_text(), re.M)
refs = {symbol: [] for symbol in stubs}
objects = [Path(line.strip()) for line in a.filelist.read_text().splitlines() if line.strip()]
result = subprocess.run([a.nm, '-u', *map(str, objects)], check=True,
                        text=True, capture_output=True).stdout
current = None
for line in result.splitlines():
    if line.endswith(':'):
        current = line[:-1]
    elif line.strip() in refs and current:
        refs[line.strip()].append(current)
report = {'objects': len(objects), 'panic_stub_count': len(stubs),
          'note': 'Undefined object references do not prove runtime use; disabled features can retain stubs.',
          'stubs': [{'symbol': s, 'references': refs[s]} for s in stubs]}
a.output.parent.mkdir(parents=True, exist_ok=True)
a.output.write_text(json.dumps(report, indent=2)+'\n')
print(f'{len(stubs)} remaining panic stubs; {sum(bool(v) for v in refs.values())} referenced by linked objects')
for s, users in refs.items():
    if users:
        print(s + ': ' + ', '.join(Path(u).name for u in users))
