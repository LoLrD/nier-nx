#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <vector>

#include <rex/cvar.h>
#include <rex/filesystem/adx_opus.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/system/xmemory.h>

REXCVAR_DEFINE_BOOL(nier_adx_opus, true, "NieR",
                    "The sound the installer made Opus (layer1.cpk.adxo, layer2.cpk.adxo) played from the Opus; false: "
                    "its tags are decoded as ADX (noise)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nier_adx_opus_log, false, "NieR",
                    "An [adxo] line every 10 s while Opus sound plays: blocks, packets, seeks, evictions and the time in "
                    "the decode calls")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(nier_adx_opus_diag, 0, "NieR",
                     "Log the first N calls of the ADX decoder: its arguments, the first input bytes and what it returned")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_8250B078);

namespace {

constexpr uint32_t kMaxChannels = 16;
constexpr float kHistoryBias = 1.9074068404734135e-06f;

uint8_t* Host(uint8_t* base, uint32_t a) { return rex::memory::GuestPtr(base, a); }

uint32_t Ld32(uint8_t* base, uint32_t a) {
  const uint8_t* p = Host(base, a);
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

uint16_t Ld16(uint8_t* base, uint32_t a) {
  const uint8_t* p = Host(base, a);
  return uint16_t((p[0] << 8) | p[1]);
}

void St32(uint8_t* base, uint32_t a, uint32_t v) {
  uint8_t* p = Host(base, a);
  p[0] = uint8_t(v >> 24);
  p[1] = uint8_t(v >> 16);
  p[2] = uint8_t(v >> 8);
  p[3] = uint8_t(v);
}

void StFloat(uint8_t* base, uint32_t a, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  St32(base, a, v);
}

std::atomic<uint64_t> g_calls{0}, g_frames{0};
std::atomic<int> g_diag{0};

void Diag(uint8_t* base, const PPCContext& in_ctx, uint32_t ret, bool ours) {
  static const int limit = REXCVAR_GET(nier_adx_opus_diag);
  if (g_diag.fetch_add(1, std::memory_order_relaxed) >= limit) return;
  const uint32_t in = in_ctx.r5.u32;
  const uint8_t* p = Host(base, in);
  REXLOG_INFO("[adxo] call: dec {:08X} max {} in {:08X} bytes {} channels {} max2 {} -> {} samples, consumed {}; {}; "
              "in {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X}",
              in_ctx.r3.u32, in_ctx.r4.u32, in, in_ctx.r6.u32, in_ctx.r8.u32, in_ctx.r10.u32, ret,
              in_ctx.r7.u32 ? Ld32(base, in_ctx.r7.u32) : 0, ours ? "from Opus" : "the game's", p[0], p[1], p[2], p[3],
              p[4], p[5], p[6], p[7], p[8], p[9], p[10]);
}
std::atomic<int64_t> g_ns{0}, g_max_ns{0};

void LogLine() {
  static std::atomic<int64_t> next{0};
  const int64_t now = std::chrono::steady_clock::now().time_since_epoch().count();
  int64_t due = next.load(std::memory_order_relaxed);
  if (now < due || !next.compare_exchange_strong(due, now + int64_t(10) * 1000000000)) return;
  const auto c = rex::filesystem::GetAdxOpusCounts();
  const uint64_t calls = g_calls.exchange(0);
  REXLOG_INFO("[adxo] 10 s: {} decode calls from Opus ({:.3f} ms each, the longest {:.3f} ms), {} frames; in all {} "
              "blocks, {} Opus packets ({} decoded ahead on the thread, {} in the game's calls), {} seeks, {} voices "
              "opened, {} let go, {} blocks of a stream no file has open; Opus read ahead {} times, late (in the decode "
              "call) {} times, {:.1f} MB held; the game's calls waited for the thread {} times; rate changes ready from the "
              "thread {}, made in the call {}",
              calls, calls ? double(g_ns.exchange(0)) / 1e6 / double(calls) : 0.0, double(g_max_ns.exchange(0)) / 1e6,
              g_frames.exchange(0), c.blocks, c.packets, c.ahead_packets, c.packets - c.ahead_packets, c.seeks,
              c.voices, c.evicted, c.unknown, c.ahead_reads, c.late_reads, double(c.cache_bytes) / 1048576.0, c.waits,
              c.resampled_ready, c.resampled_here);
}

}  // namespace

REX_HOOK_RAW(sub_8250B078) {
  static const bool on = REXCVAR_GET(nier_adx_opus);
  const uint32_t dec = ctx.r3.u32, max_samples = ctx.r4.u32, in = ctx.r5.u32, in_bytes = ctx.r6.u32;
  const uint32_t consumed = ctx.r7.u32, channels = ctx.r8.u32, outs = ctx.r9.u32, max_samples2 = ctx.r10.u32;
  const PPCContext in_ctx = ctx;
  uint32_t id, blk, ch;
  if (!on || !dec || !in || in_bytes < rex::filesystem::kAdxBlockBytes ||
      !rex::filesystem::ParseAdxOpusTag(Host(base, in), &id, &blk, &ch) || channels == 0 ||
      channels > kMaxChannels || Host(base, dec)[0] != channels) {
    __imp__sub_8250B078(ctx, base);
    Diag(base, in_ctx, ctx.r3.u32, false);
    return;
  }
  const auto t0 = std::chrono::steady_clock::now();
  uint32_t frames = in_bytes / (rex::filesystem::kAdxBlockBytes * channels);
  frames = std::min(frames, max_samples2 >> 5);
  frames = std::min(frames, (max_samples + 31) >> 5);
  uint32_t out[kMaxChannels];
  for (uint32_t c = 0; c < channels; ++c) out[c] = Ld32(base, outs + 4 * c);
  uint16_t key = Ld16(base, dec + 2);
  const uint16_t mult = Ld16(base, dec + 4), add = Ld16(base, dec + 6);
  uint32_t ids[kMaxChannels], first_blocks[kMaxChannels], chans[kMaxChannels];
  uint32_t done = 0;
  for (; done < frames; ++done) {
    bool ok = true;
    for (uint32_t c = 0; c < channels && ok; ++c) {
      const uint32_t at = in + (done * channels + c) * rex::filesystem::kAdxBlockBytes;
      ok = rex::filesystem::ParseAdxOpusTag(Host(base, at), &id, &blk, &ch);
      if (ok && done == 0) {
        ids[c] = id;
        first_blocks[c] = blk;
        chans[c] = ch;
      } else if (ok) {
        ok = id == ids[c] && ch == chans[c] && blk == first_blocks[c] + done;
      }
    }
    if (!ok) break;
  }
  thread_local std::vector<float> pcm;
  pcm.resize(size_t(done) * rex::filesystem::kAdxBlockSamples);
  float last[kMaxChannels][2] = {};
  for (uint32_t c = 0; c < channels && done; ++c) {
    if (!rex::filesystem::AdxOpusBlocks(ids[c], dec, first_blocks[c], done, chans[c], pcm.data())) {
      done = 0;
      break;
    }
    for (uint32_t n = 0; n < done * rex::filesystem::kAdxBlockSamples; ++n)
      StFloat(base, out[c] + 4 * n, pcm[n]);
    rex::memory::MarkStoreCardsAt(base, out[c], 4 * done * rex::filesystem::kAdxBlockSamples);
    last[c][0] = pcm[pcm.size() - 1] + kHistoryBias;
    last[c][1] = pcm[pcm.size() - 2] + kHistoryBias;
  }
  if (!done) {
    __imp__sub_8250B078(ctx, base);
    Diag(base, in_ctx, ctx.r3.u32, false);
    return;
  }
  for (uint32_t b = 0; b < done * channels; ++b)
    key = uint16_t((uint32_t(int16_t(mult)) * uint32_t(int16_t(key)) + uint32_t(int16_t(add))) & 0x7FFF);
  for (uint32_t c = 0; c < channels; ++c) {
    StFloat(base, dec + 0x28 + 8 * c + 4, last[c][0]);
    StFloat(base, dec + 0x28 + 8 * c + 8, last[c][1]);
  }
  rex::memory::MarkStoreCardsAt(base, dec + 0x28, 8 * channels + 8);
  Host(base, dec + 2)[0] = uint8_t(key >> 8);
  Host(base, dec + 2)[1] = uint8_t(key);
  rex::memory::MarkStoreCardsAt(base, dec + 2, 2);
  if (consumed) {
    St32(base, consumed, channels * done * rex::filesystem::kAdxBlockBytes);
    rex::memory::MarkStoreCardsAt(base, consumed, 4);
  }
  ctx.r3.u64 = uint64_t(done) * rex::filesystem::kAdxBlockSamples;
  Diag(base, in_ctx, ctx.r3.u32, true);
  g_calls.fetch_add(1, std::memory_order_relaxed);
  g_frames.fetch_add(done, std::memory_order_relaxed);
  const int64_t ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
  g_ns.fetch_add(ns, std::memory_order_relaxed);
  for (int64_t m = g_max_ns.load(std::memory_order_relaxed);
       ns > m && !g_max_ns.compare_exchange_weak(m, ns, std::memory_order_relaxed);) {
  }
  static std::atomic<bool> first_multi{true};
  if (channels > 2 && first_multi.exchange(false))
    REXLOG_INFO("[adxo] the first {}-channel decode call from Opus: stream id {}, {} frames", channels, id, done);
  static std::atomic<bool> first{true};
  if (first.exchange(false))
    REXLOG_INFO("[adxo] the first decode call from Opus: stream id {}, block {}, {} channel(s), {} frames", id, blk,
                channels, done);
  static const bool log = REXCVAR_GET(nier_adx_opus_log);
  if (log) LogLine();
}
