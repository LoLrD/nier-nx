export const BLOCK_BYTES = 18;
export const BLOCK_SAMPLES = 32;
export const HEADER_BYTES = 96;
export const SEGMENT_BYTES = 32;
export const STREAM_BYTES = 64;
export const MAGIC = 'RXADXOP1';
export const OPUS_RATE = 48000;
export const MIN_BYTES = 64 * 1024;

const be16 = (b, o) => (b[o] << 8) | b[o + 1];
const be32 = (b, o) => ((b[o] << 24) | (b[o + 1] << 16) | (b[o + 2] << 8) | b[o + 3]) >>> 0;
const COPYRIGHT = [0x28, 0x63, 0x29, 0x43, 0x52, 0x49];

export function parseAdxHeader(h, at) {
  if (h.length < 0x14 || h[0] !== 0x80 || h[1] !== 0x00) return null;
  const copyright = be16(h, 2);
  const info = {
    at,
    dataStart: at + copyright + 4,
    encoding: h[4],
    blockBytes: h[5],
    bits: h[6],
    channels: h[7],
    rate: be32(h, 8),
    samples: be32(h, 12),
    cutoff: be16(h, 16),
    version: h[18],
    flags: h[19],
  };
  if (info.encoding !== 3 || info.blockBytes !== BLOCK_BYTES || info.bits !== 4 || info.channels < 1 ||
      info.channels > 8 || info.flags !== 0 || info.rate < 4000 || info.rate > 96000) {
    return null;
  }
  return info;
}

async function walkBlocks(read, size, info, piece = 4 << 20) {
  const frame = BLOCK_BYTES * info.channels;
  const step = Math.max(frame, Math.floor(piece / frame) * frame);
  let p = info.dataStart, blocks = 0;
  for (;;) {
    const n = Math.min(step, Math.floor((size - p) / frame) * frame);
    if (n <= 0) break;
    const b = await read(p, n);
    let q = 0;
    for (; q + frame <= n; q += frame) {
      let ended = false;
      for (let c = 0; c < info.channels; ++c) if (b[q + c * BLOCK_BYTES] & 0x80) ended = true;
      if (ended) break;
      ++blocks;
    }
    p += q;
    if (q < n) break;
  }
  info.blocks = blocks;
  info.dataEnd = info.dataStart + blocks * frame;
  return info;
}

export async function scanAdx(read, size, { chunk = 16 << 20, onProgress = null } = {}) {
  const found = [];
  const overlap = 0x1000;
  let last = 0;
  for (let at = 0; at < size; at += chunk) {
    const start = Math.max(0, at - overlap);
    const b = await read(start, Math.min(size, at + chunk) - start);
    for (let i = b.indexOf(0x28, Math.max(0, at - start - COPYRIGHT.length)); i >= 0 && i + COPYRIGHT.length <= b.length;
         i = b.indexOf(0x28, i + 1)) {
      if (b[i + 1] !== 0x63 || b[i + 2] !== 0x29 || b[i + 3] !== 0x43 || b[i + 4] !== 0x52 || b[i + 5] !== 0x49) continue;
      const end = start + i + COPYRIGHT.length;
      if (end <= last) continue;
      for (let back = 0x10; back < 0x800 && i - back >= 0; ++back) {
        const h = i - back;
        if (b[h] !== 0x80 || b[h + 1] !== 0x00 || h + be16(b, h + 2) + 4 !== i + COPYRIGHT.length) continue;
        const info = parseAdxHeader(b.subarray(h, h + 0x14), start + h);
        if (info) {
          await walkBlocks(read, size, info);
          if (info.blocks) {
            found.push(info);
            last = info.dataEnd;
          }
        }
        break;
      }
    }
    onProgress?.(Math.min(1, (at + chunk) / size));
  }
  return found;
}

