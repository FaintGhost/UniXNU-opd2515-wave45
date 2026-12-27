#!/usr/bin/env python3
"""Read OPD sensor files from Android into memory. Write private output outside Git."""
import argparse
import io
from pathlib import Path, PurePosixPath
import struct
import subprocess
import tarfile

LIMIT = 2 * 1024 * 1024
HEADER = struct.Struct("<8sII")
ENTRY = struct.Struct("<96sII")
ROOT = 'mnt/vendor/persist/sensors/registry'
VENDOR = 'vendor/etc/sensors'
ODM = 'odm/etc/sensor'


def pack(entries):
    names = sorted(entries)
    if not 0 < len(names) <= 4096:
        raise ValueError("invalid registry count")
    cursor = HEADER.size + len(names) * ENTRY.size
    table, data = bytearray(), bytearray()
    for key in names:
        raw = key.encode('ascii')
        if not raw or len(raw) >= 96 or b'\0' in raw or any(
                part in ('', '.', '..') for part in key.split('/')):
            raise ValueError("invalid key")
        body = entries[key]
        table.extend(ENTRY.pack(raw, cursor, len(body)))
        data.extend(body)
        cursor += len(body)
        if cursor > LIMIT:
            raise ValueError("registry exceeds kernel limit")
    return HEADER.pack(b'OPDSNSR1', len(names), cursor) + table + data


def verify(blob, entries):
    if len(blob) > LIMIT or HEADER.unpack_from(blob) != (b'OPDSNSR1', len(entries), len(blob)):
        raise ValueError("registry header mismatch")
    pos = HEADER.size + ENTRY.size * len(entries)
    for i, name in enumerate(sorted(entries)):
        path, off, size = ENTRY.unpack_from(blob, HEADER.size + ENTRY.size * i)
        if (path != name.encode().ljust(96, b'\0') or off != pos or
                size != len(entries[name]) or blob[off:off+size] != entries[name]):
            raise ValueError("registry entry mismatch")
        pos += size
    if pos != len(blob):
        raise ValueError("unexpected trailing data")


def capture(adb, serial):
    def read(command):
        return subprocess.run([adb, '-s', serial, 'exec-out', 'su', '-c', command],
                              capture_output=True, check=True, timeout=60).stdout
    if read('id -u').strip() != b'0':
        raise RuntimeError("root read access required")
    files = {}
    # Ordered most-specific first; tar_roots lists ODM once so config/ is never archived twice.
    paths = [
        (ROOT + '/registry', 'sensors/registry'),
        (VENDOR + '/config', 'sensors/config'),
        (ODM + '/config', 'odm/config'),
        (ODM, 'odm/sensor'),
    ]
    tar_roots = (ROOT + '/registry', VENDOR + '/config', ODM)
    single = {ROOT+'/'+k: 'sensors/regroot/'+k for k in ('sns_reg_version', 'parsed_file_list.csv')}
    single[VENDOR+'/sns_reg_config'] = 'sensors/sns_reg.conf'
    stream = read('cd / && tar -cf - ' + ' '.join([*tar_roots, *single]))
    with tarfile.open(fileobj=io.BytesIO(stream), mode='r:') as archive:
        for item in archive:
            if item.isdir():
                continue
            path = PurePosixPath(item.name)
            if not item.isreg() or item.size > LIMIT or '..' in path.parts:
                raise ValueError("unexpected member")
            name = single.get(str(path))
            if name is None:
                for base, prefix in paths:
                    if path.is_relative_to(base):
                        name = prefix + '/' + path.relative_to(base).as_posix()
                        break
                else:
                    raise ValueError("unexpected capture path")
            if name in files:
                raise ValueError("duplicate member")
            files[name] = archive.extractfile(item).read()
    required_prefixes = {prefix for _, prefix in paths}
    if (not set(single.values()) <= files.keys() or
            'odm/config/json_list' not in files or
            not all(any(k.startswith(v + '/') for k in files) for v in required_prefixes)):
        raise ValueError("incomplete sensor capture")
    for key in ('soc_id', 'hw_platform', 'platform_subtype', 'platform_subtype_id',
                'platform_version', 'revision'):
        value = read('cat /sys/devices/soc0/' + key).strip()
        if not value or len(value) > 80 or b':' in value:
            raise ValueError("missing socinfo")
        files['socinfo/' + key] = value + b'\n'
    return files


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--adb', required=True)
    parser.add_argument('--serial', required=True)
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    target = args.out.resolve()
    if any((p / '.git').exists() for p in target.parents):
        parser.error("private calibration output cannot be inside Git")
    items = capture(args.adb, args.serial)
    payload = pack(items)
    verify(payload, items)
    with target.open('xb') as output:
        output.write(payload)
    verify(target.read_bytes(), items)
    print(f'Verified {len(items)} entries, {len(payload)} bytes')
