#!/usr/bin/env node
import fs from 'node:fs';
import { spawn } from 'node:child_process';
import * as L from './adx_opus_lib.mjs';

function args() {
  const a = process.argv.slice(2);
  const o = { minKb: L.MIN_BYTES / 1024, ffmpeg: 'ffmpeg', jobs: 8, every: 50, check: false, files: [] };
  for (let i = 0; i < a.length; ++i) {
    if (a[i] === '--min-kb') o.minKb = Number(a[++i]);
    else if (a[i] === '--ffmpeg') o.ffmpeg = a[++i];
    else if (a[i] === '--jobs') o.jobs = Number(a[++i]);
    else if (a[i] === '--every') o.every = Number(a[++i]);
    else if (a[i] === '--check') o.check = true;
    else o.files.push(a[i]);
  }
  if (o.files.length !== 2) {
    console.error('usage: node tools/adx_opus_pack.mjs [--check] IN OUT.adxo [--min-kb 64] [--jobs 8] [--ffmpeg ffmpeg]');
    process.exit(2);
  }
  return o;
}

function reader(path) {
  const fd = fs.openSync(path, 'r');
  const size = fs.fstatSync(fd).size;
  const read = async (offset, length) => {
    const b = new Uint8Array(length);
    let done = 0;
    while (done < length) {
      const n = fs.readSync(fd, b, done, length - done, offset + done);
      if (!n) throw new Error(`${path}: short read at ${offset + done}`);
      done += n;
    }
    return b;
  };
  return { fd, size, read };
}

function run(ffmpeg, argv, input) {
  return new Promise((resolve, reject) => {
    const p = spawn(ffmpeg, argv, { stdio: ['pipe', 'pipe', 'pipe'] });
    const out = [], err = [];
    p.stdout.on('data', (d) => out.push(d));
    p.stderr.on('data', (d) => err.push(d));
    p.on('error', reject);
    p.on('close', (code) => (code ? reject(new Error(`ffmpeg: ${Buffer.concat(err).toString().slice(-400)}`))
                                  : resolve(Buffer.concat(out))));
    p.stdin.on('error', () => {});
    p.stdin.end(Buffer.from(input.buffer, input.byteOffset, input.byteLength));
  });
}

function oggPackets(b) {
  const packets = [];
  let cur = [];
  let p = 0;
  while (p + 27 <= b.length) {
    if (b[p] !== 0x4f || b[p + 1] !== 0x67 || b[p + 2] !== 0x67 || b[p + 3] !== 0x53) throw new Error('bad Ogg page');
    const nseg = b[p + 26];
    let d = p + 27 + nseg;
    for (let i = 0; i < nseg; ++i) {
      const len = b[p + 27 + i];
      cur.push(b.subarray(d, d + len));
      d += len;
      if (len < 255) {
        const total = cur.reduce((s, x) => s + x.length, 0);
        const pk = new Uint8Array(total);
        let w = 0;
        for (const x of cur) { pk.set(x, w); w += x.length; }
        packets.push(pk);
        cur = [];
      }
    }
    p = d;
  }
  return packets;
}

async function encodeOpus(o, interleaved, channels, bitrate) {
  const ogg = await run(o.ffmpeg, ['-hide_banner', '-loglevel', 'error', '-f', 'f32le', '-ar', '48000', '-ac',
    String(channels), '-i', '-', '-c:a', 'libopus', '-b:a', String(bitrate), '-vbr', 'on', '-frame_duration', '20',
    '-application', 'audio', '-compression_level', '10', '-f', 'ogg', '-'], interleaved);
  const pk = oggPackets(new Uint8Array(ogg.buffer, ogg.byteOffset, ogg.length));
  const head = pk[0];
  if (String.fromCharCode(...head.subarray(0, 8)) !== 'OpusHead') throw new Error('no OpusHead');
  return { ogg, packets: pk.slice(2), preSkip: head[10] | (head[11] << 8), bitrate };
}