export function coefficients(cutoff, rate) {
  const a = Math.SQRT2 - Math.cos((2 * Math.PI * cutoff) / rate);
  const b = Math.SQRT2 - 1;
  const c = (a - Math.sqrt((a + b) * (a - b))) / b;
  return [Math.round(c * 2 * 4096), Math.round(-(c * c) * 4096)];
}

const clamp16 = (v) => (v > 32767 ? 32767 : v < -32768 ? -32768 : v);

export function decodeAdx(b, info) {
  const [c1, c2] = coefficients(info.cutoff, info.rate);
  const out = [];
  for (let c = 0; c < info.channels; ++c) out.push(new Int16Array(info.blocks * BLOCK_SAMPLES));
  const frame = BLOCK_BYTES * info.channels;
  for (let c = 0; c < info.channels; ++c) {
    const o = out[c];
    let s1 = 0, s2 = 0, n = 0;
    for (let k = 0; k < info.blocks; ++k) {
      const p = k * frame + c * BLOCK_BYTES;
      const scale = (be16(b, p) & 0x1fff) + 1;
      for (let i = 2; i < BLOCK_BYTES; ++i) {
        const byte = b[p + i];
        const hi = (byte << 24) >> 28, lo = (byte << 28) >> 28;
        let s = clamp16(hi * scale + ((c1 * s1 + c2 * s2) >> 12));
        o[n++] = s; s2 = s1; s1 = s;
        s = clamp16(lo * scale + ((c1 * s1 + c2 * s2) >> 12));
        o[n++] = s; s2 = s1; s1 = s;
      }
    }
  }
  return out;
}

export function makeTag(id, block, channel) {
  const t = new Uint8Array(BLOCK_BYTES);
  t[0] = 0x7a; t[1] = 0xd5; t[2] = 0xc3;
  t[3] = 0x80 | ((id >> 14) & 0x7f); t[4] = 0x80 | ((id >> 7) & 0x7f); t[5] = 0x80 | (id & 0x7f);
  t[6] = 0x80 | ((block >> 14) & 0x7f); t[7] = 0x80 | ((block >> 7) & 0x7f); t[8] = 0x80 | (block & 0x7f);
  t[9] = 0x80 | channel;
  let sum = 0;
  for (let i = 3; i < 10; ++i) sum += t[i];
  t[10] = 0x80 | (sum & 0x7f);
  return t;
}

export function parseTag(p, o = 0) {
  if (p[o] !== 0x7a || p[o + 1] !== 0xd5 || p[o + 2] !== 0xc3) return null;
  let sum = 0;
  for (let i = 3; i < 10; ++i) {
    if (!(p[o + i] & 0x80)) return null;
    sum += p[o + i];
  }
  if (p[o + 10] !== (0x80 | (sum & 0x7f))) return null;
  for (let i = 11; i < BLOCK_BYTES; ++i) if (p[o + i]) return null;
  return {
    id: ((p[o + 3] & 0x7f) << 14) | ((p[o + 4] & 0x7f) << 7) | (p[o + 5] & 0x7f),
    block: ((p[o + 6] & 0x7f) << 14) | ((p[o + 7] & 0x7f) << 7) | (p[o + 8] & 0x7f),
    channel: p[o + 9] & 0x7f,
  };
}

const HALF = 16;
const BETA = 8.0;
const PASS = 0.97;

function bessel0(x) {
  let sum = 1, term = 1;
  for (let k = 1; k < 30; ++k) {
    term *= (x / (2 * k)) * (x / (2 * k));
    sum += term;
  }
  return sum;
}
const gcd = (a, b) => (b ? gcd(b, a % b) : a);

