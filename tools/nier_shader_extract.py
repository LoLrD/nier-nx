#!/usr/bin/env python3
import argparse
import mmap
import os
import re
import struct
import sys
from multiprocessing import Pool

import xxhash

UTF_SIZES = {0: 1, 1: 1, 2: 2, 3: 2, 4: 4, 5: 4, 6: 8, 7: 8, 8: 4, 9: 8, 0xA: 4, 0xB: 8, 0xC: 16}
CRILAYLA_PREFIX = 0x100
CRILAYLA_LEVELS = (2, 3, 5, 8)
PAIRS = {'.MDV': '.MDP', '.EFV': '.EFP'}
SHADER_TYPES = {b'PXSH': ('ps', 0x28), b'VXSH': ('vs', 0x368)}
CONTAINER_FLAGS = (0x102A1100, 0x102A1000, 0x102A0E00)


def utf_rows(data):
    if data[:4] != b'@UTF':
        plain = bytearray(data)
        key = 0x5F
        for i in range(len(plain)):
            plain[i] ^= key
            key = (key * 0x15) & 0xFF
        data = bytes(plain)

    def big(at, size):
        return int.from_bytes(data[at:at + size], 'big')

    rows_offset, strings, columns, width, count = big(10, 2), big(12, 4), big(24, 2), big(26, 2), big(28, 4)

    def string(offset):
        start = 8 + strings + offset
        return data[start:data.index(b'\0', start)].decode('utf-8')

    schema = []
    at = 32
    for _ in range(columns):
        flags, name = data[at], string(big(at + 1, 4))
        at += 5
        default = None
        if flags & 0x20:
            default = (flags & 0xF, at)
            at += UTF_SIZES[flags & 0xF]
        schema.append((name, flags, default))

    def value(kind, where):
        return string(big(where, 4)) if kind == 0xA else big(where, UTF_SIZES[kind])

    rows = []
    for row in range(count):
        at = 8 + rows_offset + row * width
        values = {}
        for name, flags, default in schema:
            if flags & 0x40:
                values[name] = value(flags & 0xF, at)
                at += UTF_SIZES[flags & 0xF]
            elif default:
                values[name] = value(*default)
        rows.append(values)
    return rows


def cpk_chunk(data, offset):
    size = struct.unpack_from('<I', data, offset + 8)[0]
    return bytes(data[offset + 16:offset + 16 + size])


def cpk_files(data):
    header = utf_rows(cpk_chunk(data, 0))[0]
    toc = utf_rows(cpk_chunk(data, header['TocOffset']))
    base = min(header['TocOffset'], header.get('ContentOffset', header['TocOffset']))
    listing = {}
    for row in toc:
        directory = row.get('DirName') or ''
        path = f"{directory}/{row['FileName']}" if directory and directory != '<NULL>' else row['FileName']
        listing[path] = (base + row['FileOffset'], row['FileSize'])
    return listing


def crilayla(block):
    uncompressed, compressed = struct.unpack_from('<II', block, 8)
    prefix_start = 0x10 + compressed
    out = bytearray(CRILAYLA_PREFIX + uncompressed)
    out[:CRILAYLA_PREFIX] = block[prefix_start:prefix_start + CRILAYLA_PREFIX]
    position = prefix_start - 1
    pool = 0
    left = 0

    def bits(count):
        nonlocal position, pool, left
        value = 0
        while count:
            if not left:
                pool = block[position]
                position -= 1
                left = 8
            take = min(left, count)
            value = (value << take) | ((pool >> (left - take)) & ((1 << take) - 1))
            left -= take
            count -= take
        return value

    end = CRILAYLA_PREFIX + uncompressed - 1
    written = 0
    while written < uncompressed:
        if bits(1):
            source = end - written + bits(13) + 3
            length = 3
            for width in CRILAYLA_LEVELS:
                level = bits(width)
                length += level
                if level != (1 << width) - 1:
                    break
            else:
                while True:
                    level = bits(8)
                    length += level
                    if level != 255:
                        break
            for _ in range(length):
                out[end - written] = out[source]
                source -= 1
                written += 1
        else:
            out[end - written] = bits(8)
            written += 1
    return bytes(out)