async function decodeOgg(o, ogg, channels) {
  const r = await run(o.ffmpeg, ['-hide_banner', '-loglevel', 'error', '-f', 'ogg', '-i', '-', '-f', 'f32le', '-ar', '48000',
    '-ac', String(channels), '-'], new Uint8Array(ogg.buffer, ogg.byteOffset, ogg.length));
  const s = new Float32Array(r.buffer.slice(r.byteOffset, r.byteOffset + (r.length & ~3)));
  const n = s.length / channels;
  const out = [];
  for (let c = 0; c < channels; ++c) {
    const ch = new Float32Array(n);
    for (let i = 0; i < n; ++i) ch[i] = s[i * channels + c] * 32768;
    out.push(ch);
  }
  return out;
}

function lowpass(x, rate, hz = 3000) {
  const half = 127, fc = hz / rate;
  const taps = new Float32Array(2 * half + 1);
  let sum = 0;
  for (let j = -half; j <= half; ++j) {
    const w = 0.42 + 0.5 * Math.cos((Math.PI * j) / (half + 1)) + 0.08 * Math.cos((2 * Math.PI * j) / (half + 1));
    const v = (j === 0 ? 2 * fc : Math.sin(2 * Math.PI * fc * j) / (Math.PI * j)) * w;
    taps[j + half] = v;
    sum += v;
  }
  const out = new Float32Array(x.length);
  for (let i = 0; i < x.length; ++i) {
    let acc = 0;
    for (let j = -half; j <= half; ++j) {
      const k = i + j;
      if (k >= 0 && k < x.length) acc += x[k] * taps[j + half];
    }
    out[i] = acc / sum;
  }
  return out;
}

function snrAt(ref, got, lag) {
  let sig = 0, err = 0;
  for (let i = 0; i < ref.length; ++i) {
    const j = i + lag;
    if (j < 0 || j >= got.length) continue;
    sig += ref[i] * ref[i];
    const e = ref[i] - got[j];
    err += e * e;
  }
  return err === 0 ? 99 : sig === 0 ? 0 : 10 * Math.log10(sig / err);
}

function quality(ref, got, rate) {
  const a = lowpass(ref, rate), b = lowpass(got, rate);
  let best = { lag: 0, low: -1e9 };
  for (let lag = -32; lag <= 32; ++lag) {
    const v = snrAt(a, b, lag);
    if (v > best.low) best = { lag, low: v };
  }
  return best;
}

async function pool(items, jobs, fn) {
  let next = 0;
  await Promise.all(Array.from({ length: jobs }, async () => {
    while (next < items.length) {
      const i = next++;
      await fn(items[i], i);
    }
  }));
}

async function pack(o) {
  const [src, dst] = o.files;
  const t0 = Date.now();
  const f = reader(src);
  const all = await L.scanAdx(f.read, f.size);
  const min = o.minKb * 1024;
  const chosen = all.filter((s) => s.dataEnd - s.dataStart >= min);
  let adxBytes = 0, opusBytes = 0, checked = 0, worst = 99, sum = 0, lagged = 0;
  await pool(chosen, o.jobs, async (s, i) => {
    const data = await f.read(s.dataStart, s.dataEnd - s.dataStart);
    const pcm = L.decodeAdx(data, s);
    s.parts = L.splitChannels(s);
    for (const part of s.parts) {
      const { interleaved } = L.streamPcm48(pcm, s, part);
      const bitrate = L.opusBitrate(part.channels, s.rate, s.channels);
      const enc = await encodeOpus(o, interleaved, part.channels, bitrate);
      if (i % o.every === 0) {
        const back = await decodeOgg(o, enc.ogg, part.channels);
        for (let c = 0; c < part.channels; ++c) {
          const ref = pcm[part.first + c];
          const got = L.resample(back[c], L.OPUS_RATE, s.rate);
          const q = quality(ref, got, s.rate);
          if (q.lag) ++lagged;
          worst = Math.min(worst, q.low);
          sum += q.low;
          ++checked;
        }
      }
      part.opus = { ...L.joinPackets(enc.packets), preSkip: enc.preSkip, bitrate };
      opusBytes += part.opus.data.length;
    }
    adxBytes += s.dataEnd - s.dataStart;
  });
  const layout = L.adxoLayout(f.size, chosen);
  const out = fs.openSync(dst + '.part', 'w');
  let written = 0;
  for await (const part of L.adxoBytes(f.read, layout)) {
    fs.writeSync(out, part);
    written += part.length;
  }
  fs.closeSync(out);
  if (written !== layout.size) throw new Error(`wrote ${written} of ${layout.size}`);
  fs.renameSync(dst + '.part', dst);
  console.log(`${src}: ${all.length} ADX streams, ${chosen.length} as Opus (${layout.records} Opus streams), ` +
              `${(f.size / 1e6).toFixed(1)} MB -> ${(layout.size / 1e6).toFixed(1)} MB (ADX blocks ` +
              `${(adxBytes / 1e6).toFixed(1)} MB -> Opus ${(opusBytes / 1e6).toFixed(1)} MB); ${checked} channels checked: ` +
              `SNR below 3 kHz mean ${(sum / Math.max(1, checked)).toFixed(1)} dB, worst ${worst.toFixed(1)} dB, ` +
              `${lagged} not at lag 0; ${((Date.now() - t0) / 1000).toFixed(0)} s`);
}