export function resamplerTaps(from, to) {
  const g = gcd(from, to), num = from / g, den = to / g;
  const scale = Math.min(1, to / from);
  const fc = PASS * scale;
  const half = Math.ceil(HALF / scale);
  const taps = 2 * half, first = half - 1;
  const i0 = bessel0(BETA);
  const rows = new Float32Array(den * taps);
  for (let p = 0; p < den; ++p) {
    const frac = p / den;
    let sum = 0;
    for (let j = 0; j < taps; ++j) {
      const d = j - first - frac;
      const x = d / (half + 1);
      const w = Math.abs(x) >= 1 ? 0 : bessel0(BETA * Math.sqrt(1 - x * x)) / i0;
      const s = d === 0 ? 1 : Math.sin(Math.PI * fc * d) / (Math.PI * fc * d);
      const v = fc * s * w;
      rows[p * taps + j] = v;
      sum += v;
    }
    for (let j = 0; j < taps; ++j) rows[p * taps + j] /= sum;
  }
  return { num, den, taps, first, rows };
}

export function resample(input, from, to) {
  const n = input.length;
  if (from === to) {
    const out = new Float32Array(n);
    for (let i = 0; i < n; ++i) out[i] = input[i];
    return out;
  }
  const f = resamplerTaps(from, to);
  const count = Math.ceil((n * to) / from);
  const out = new Float32Array(count);
  for (let i = 0; i < count; ++i) {
    const q = i * f.num;
    const k0 = Math.floor(q / f.den), p = q - k0 * f.den;
    const row = p * f.taps;
    let acc = 0;
    let k = k0 - f.first;
    for (let j = 0; j < f.taps; ++j, ++k) if (k >= 0 && k < n) acc += input[k] * f.rows[row + j];
    out[i] = acc;
  }
  return out;
}

export function opusBitrate(channels, rate, group) {
  if (channels === 2) return group > 2 ? 96000 : rate >= 44100 ? 128000 : 64000;
  return rate >= 32000 ? 48000 : 32000;
}

export function splitChannels(info) {
  const parts = [];
  for (let first = 0; first < info.channels; first += 2)
    parts.push({ first, channels: Math.min(2, info.channels - first) });
  return parts;
}

export function streamPcm48(pcm, info, part) {
  const chans = [];
  for (let c = 0; c < part.channels; ++c) {
    const x = new Float32Array(pcm[part.first + c].length);
    const src = pcm[part.first + c];
    for (let i = 0; i < x.length; ++i) x[i] = src[i] / 32768;
    chans.push(resample(x, info.rate, OPUS_RATE));
  }
  const frames = chans[0].length;
  const out = new Float32Array(frames * part.channels);
  for (let i = 0; i < frames; ++i) for (let c = 0; c < part.channels; ++c) out[i * part.channels + c] = chans[c][i];
  return { interleaved: out, frames };
}

export function joinPackets(packets) {
  const sizes = new Uint32Array(packets.length);
  let total = 0;
  packets.forEach((p, k) => { sizes[k] = p.length; total += p.length; });
  const data = new Uint8Array(total);
  let at = 0;
  for (const p of packets) { data.set(p, at); at += p.length; }
  return { data, sizes };
}