def lzo1x(src, out_size):
    out = bytearray()
    ip = 0
    state = 0
    if src[0] > 17:
        t = src[0] - 17
        ip = 1
        out += src[ip:ip + t]
        ip += t
        state = t if t < 4 else 4
    while True:
        t = src[ip]
        ip += 1
        if t < 16:
            if state == 0:
                if t == 0:
                    while src[ip] == 0:
                        t += 255
                        ip += 1
                    t += 15 + src[ip]
                    ip += 1
                t += 3
                out += src[ip:ip + t]
                ip += t
                state = 4
                continue
            if state != 4:
                nxt = t & 3
                m = len(out) - 1 - (t >> 2) - (src[ip] << 2)
                ip += 1
                out += out[m:m + 2]
                out += src[ip:ip + nxt]
                ip += nxt
                state = nxt
                continue
            nxt = t & 3
            m = len(out) - 1 - 0x800 - (t >> 2) - (src[ip] << 2)
            ip += 1
            length = 3
        elif t >= 64:
            nxt = t & 3
            m = len(out) - 1 - ((t >> 2) & 7) - (src[ip] << 3)
            ip += 1
            length = (t >> 5) + 1
        elif t >= 32:
            length = (t & 31) + 2
            if length == 2:
                while src[ip] == 0:
                    length += 255
                    ip += 1
                length += 31 + src[ip]
                ip += 1
            v = src[ip] | (src[ip + 1] << 8)
            ip += 2
            m = len(out) - 1 - (v >> 2)
            nxt = v & 3
        else:
            m = len(out) - ((t & 8) << 11)
            length = (t & 7) + 2
            if length == 2:
                while src[ip] == 0:
                    length += 255
                    ip += 1
                length += 7 + src[ip]
                ip += 1
            v = src[ip] | (src[ip + 1] << 8)
            ip += 2
            m -= v >> 2
            nxt = v & 3
            if m == len(out):
                break
            m -= 0x4000
        if m < 0:
            raise ValueError('lzo1x: a match before the start')
        if m + length <= len(out):
            out += out[m:m + length]
        else:
            for k in range(length):
                out.append(out[m + k])
        out += src[ip:ip + nxt]
        ip += nxt
        state = nxt
    if len(out) != out_size or ip != len(src):
        raise ValueError(f'lzo1x: {len(out)} of {out_size} bytes, {ip} of {len(src)} read')
    return bytes(out)


class LzoFile:
    def __init__(self, data):
        self.data = data
        self.size = struct.unpack_from('>I', data, 16)[0]
        align, count = struct.unpack_from('>II', data, 8)
        self.blocks = []
        for i in range(count):
            pos = 0x20 if i == 0 else i * align
            at, usize, csize = struct.unpack_from('>III', data, pos)
            self.blocks.append((at, usize, pos + 12, csize))
        self.cache = {}

    def block(self, i):
        if i not in self.cache:
            _, usize, pos, csize = self.blocks[i]
            raw = self.data[pos:pos + csize]
            self.cache[i] = raw if usize == csize else lzo1x(raw, usize)
        return self.cache[i]

    def read(self, offset, size):
        out = bytearray()
        for i, (at, usize, _, _) in enumerate(self.blocks):
            if at + usize <= offset or at >= offset + size:
                continue
            lo = max(offset, at) - at
            hi = min(offset + size, at + usize) - at
            out += self.block(i)[lo:hi]
        if len(out) != size:
            raise ValueError(f'lzo: {offset:#x}+{size:#x} past the end ({self.size:#x})')
        return bytes(out)


class RawPart:
    def __init__(self, data):
        self.data = data
        self.size = len(data)

    def read(self, offset, size):
        if offset + size > len(self.data):
            raise ValueError(f'raw: {offset:#x}+{size:#x} past the end ({len(self.data):#x})')
        return self.data[offset:offset + size]


def kpky_leaves(data, at=0, size=None, out=None):
    out = [] if out is None else out
    size = len(data) - at if size is None else size
    if data[at:at + 4] != b'KPKy':
        out.append((at, size))
        return out
    count = struct.unpack_from('>I', data, at + 4)[0]
    offsets = struct.unpack_from(f'>{count}I', data, at + 12)
    sizes = struct.unpack_from(f'>{count}I', data, at + 12 + 4 * count)
    for offset, length in zip(offsets, sizes):
        if length:
            kpky_leaves(data, at + offset, length, out)
    return out