async function check(o) {
  const [src, dst] = o.files;
  const f = reader(src), a = reader(dst);
  const h = await a.read(0, L.HEADER_BYTES);
  const dv = new DataView(h.buffer);
  const u64 = (v, k) => v.getUint32(k, true) + v.getUint32(k + 4, true) * 2 ** 32;
  for (let i = 0; i < L.MAGIC.length; ++i) if (h[i] !== L.MAGIC.charCodeAt(i)) throw new Error('not an .adxo file');
  const nseg = dv.getUint32(12, true), size = u64(dv, 16), segOff = u64(dv, 24), storedOff = u64(dv, 32);
  const nstr = dv.getUint32(48, true), strOff = u64(dv, 56);
  if (size !== f.size) throw new Error('the size differs');
  const sb = await a.read(segOff, nseg * L.SEGMENT_BYTES);
  const sv = new DataView(sb.buffer);
  const rb = await a.read(strOff, nstr * L.STREAM_BYTES);
  const rv = new DataView(rb.buffer);
  const rec = (k) => ({ channels: rv.getUint32(k * 64, true), blocks: rv.getUint32(k * 64 + 8, true),
                        group: rb[k * 64 + 52] || rv.getUint32(k * 64, true), first: rb[k * 64 + 53] });
  let differ = 0, tags = 0, bad = 0, ends = 0, at = 0;
  for (let k = 0; k < nseg; ++k) {
    const off = u64(sv, k * 32), len = u64(sv, k * 32 + 8), kind = sv.getUint32(k * 32 + 16, true);
    const stream = sv.getUint32(k * 32 + 20, true), source = u64(sv, k * 32 + 24);
    if (off !== at) throw new Error(`segment ${k} at ${off}, expected ${at}`);
    at += len;
    if (kind === 0) {
      for (let p = 0; p < len; p += 8 << 20) {
        const n = Math.min(8 << 20, len - p);
        const x = await f.read(off + p, n), y = await a.read(storedOff + source + p, n);
        for (let i = 0; i < n; ++i) if (x[i] !== y[i]) ++differ;
      }
    } else if (kind === 3) {
      const lead = rec(stream);
      if (len !== lead.blocks * lead.group * L.BLOCK_BYTES) ++bad;
      for (let j = 0; j * lead.channels < lead.group; ++j) {
        const p = rec(stream + j);
        if (p.group !== lead.group || p.first !== j * lead.channels || p.blocks !== lead.blocks) ++bad;
      }
      const x = await f.read(off, len);
      for (let q = 0; q < len; q += L.BLOCK_BYTES) {
        ++tags;
        if (x[q] & 0x80) ++bad;
      }
      if (off + len + 1 <= f.size) {
        const e = await f.read(off + len, 1);
        if (e[0] & 0x80) ++ends;
      }
    }
  }
  console.log(`${dst}: ${nseg} segments cover ${at === size ? 'all' : 'NOT all'} of ${size} bytes; stored bytes that ` +
              `differ ${differ}; ${tags} ADX blocks as tags, ${bad} not as they should be; ${ends} streams end at an ` +
              `end marker`);
}

const o = args();
await (o.check ? check(o) : pack(o));
