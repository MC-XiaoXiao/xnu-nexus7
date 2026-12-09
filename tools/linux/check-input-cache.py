#!/usr/bin/env python3
"""Invalidate XNU objects by dependency contents, including restored old files."""
import argparse
import hashlib
import json
from pathlib import Path
import shlex


def dependencies(target):
    result = {}
    for manifest in target.rglob('Makedep'):
        for line in manifest.read_text().replace('\\\n', ' ').splitlines():
            if line.startswith('#') or ': ' not in line:
                continue
            name, inputs = line.split(': ', 1)
            if Path(name).suffix not in ('.o', '.cpo', '.po'):
                continue
            obj = manifest.parent / name
            if obj.parent != manifest.parent:
                raise ValueError('Unexpected dependency target: ' + name)
            for item in shlex.split(inputs):
                path = Path(item)
                if not path.is_absolute():
                    path = manifest.parent / path
                if path.is_file():
                    result.setdefault(obj, set()).add(path.resolve())
    return result


def check(target, commit=False):
    stamp = target / 'nexus7-inputs.json'
    owners = dependencies(target)
    current = {str(path): hashlib.sha256(path.read_bytes()).hexdigest()
               for path in {p for paths in owners.values() for p in paths}}
    if commit:
        target.mkdir(parents=True, exist_ok=True)
        temporary = stamp.with_suffix('.tmp')
        temporary.write_text(json.dumps(current, sort_keys=True) + '\n')
        temporary.replace(stamp)
        return
    if stamp.exists():
        before = json.loads(stamp.read_text())
        changed = {path for path, digest in current.items()
                   if before.get(path) != digest}
        stale = {obj for obj, paths in owners.items()
                 if any(str(p) in changed for p in paths)}
    else:
        # Unknown objects might already be newer than restored sources.
        stale = {p for p in target.rglob('*')
                 if p.suffix in ('.o', '.cpo', '.po') and p.is_file()}
    count = 0
    for obj in stale:
        if obj.exists():
            obj.unlink()
            count += 1
        for suffix in ('.d', '.d~'):
            obj.with_suffix(suffix).unlink(missing_ok=True)
    if count:
        print('Dependency contents changed or unknown: rebuilding', count,
              'objects', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('target', type=Path)
    parser.add_argument('--commit', action='store_true')
    args = parser.parse_args()
    check(args.target, args.commit)
