#!/usr/bin/env python3
import argparse
import hashlib
import json
import mmap
import os
import shutil
import struct
import sys
import tempfile

import xxhash

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nier_shader_extract as ne  # noqa: E402
import renut_shader_dump as rsd  # noqa: E402
import stfs_extract  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DLC_CPK = 'media/DLC01.cpk'


def coded(raw):
    return 'crilayla' if raw[:8] == b'CRILAYLA' else 'raw'


def container_name(blob):
    kind = 'vs' if struct.unpack_from('>I', blob, 0)[0] & 1 else 'ps'
    return f'{kind}_{xxhash.xxh3_64_hexdigest(blob)}'


def pair_record(data, file_name, entry, v_at, v_size, p_at, p_size):
    v_raw = bytes(data[v_at:v_at + v_size])
    p_raw = bytes(data[p_at:p_at + p_size])
    virtual, physical = ne.unpack(v_raw), ne.unpack(p_raw)
    heaps = [at for at, _ in ne.kpky_leaves(virtual) if virtual[at:at + 4] == b'HEAP']
    if not heaps:
        return None, []
    if physical[:4] == b'lzo\0':
        lzo = ne.LzoFile(physical)
        decoded = lzo.read(0, lzo.size)
        bases = [0] * len(heaps)
        p_codec = '+'.join(c for c in (coded(p_raw), 'nier_lzo') if c != 'raw')
    elif physical[:4] == b'KPKy':
        decoded = physical
        bases = [at for at, _ in ne.kpky_leaves(physical)]
        p_codec = coded(p_raw)
    else:
        decoded = physical
        bases = [0]
        p_codec = coded(p_raw)
    if len(bases) != len(heaps):
        raise SystemExit(f'{entry}: {len(heaps)} heaps, {len(bases)} physical parts')
    containers, blobs = [], []
    for heap, base in zip(heaps, bases):
        table, _, objects = struct.unpack_from('>III', virtual, heap + 8)
        count = struct.unpack_from('>I', virtual, heap + 28)[0]
        for i in range(count):
            at = heap + table + i * 32
            kind = virtual[at:at + 4]
            if kind not in ne.SHADER_TYPES:
                continue
            stage, container_at = ne.SHADER_TYPES[kind]
            _, _, obj, _, phys, phys_size, _ = struct.unpack_from('>7I', virtual, at + 4)
            header_at = heap + objects + obj + container_at
            flags, virtual_size, physical_size = struct.unpack_from('>III', virtual, header_at)
            if (flags & 0xFFFFFF00) not in ne.CONTAINER_FLAGS or physical_size != phys_size:
                raise SystemExit(f'{entry}: shader {i}: flags {flags:08X}, sizes {physical_size:#x}/{phys_size:#x}')
            phys_at = base + phys
            blob = virtual[header_at:header_at + virtual_size] + decoded[phys_at:phys_at + physical_size]
            containers.append({'at': header_at, 'length': virtual_size, 'phys_at': phys_at,
                               'phys_length': physical_size, 'sha256': hashlib.sha256(blob).hexdigest()})
            blobs.append(blob)
    record = {'file': file_name, 'entry': entry, 'offset': v_at, 'stored': v_size, 'size': len(virtual),
              'codec': coded(v_raw),
              'phys': {'offset': p_at, 'stored': p_size, 'size': len(decoded), 'codec': p_codec},
              'containers': containers}
    return record, blobs


def archive_records(path, file_name):
    records, blobs = [], []
    with open(path, 'rb') as handle, mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ) as data:
        for _, entry, v_at, v_size, p_at, p_size in ne.jobs_for(path, data, file_name):
            if not p_size:
                continue
            record, found = pair_record(data, file_name, entry.split('/', 1)[1], v_at, v_size, p_at, p_size)
            if record:
                records.append(record)
                blobs += found
    return records, blobs


def dlc_cpk(package, folder):
    p = stfs_extract.Stfs(package)
    by_index = {e['index']: e for e in p.entries()}
    for e in by_index.values():
        parts, x = [e['name']], e
        while x['parent'] != -1:
            x = by_index[x['parent']]
            parts.append(x['name'])
        if '/'.join(reversed(parts)).lower() != DLC_CPK.lower():
            continue
        out = os.path.join(folder, 'DLC01.cpk')
        left = e['size']
        with open(out, 'wb') as w:
            for b in p.chain(e['start'], e['blocks'], e['consecutive']):
                if left <= 0:
                    break
                chunk = p.read_block(b)[:min(stfs_extract.BLOCK, left)]
                w.write(chunk)
                left -= len(chunk)
        return out
    raise SystemExit(f'{package}: no {DLC_CPK}')


def image_heap_shaders(image):
    out = {}
    at = image.find(b'HEAP')
    while at >= 0:
        base = at - 0x20
        if base >= 0:
            _, header, v_off, v_size, p_off, p_size = struct.unpack_from('>6I', image, base)
            if header == 0x20 and v_off == 0x20 and v_size and base + p_off + p_size <= len(image):
                part = ne.RawPart(image[base + p_off:base + p_off + p_size])
                found, problems = ne.heap_shaders(image, at, part)
                if problems:
                    raise SystemExit(f'default.xex HEAP at {at:#x}: {problems[:3]}')
                for name, blob in found:
                    out[name[:-4]] = blob
        at = image.find(b'HEAP', at + 4)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--media', required=True)
    ap.add_argument('--dlc', default=None)
    ap.add_argument('--image', default=os.path.join(ROOT, 'out', 'renut_image.bin'))
    ap.add_argument('--records', required=True)
    ap.add_argument('--dump', required=True)
    ap.add_argument('--keep', default=None)
    a = ap.parse_args()

    records, blobs = [], []
    for name in sorted(os.listdir(a.media)):
        if name.lower().endswith('.cpk'):
            r, b = archive_records(os.path.join(a.media, name), f'media/{name}')
            records += r
            blobs += b
    base_count = len(records)
    if a.dlc:
        with tempfile.TemporaryDirectory(dir=os.path.join(ROOT, 'out')) as tmp:
            r, b = archive_records(dlc_cpk(a.dlc, tmp), DLC_CPK)
            for rec in r:
                rec['package'] = os.path.basename(a.dlc)
                rec['optional'] = True
            records += r
            blobs += b

    image = open(a.image, 'rb').read()
    in_image = {}
    for o in rsd.find_shader_headers(image):
        virt, phys = struct.unpack_from('>II', image, o + 4)
        blob = image[o:o + virt + phys]
        in_image[container_name(blob)] = blob
    in_records = {container_name(b): b for b in blobs}

    if os.path.isdir(a.dump):
        shutil.rmtree(a.dump)
    os.makedirs(a.dump)
    for name, blob in {**in_image, **in_records}.items():
        with open(os.path.join(a.dump, name + '.bin'), 'wb') as w:
            w.write(blob)
    with open(a.records, 'w', encoding='utf-8') as w:
        json.dump(records, w)

    kept = []
    if a.keep:
        kept = sorted(n for n in image_heap_shaders(image) if n not in in_image and n not in in_records)
        with open(a.keep, 'w', encoding='utf-8') as w:
            json.dump({'nro_shaders': {'default.xex HEAP': kept}}, w, indent=1)

    print(f'records: {base_count} in the game, {len(records) - base_count} in the DLC; containers: '
          f'{len(in_records)} in records, {len(in_image)} in default.xex, {len(kept)} kept in the NRO; '
          f'{len(os.listdir(a.dump))} in {a.dump}')


if __name__ == '__main__':
    main()