def physical_parts(data):
    if data[:4] == b'lzo\0':
        return [LzoFile(data)]
    if data[:4] == b'KPKy':
        return [RawPart(data[at:at + size]) for at, size in kpky_leaves(data)]
    return [RawPart(data)]


def heap_shaders(data, heap, physical):
    table, strings, objects = struct.unpack_from('>III', data, heap + 8)
    count = struct.unpack_from('>I', data, heap + 28)[0]
    found, problems = [], []
    for i in range(count):
        entry = heap + table + i * 32
        kind = data[entry:entry + 4]
        if kind not in SHADER_TYPES:
            continue
        stage, container_at = SHADER_TYPES[kind]
        _, _, obj, obj_size, phys, phys_size, _ = struct.unpack_from('>7I', data, entry + 4)
        header_at = heap + objects + obj + container_at
        flags, virtual_size, physical_size = struct.unpack_from('>III', data, header_at)
        if (flags & 0xFFFFFF00) not in CONTAINER_FLAGS or bool(flags & 1) != (stage == 'vs'):
            problems.append(f'{stage} {i}: flags {flags:08X}')
            continue
        if virtual_size > obj_size - container_at or physical_size != phys_size:
            problems.append(f'{stage} {i}: sizes {virtual_size:#x}/{obj_size:#x} {physical_size:#x}/{phys_size:#x}')
            continue
        try:
            microcode = physical.read(phys, physical_size)
        except ValueError as error:
            problems.append(f'{stage} {i}: {error}')
            continue
        blob = data[header_at:header_at + virtual_size] + microcode
        found.append(('%s_%s.bin' % (stage, xxhash.xxh3_64_hexdigest(blob)), blob))
    return found, problems


def unpack(raw):
    return crilayla(raw) if raw[:8] == b'CRILAYLA' else raw


def scan_pair(job):
    archive, name, v_at, v_size, p_at, p_size = job
    with open(archive, 'rb') as handle, mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ) as data:
        virtual = unpack(bytes(data[v_at:v_at + v_size]))
        physical = unpack(bytes(data[p_at:p_at + p_size]))
    heaps = [at for at, _ in kpky_leaves(virtual) if virtual[at:at + 4] == b'HEAP']
    parts = physical_parts(physical)
    if len(heaps) != len(parts):
        return name, [], [f'{len(heaps)} heaps, {len(parts)} physical parts']
    found, problems = [], []
    for heap, part in zip(heaps, parts):
        f, p = heap_shaders(virtual, heap, part)
        found += f
        problems += p
    return name, found, problems


def jobs_for(archive, data, label):
    listing = cpk_files(data)
    jobs = []
    for path, (at, size) in sorted(listing.items()):
        stem, ext = os.path.splitext(path)
        if ext.upper() in PAIRS:
            partner = next((p for p in (stem + PAIRS[ext.upper()], stem + PAIRS[ext.upper()].lower()) if p in listing), None)
            if partner:
                jobs.append((archive, f'{label}/{path}', at, size, *listing[partner]))
            else:
                jobs.append((archive, f'{label}/{path}', at, size, at, 0))
    return jobs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--media', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--match', default='')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    jobs = []
    for name in sorted(os.listdir(a.media)):
        if name.lower().endswith('.cpk'):
            path = os.path.join(a.media, name)
            with open(path, 'rb') as handle, mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ) as data:
                jobs += jobs_for(path, data, name)
    jobs = [j for j in jobs if re.search(a.match, j[1])]
    written = seen = files = failed = 0
    names = set()
    problems = []
    with Pool() as pool:
        for name, found, trouble in pool.imap_unordered(scan_pair, jobs):
            files += 1
            failed += bool(trouble)
            problems += [f'{name}: {t}' for t in trouble]
            for shader, blob in found:
                seen += 1
                names.add(shader)
                path = os.path.join(a.out, shader)
                if not os.path.exists(path):
                    with open(path, 'wb') as handle:
                        handle.write(blob)
                    written += 1
    for line in problems[:40]:
        print(line, file=sys.stderr)
    vs = sum(1 for n in names if n.startswith('vs_'))
    print(f'nier_shader_extract: {files} files ({failed} with problems, {len(problems)} problems), {seen} shaders, '
          f'{len(names)} unique ({vs} vertex, {len(names) - vs} pixel), {written} new in {a.out}')


if __name__ == '__main__':
    sys.exit(main())