export function adxoLayout(size, streams) {
  const segs = [];
  const stored = [];
  let storedLen = 0, pos = 0, index = 0;
  const records = [];
  const addStored = (a, e) => {
    if (e <= a) return;
    segs.push({ offset: a, length: e - a, kind: 0, stream: 0, source: storedLen });
    stored.push([a, e]);
    storedLen += e - a;
  };
  for (const s of streams) {
    addStored(pos, s.dataStart);
    segs.push({ offset: s.dataStart, length: s.dataEnd - s.dataStart, kind: 3, stream: index, source: 0 });
    for (const part of s.parts) {
      records.push({ ...part, group: s.channels, rate: s.rate, blocks: s.blocks });
      ++index;
    }
    pos = s.dataEnd;
  }
  addStored(pos, size);
  const segOff = HEADER_BYTES;
  const streamOff = segOff + SEGMENT_BYTES * segs.length;
  const storedOff = streamOff + STREAM_BYTES * records.length;
  let at = storedOff + storedLen;
  for (const r of records) {
    r.tableOff = at;
    at += 4 * r.opus.sizes.length;
    r.dataOff = at;
    r.dataLen = r.opus.data.length;
    at += r.dataLen;
  }
  const head = new Uint8Array(storedOff);
  const dv = new DataView(head.buffer);
  const u64 = (o, v) => { dv.setUint32(o, v % 2 ** 32, true); dv.setUint32(o + 4, Math.floor(v / 2 ** 32), true); };
  for (let i = 0; i < MAGIC.length; ++i) head[i] = MAGIC.charCodeAt(i);
  dv.setUint32(8, 1, true);
  dv.setUint32(12, segs.length, true);
  u64(16, size);
  u64(24, segOff);
  u64(32, storedOff);
  u64(40, storedLen);
  dv.setUint32(48, records.length, true);
  u64(56, streamOff);
  segs.forEach((s, k) => {
    const o = segOff + SEGMENT_BYTES * k;
    u64(o, s.offset);
    u64(o + 8, s.length);
    dv.setUint32(o + 16, s.kind, true);
    dv.setUint32(o + 20, s.stream, true);
    u64(o + 24, s.source);
  });
  records.forEach((r, i) => {
    const o = streamOff + STREAM_BYTES * i;
    dv.setUint32(o, r.channels, true);
    dv.setUint32(o + 4, r.rate, true);
    dv.setUint32(o + 8, r.blocks, true);
    dv.setUint32(o + 12, r.opus.sizes.length, true);
    dv.setUint16(o + 16, r.opus.preSkip, true);
    u64(o + 24, r.tableOff);
    u64(o + 32, r.dataOff);
    u64(o + 40, r.dataLen);
    dv.setUint32(o + 48, r.opus.bitrate || 0, true);
    head[o + 52] = r.group === r.channels ? 0 : r.group;
    head[o + 53] = r.first;
  });
  function* tail() {
    for (const r of records) {
      const t = new Uint8Array(4 * r.opus.sizes.length);
      const tv = new DataView(t.buffer);
      r.opus.sizes.forEach((n, k) => tv.setUint32(4 * k, n, true));
      yield t;
      yield r.opus.data;
    }
  }
  const pieces = [{ at: 0, len: head.length, bytes: head }];
  let p = storedOff;
  for (const [a, e] of stored) { pieces.push({ at: p, len: e - a, src: a }); p += e - a; }
  for (const r of records) {
    const t = new Uint8Array(4 * r.opus.sizes.length);
    const tv = new DataView(t.buffer);
    r.opus.sizes.forEach((n, k) => tv.setUint32(4 * k, n, true));
    pieces.push({ at: r.tableOff, len: t.length, bytes: t });
    pieces.push({ at: r.dataOff, len: r.opus.data.length, bytes: r.opus.data });
  }
  return { head, stored, tail, pieces, size: at, segments: segs.length, records: records.length };
}

export function adxoFile(read, layout) {
  const pieces = layout.pieces;
  return {
    size: layout.size,
    async read(offset, length) {
      const out = new Uint8Array(length);
      let lo = 0, hi = pieces.length - 1;
      while (lo < hi) {
        const mid = (lo + hi + 1) >> 1;
        if (pieces[mid].at <= offset) lo = mid; else hi = mid - 1;
      }
      let done = 0;
      for (let k = lo; done < length && k < pieces.length; ++k) {
        const pc = pieces[k];
        const from = offset + done - pc.at;
        if (from >= pc.len) continue;
        const n = Math.min(length - done, pc.len - from);
        if (pc.bytes) out.set(pc.bytes.subarray(from, from + n), done);
        else out.set(await read(pc.src + from, n), done);
        done += n;
      }
      return out;
    },
  };
}

export async function* adxoBytes(read, layout, piece = 8 << 20) {
  yield layout.head;
  for (const [a, e] of layout.stored)
    for (let p = a; p < e; p += piece) yield await read(p, Math.min(piece, e - p));
  yield* layout.tail();
}
