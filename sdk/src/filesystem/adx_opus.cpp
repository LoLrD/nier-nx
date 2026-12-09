#include <rex/filesystem/adx_opus.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <map>
#include <mutex>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <rex/filesystem.h>
#include <rex/filesystem/lz4_blocks.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/string.h>

#include "opus_decoder.h"

#if REX_PLATFORM_SWITCH
#include <switch.h>

#include "../core/threading_switch.h"
extern "C" void RexSwitchPerfSetThreadName(uint32_t handle, const char* name);
#endif

namespace rex::filesystem {

namespace {

constexpr char kMagic[8] = {'R', 'X', 'A', 'D', 'X', 'O', 'P', '1'};
constexpr size_t kSegmentSize = 32;
constexpr size_t kStreamSize = 64;
constexpr uint8_t kTagMagic[3] = {0x7A, 0xD5, 0xC3};
constexpr auto kGrace = std::chrono::seconds(10);
constexpr auto kIdle = std::chrono::seconds(3);
constexpr auto kIdleCrowded = std::chrono::milliseconds(300);
constexpr size_t kMaxCursors = 64;
constexpr uint32_t kSweepCalls = 512;
constexpr int kOpusRate = 48000;
constexpr int kPacketSamples = 960;
constexpr int kPreroll = 4;
constexpr int64_t kKeepBehind = 4096;
constexpr int64_t kTrim = 9600;
constexpr int64_t kOutTrim = 2048;
constexpr uint64_t kChunkBytes = 64 * 1024;
constexpr uint64_t kCacheBytes = 12ull << 20;
constexpr int64_t kAhead = 9600;
constexpr auto kAheadSleep = std::chrono::milliseconds(5);
#if REX_PLATFORM_SWITCH
constexpr int kAheadPriority = 0x2D;
#endif
constexpr uint32_t kPrefetchPackets = 50;
constexpr double kPi = 3.14159265358979323846;

using Clock = std::chrono::steady_clock;

uint32_t Le32(const uint8_t* p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
uint64_t Le64(const uint8_t* p) { return uint64_t(Le32(p)) | (uint64_t(Le32(p + 4)) << 32); }

bool ReadExactly(FileHandle& f, uint64_t offset, void* to, size_t length) {
  size_t got = 0;
  return f.Read(size_t(offset), to, length, &got) && got == length;
}

void LogBad(const std::filesystem::path& path, const char* why) {
  static std::atomic<uint32_t> logged{0};
  if (logged.fetch_add(1, std::memory_order_relaxed) < 8) REXFS_ERROR("[adxo] {}: {}", rex::path_to_utf8(path), why);
}

struct Header {
  uint32_t segments = 0, streams = 0;
  uint64_t size = 0, segments_offset = 0, stored_offset = 0, stored_length = 0, streams_offset = 0;
};

bool ParseHeader(const uint8_t* h, Header* out) {
  if (std::memcmp(h, kMagic, 8) != 0 || Le32(h + 8) != 1) return false;
  out->segments = Le32(h + 12);
  out->size = Le64(h + 16);
  out->segments_offset = Le64(h + 24);
  out->stored_offset = Le64(h + 32);
  out->stored_length = Le64(h + 40);
  out->streams = Le32(h + 48);
  out->streams_offset = Le64(h + 56);
  return out->segments >= 1 && out->segments <= (1u << 24) && out->streams >= 1 && out->streams <= (1u << 20);
}

struct Segment {
  uint64_t offset = 0, length = 0;
  uint32_t kind = 0, stream = 0;
  uint64_t source = 0;
};

struct Taps {
  int num = 1, den = 1, taps = 1, first = 0;
  std::vector<float> rows{1.0f};
};

double Bessel0(double x) {
  double sum = 1, term = 1;
  for (int k = 1; k < 30; ++k) {
    term *= (x / (2 * k)) * (x / (2 * k));
    sum += term;
  }
  return sum;
}

std::shared_ptr<const Taps> MakeTaps(int from, int to) {
  static std::mutex mutex;
  static std::map<std::pair<int, int>, std::shared_ptr<const Taps>> cache;
  std::lock_guard<std::mutex> lock(mutex);
  auto& slot = cache[{from, to}];
  if (slot) return slot;
  auto t = std::make_shared<Taps>();
  if (from == to) {
    slot = t;
    return t;
  }
  constexpr double kHalf = 16, kBeta = 8.0, kPass = 0.97;
  const int g = std::gcd(from, to);
  t->num = from / g;
  t->den = to / g;
  const double scale = std::min(1.0, double(to) / double(from));
  const double fc = kPass * scale;
  const int half = int(std::ceil(kHalf / scale));
  t->taps = 2 * half;
  t->first = half - 1;
  const double i0 = Bessel0(kBeta);
  t->rows.assign(size_t(t->den) * size_t(t->taps), 0.0f);
  for (int p = 0; p < t->den; ++p) {
    const double frac = double(p) / double(t->den);
    double sum = 0;
    for (int j = 0; j < t->taps; ++j) {
      const double d = double(j - t->first) - frac;
      const double x = d / double(half + 1);
      const double w = std::abs(x) >= 1 ? 0 : Bessel0(kBeta * std::sqrt(1 - x * x)) / i0;
      const double s = d == 0 ? 1 : std::sin(kPi * fc * d) / (kPi * fc * d);
      const double v = fc * s * w;
      t->rows[size_t(p) * size_t(t->taps) + size_t(j)] = float(v);
      sum += v;
    }
    for (int j = 0; j < t->taps; ++j) t->rows[size_t(p) * size_t(t->taps) + size_t(j)] /= float(sum);
  }
  slot = t;
  return t;
}

struct Cursor {
  opus::Decoder* decoder = nullptr;
  bool silent = false;
  bool busy = false;
  int next_packet = 0;
  int64_t win_start = INT64_MIN / 2;
  std::vector<float> win[2];
  std::vector<float> scratch;
  std::shared_ptr<const std::vector<uint8_t>> chunk;
  uint32_t chunk_first = 0, chunk_end = 0;
  int64_t want_end = 0;
  int64_t read_lo = 0;
  std::vector<float> out[2];
  int64_t out_start = 0, out_want = 0;
  uint64_t epoch = 0;
  Clock::time_point used;
  ~Cursor() { opus::Destroy(decoder); }
};

struct Cached {
  std::shared_ptr<const std::vector<uint8_t>> data;
  uint64_t used = 0;
};

struct StreamData {
  uint32_t id = 0;
  uint32_t channels = 0, rate = 0, blocks = 0, packets = 0, group = 0, first = 0;
  uint16_t pre_skip = 0;
  uint64_t table_offset = 0, data_offset = 0, data_length = 0;
  std::string name;
  std::shared_ptr<FileHandle> file;
  std::shared_ptr<std::mutex> file_mutex;

  std::mutex mutex;
  std::condition_variable idle;
  bool indexed = false, broken = false, listed = false;
  std::vector<uint32_t> offset;
  std::vector<uint32_t> chunk_start;
  std::map<uint32_t, Cached> cache;
  std::shared_ptr<const Taps> taps;
  std::map<uint64_t, std::unique_ptr<Cursor>> cursors;
};

struct Registry {
  std::mutex mutex;
  uint32_t next_id = 1;
  struct Entry {
    std::shared_ptr<StreamData> stream;
    int open = 0;
    Clock::time_point closed;
  };
  std::map<uint32_t, Entry> streams;
  uint64_t files = 0;

  void Prune() {
    const auto now = Clock::now();
    for (auto it = streams.begin(); it != streams.end();) {
      if (it->second.open == 0 && now - it->second.closed > kGrace)
        it = streams.erase(it);
      else
        ++it;
    }
  }
  uint32_t NewId() {
    for (;;) {
      const uint32_t id = next_id;
      next_id = (next_id + 1) & 0x1FFFFF;
      if (!next_id) next_id = 1;
      if (!streams.count(id)) return id;
    }
  }
};

Registry& GetRegistry() {
  static Registry r;
  return r;
}

struct ActiveList {
  std::mutex mutex;
  std::vector<std::weak_ptr<StreamData>> streams;
};

ActiveList& GetActive() {
  static ActiveList a;
  return a;
}

std::atomic<uint64_t> g_packets{0}, g_seeks{0}, g_blocks{0}, g_unknown{0}, g_evicted{0}, g_voices{0}, g_calls{0};
std::atomic<uint64_t> g_ahead_reads{0}, g_late_reads{0}, g_cache_bytes{0}, g_ahead_packets{0}, g_waits{0}, g_tick{0};
std::atomic<uint64_t> g_resampled_ready{0}, g_resampled_here{0};
std::atomic<bool> g_ahead_running{false};

struct CacheEntry {
  std::weak_ptr<StreamData> stream;
  uint32_t chunk;
  const std::vector<uint8_t>* data;
  size_t bytes;
};
std::mutex g_cache_mutex;
std::vector<CacheEntry> g_cache_list;

bool Index(StreamData& s) {
  if (s.indexed) return !s.broken;
  s.indexed = true;
  std::vector<uint8_t> table(size_t(s.packets) * 4);
  {
    std::lock_guard<std::mutex> lock(*s.file_mutex);
    if (!ReadExactly(*s.file, s.table_offset, table.data(), table.size())) {
      REXFS_ERROR("[adxo] {}: its packet table could not be read", s.name);
      s.broken = true;
      return false;
    }
  }
  s.offset.resize(size_t(s.packets) + 1);
  uint64_t at = 0;
  for (uint32_t k = 0; k < s.packets; ++k) {
    s.offset[k] = uint32_t(at);
    at += Le32(table.data() + size_t(k) * 4);
  }
  s.offset[s.packets] = uint32_t(at);
  if (at != s.data_length) {
    REXFS_ERROR("[adxo] {}: its packet table does not add up to its Opus", s.name);
    s.broken = true;
    return false;
  }
  for (uint32_t k = 0; k < s.packets;) {
    s.chunk_start.push_back(k);
    uint32_t e = k + 1;
    while (e < s.packets && uint64_t(s.offset[e + 1]) - s.offset[k] <= kChunkBytes) ++e;
    k = e;
  }
  s.taps = MakeTaps(kOpusRate, int(s.rate));
  return true;
}

Cursor& CursorOf(const std::shared_ptr<StreamData>& sp, uint64_t voice) {
  StreamData& s = *sp;
  auto& slot = s.cursors[voice];
  if (!slot) {
    slot = std::make_unique<Cursor>();
    slot->decoder = opus::Create(int(s.channels));
    slot->silent = !slot->decoder;
    if (g_voices.fetch_add(1, std::memory_order_relaxed) < 4)
      REXFS_INFO("[adxo] {}: {} ch {} Hz (channels {}-{} of {}), {} blocks a channel, {} Opus packets ({:.1f} KB){}",
                 s.name, s.channels, s.rate, s.first, s.first + s.channels - 1, s.group, s.blocks, s.packets,
                 double(s.data_length) / 1024.0, slot->silent ? ": no libopus, silence" : "");
    if (!s.listed) {
      s.listed = true;
      ActiveList& a = GetActive();
      std::lock_guard<std::mutex> lock(a.mutex);
      a.streams.push_back(sp);
    }
  }
  return *slot;
}

void Sweep() {
  ActiveList& a = GetActive();
  std::lock_guard<std::mutex> lock(a.mutex);
  const auto now = Clock::now();
  size_t live = 0;
  for (const auto& w : a.streams)
    if (auto sp = w.lock()) live += sp->cursors.size();
  const auto idle = live > kMaxCursors ? kIdleCrowded : kIdle;
  size_t kept = 0;
  for (auto& w : a.streams) {
    auto sp = w.lock();
    if (!sp) continue;
    std::unique_lock<std::mutex> sl(sp->mutex, std::try_to_lock);
    if (sl.owns_lock()) {
      for (auto it = sp->cursors.begin(); it != sp->cursors.end();) {
        if (!it->second->busy && now - it->second->used > idle) {
          it = sp->cursors.erase(it);
          g_evicted.fetch_add(1, std::memory_order_relaxed);
        } else {
          ++it;
        }
      }
      if (sp->cursors.empty()) {
        sp->listed = false;
        continue;
      }
    }
    a.streams[kept++] = w;
  }
  a.streams.resize(kept);
}

uint32_t ChunkOf(const StreamData& s, uint32_t k) {
  return uint32_t(std::upper_bound(s.chunk_start.begin(), s.chunk_start.end(), k) - s.chunk_start.begin()) - 1;
}

uint32_t ChunkEnd(const StreamData& s, uint32_t j) {
  return j + 1 < s.chunk_start.size() ? s.chunk_start[j + 1] : s.packets;
}

std::shared_ptr<const std::vector<uint8_t>> ReadChunk(StreamData& s, uint32_t j) {
  const uint32_t k = s.chunk_start[j], e = ChunkEnd(s, j);
  auto data = std::make_shared<std::vector<uint8_t>>(size_t(uint64_t(s.offset[e]) - s.offset[k]));
  std::lock_guard<std::mutex> lock(*s.file_mutex);
  if (!ReadExactly(*s.file, s.data_offset + s.offset[k], data->data(), data->size())) return nullptr;
  return data;
}

void Remember(const std::shared_ptr<StreamData>& sp, uint32_t j, const std::shared_ptr<const std::vector<uint8_t>>& d) {
  std::lock_guard<std::mutex> lock(g_cache_mutex);
  g_cache_list.push_back({sp, j, d.get(), d->size()});
  g_cache_bytes.fetch_add(d->size(), std::memory_order_relaxed);
}

std::shared_ptr<const std::vector<uint8_t>> Cache(const std::shared_ptr<StreamData>& sp, uint32_t j,
                                                  std::shared_ptr<const std::vector<uint8_t>> data) {
  auto [it, fresh] = sp->cache.try_emplace(j);
  if (fresh) {
    it->second.data = std::move(data);
    Remember(sp, j, it->second.data);
  }
  it->second.used = g_tick.fetch_add(1, std::memory_order_relaxed) + 1;
  return it->second.data;
}

bool Needed(const StreamData& s, uint32_t j) {
  for (const auto& [voice, cp] : s.cursors) {
    if (cp->next_packet >= int(s.packets)) continue;
    const uint32_t k = ChunkOf(s, uint32_t(cp->next_packet));
    if (j == k || j == k + 1) return true;
  }
  return false;
}

void TrimCache() {
  if (g_cache_bytes.load(std::memory_order_relaxed) <= kCacheBytes) return;
  static std::mutex trimming;
  std::unique_lock<std::mutex> one(trimming, std::try_to_lock);
  if (!one.owns_lock()) return;
  std::vector<CacheEntry> list;
  {
    std::lock_guard<std::mutex> lock(g_cache_mutex);
    list.swap(g_cache_list);
  }
  std::vector<bool> keep(list.size(), true);
  std::vector<std::pair<uint64_t, size_t>> candidates;
  for (size_t i = 0; i < list.size(); ++i) {
    bool live = false, needed = false;
    uint64_t used = 0;
    if (auto sp = list[i].stream.lock()) {
      std::lock_guard<std::mutex> lock(sp->mutex);
      auto it = sp->cache.find(list[i].chunk);
      if (it != sp->cache.end() && it->second.data.get() == list[i].data) {
        live = true;
        used = it->second.used;
        needed = Needed(*sp, list[i].chunk);
      }
    }
    if (!live) {
      keep[i] = false;
      g_cache_bytes.fetch_sub(list[i].bytes, std::memory_order_relaxed);
    } else if (!needed) {
      candidates.push_back({used, i});
    }
  }
  std::sort(candidates.begin(), candidates.end());
  for (const auto& [used, i] : candidates) {
    if (g_cache_bytes.load(std::memory_order_relaxed) <= kCacheBytes * 3 / 4) break;
    auto sp = list[i].stream.lock();
    if (!sp) continue;
    {
      std::lock_guard<std::mutex> lock(sp->mutex);
      auto it = sp->cache.find(list[i].chunk);
      if (it == sp->cache.end() || it->second.data.get() != list[i].data) continue;
      sp->cache.erase(it);
    }
    keep[i] = false;
    g_cache_bytes.fetch_sub(list[i].bytes, std::memory_order_relaxed);
  }
  std::lock_guard<std::mutex> lock(g_cache_mutex);
  for (size_t i = 0; i < list.size(); ++i)
    if (keep[i]) g_cache_list.push_back(std::move(list[i]));
}

const uint8_t* PacketBytes(const std::shared_ptr<StreamData>& sp, Cursor& c, uint32_t k, uint32_t* length) {
  StreamData& s = *sp;
  if (!c.chunk || k < c.chunk_first || k >= c.chunk_end) {
    const uint32_t j = ChunkOf(s, k);
    auto it = s.cache.find(j);
    if (it != s.cache.end()) {
      it->second.used = g_tick.fetch_add(1, std::memory_order_relaxed) + 1;
      c.chunk = it->second.data;
    } else {
      auto data = ReadChunk(s, j);
      if (!data) return nullptr;
      c.chunk = Cache(sp, j, std::move(data));
      g_late_reads.fetch_add(1, std::memory_order_relaxed);
    }
    c.chunk_first = s.chunk_start[j];
    c.chunk_end = ChunkEnd(s, j);
  }
  *length = s.offset[k + 1] - s.offset[k];
  return c.chunk->data() + (s.offset[k] - s.offset[c.chunk_first]);
}

void ReadAhead(const std::shared_ptr<StreamData>& sp, uint32_t first_block, uint32_t end_block) {
  StreamData& s = *sp;
  std::vector<uint32_t> want;
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!Index(s) || !s.packets) return;
    const Taps& t = *s.taps;
    const int64_t n0 = int64_t(first_block) * kAdxBlockSamples, n1 = int64_t(end_block) * kAdxBlockSamples;
    const int64_t lo = (n0 * t.num) / t.den - t.first, hi = ((n1 - 1) * t.num) / t.den - t.first + t.taps;
    const int64_t last = int64_t(s.packets) - 1;
    const uint32_t k0 = uint32_t(std::clamp<int64_t>((lo + s.pre_skip) / kPacketSamples - kPreroll, 0, last));
    const uint32_t k1 = uint32_t(std::clamp<int64_t>((hi + s.pre_skip) / kPacketSamples + 1, 0, last));
    const uint32_t j1 = std::min<uint32_t>(ChunkOf(s, k1) + 1, uint32_t(s.chunk_start.size()) - 1);
    const uint64_t tick = g_tick.fetch_add(1, std::memory_order_relaxed) + 1;
    for (uint32_t j = ChunkOf(s, k0); j <= j1; ++j) {
      auto it = s.cache.find(j);
      if (it != s.cache.end())
        it->second.used = tick;
      else if (want.size() < 2)
        want.push_back(j);
    }
  }
  for (uint32_t j : want) {
    auto data = ReadChunk(s, j);
    if (!data) return;
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.cache.count(j)) continue;
    Cache(sp, j, std::move(data));
    g_ahead_reads.fetch_add(1, std::memory_order_relaxed);
  }
  if (!g_ahead_running.load(std::memory_order_relaxed)) TrimCache();
}

void Append(const StreamData& s, Cursor& c, std::vector<float>& pcm, int n) {
  ++c.next_packet;
  g_packets.fetch_add(1, std::memory_order_relaxed);
  if (n != kPacketSamples) {
    static std::atomic<int> said{0};
    if (said.fetch_add(1, std::memory_order_relaxed) < 4)
      REXFS_WARN("[adxo] {}: packet {} decoded to {} samples (expected {})", s.name, c.next_packet - 1, n,
                 kPacketSamples);
    n = kPacketSamples;
    std::fill(pcm.begin(), pcm.end(), 0.0f);
  }
  for (uint32_t ch = 0; ch < s.channels; ++ch)
    for (int i = 0; i < n; ++i) c.win[ch].push_back(pcm[size_t(i) * s.channels + ch]);
}

void DecodeNext(const std::shared_ptr<StreamData>& sp, Cursor& c) {
  StreamData& s = *sp;
  c.scratch.resize(size_t(5760) * s.channels);
  uint32_t length = 0;
  const uint8_t* packet = PacketBytes(sp, c, uint32_t(c.next_packet), &length);
  const int n = packet ? opus::Decode(c.decoder, packet, int(length), c.scratch.data(), 5760) : -1;
  Append(s, c, c.scratch, n);
}

void Resample(const Taps& t, const float* w, int64_t ws, int64_t we, int64_t n0, int64_t n1, float* out) {
  const int64_t step_k = t.num / t.den, step_p = t.num % t.den;
  int64_t k0 = (n0 * t.num) / t.den;
  int64_t phase = n0 * t.num - k0 * t.den;
  for (int64_t n = n0; n < n1; ++n) {
    const float* row = t.rows.data() + size_t(phase) * size_t(t.taps);
    const int64_t k = k0 - t.first;
    float a[4] = {0, 0, 0, 0};
    if (k >= ws && k + t.taps <= we) {
      const float* src = w + (k - ws);
      int j = 0;
      for (; j + 4 <= t.taps; j += 4) {
        a[0] += src[j] * row[j];
        a[1] += src[j + 1] * row[j + 1];
        a[2] += src[j + 2] * row[j + 2];
        a[3] += src[j + 3] * row[j + 3];
      }
      for (; j < t.taps; ++j) a[j & 3] += src[j] * row[j];
    } else {
      for (int j = 0; j < t.taps; ++j)
        if (k + j >= ws && k + j < we) a[j & 3] += w[k + j - ws] * row[j];
    }
    out[n - n0] = (a[0] + a[1]) + (a[2] + a[3]);
    k0 += step_k;
    phase += step_p;
    if (phase >= t.den) {
      phase -= t.den;
      ++k0;
    }
  }
}

bool Covered(const StreamData& s, const Cursor& c, int64_t lo, int64_t hi) {
  const int64_t total = int64_t(s.packets) * kPacketSamples - s.pre_skip;
  lo = std::max<int64_t>(lo, 0);
  hi = std::min(hi, total);
  return lo >= hi || (lo >= c.win_start && hi <= c.win_start + int64_t(c.win[0].size()));
}

void Ensure(const std::shared_ptr<StreamData>& sp, Cursor& c, int64_t lo, int64_t hi) {
  StreamData& s = *sp;
  const int64_t win_end = c.win_start + int64_t(c.win[0].size());
  const int64_t total = int64_t(s.packets) * kPacketSamples - s.pre_skip;
  if (lo < 0) lo = 0;
  if (hi > total) hi = total;
  if (lo >= hi) return;
  if (lo < c.win_start || lo > win_end + kOpusRate) {
    const int64_t k = std::max<int64_t>(0, (lo + s.pre_skip) / kPacketSamples - kPreroll);
    opus::Reset(c.decoder);
    c.next_packet = int(k);
    c.win_start = k * kPacketSamples - s.pre_skip;
    for (uint32_t ch = 0; ch < s.channels; ++ch) c.win[ch].clear();
    g_seeks.fetch_add(1, std::memory_order_relaxed);
  }
  while (c.win_start + int64_t(c.win[0].size()) < hi && c.next_packet < int(s.packets)) DecodeNext(sp, c);
  const int64_t drop = (lo - kKeepBehind) - c.win_start;
  if (drop > kTrim) {
    for (uint32_t ch = 0; ch < s.channels; ++ch) c.win[ch].erase(c.win[ch].begin(), c.win[ch].begin() + drop);
    c.win_start += drop;
  }
}

bool HasChunk(const StreamData& s, const Cursor& c, uint32_t k) {
  return (c.chunk && k >= c.chunk_first && k < c.chunk_end) || s.cache.count(ChunkOf(s, k));
}

bool AheadStep(const std::shared_ptr<StreamData>& sp, uint64_t voice, std::vector<float>& pcm) {
  StreamData& s = *sp;
  uint32_t k = 0, need = UINT32_MAX;
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    auto it = s.cursors.find(voice);
    if (it == s.cursors.end()) return false;
    Cursor& c = *it->second;
    if (c.busy || c.silent || c.want_end <= 0 || c.next_packet >= int(s.packets)) return false;
    if (c.win_start + int64_t(c.win[0].size()) >= c.want_end + kAhead) return false;
    k = uint32_t(c.next_packet);
    const uint32_t soon = ChunkOf(s, std::min<uint32_t>(k + kPrefetchPackets, s.packets - 1));
    if (!HasChunk(s, c, k))
      need = ChunkOf(s, k);
    else if (soon != ChunkOf(s, k) && !s.cache.count(soon))
      need = soon;
  }
  if (need != UINT32_MAX) {
    if (auto data = ReadChunk(s, need)) {
      std::lock_guard<std::mutex> lock(s.mutex);
      if (!s.cache.count(need)) {
        Cache(sp, need, std::move(data));
        g_ahead_reads.fetch_add(1, std::memory_order_relaxed);
      }
    }
  }
  opus::Decoder* decoder = nullptr;
  std::shared_ptr<const std::vector<uint8_t>> hold;
  const uint8_t* packet = nullptr;
  uint32_t length = 0;
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    auto it = s.cursors.find(voice);
    if (it == s.cursors.end()) return false;
    Cursor& c = *it->second;
    if (c.busy || c.next_packet != int(k) || !HasChunk(s, c, k)) return false;
    packet = PacketBytes(sp, c, k, &length);
    if (!packet) return false;
    hold = c.chunk;
    decoder = c.decoder;
    c.busy = true;
  }
  pcm.resize(size_t(5760) * s.channels);
  const int n = opus::Decode(decoder, packet, int(length), pcm.data(), 5760);
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    Cursor& c = *s.cursors.find(voice)->second;
    c.busy = false;
    Append(s, c, pcm, n);
    g_ahead_packets.fetch_add(1, std::memory_order_relaxed);
  }
  s.idle.notify_all();
  return true;
}

bool AheadOut(const std::shared_ptr<StreamData>& sp, uint64_t voice, std::vector<float>& slice,
              std::vector<float>& made) {
  StreamData& s = *sp;
  const Taps* tp = nullptr;
  int64_t next = 0, end = 0, k_lo = 0, span = 0;
  uint64_t epoch = 0;
  uint32_t chans = 0;
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    auto it = s.cursors.find(voice);
    if (it == s.cursors.end()) return false;
    Cursor& c = *it->second;
    if (c.silent || !s.taps || s.taps->taps == 1 || c.out_want <= 0) return false;
    const Taps& t = *s.taps;
    const int64_t drop = (c.read_lo - kKeepBehind) - c.win_start;
    if (drop > kTrim && !c.busy) {
      for (uint32_t ch = 0; ch < s.channels; ++ch) c.win[ch].erase(c.win[ch].begin(), c.win[ch].begin() + drop);
      c.win_start += drop;
    }
    next = c.out_start + int64_t(c.out[0].size());
    const int64_t ws = c.win_start, we = ws + int64_t(c.win[0].size());
    const int64_t kmax = we + t.first - t.taps;
    if (kmax < 0 || (next * t.num) / t.den - t.first < ws) return false;
    end = std::min<int64_t>(c.out_want + int64_t(s.rate) / 5, ((kmax + 1) * t.den - 1) / t.num + 1);
    if (end <= next) return false;
    k_lo = (next * t.num) / t.den - t.first;
    span = ((end - 1) * t.num) / t.den - t.first + t.taps - k_lo;
    chans = s.channels;
    slice.resize(size_t(span) * chans);
    for (uint32_t ch = 0; ch < chans; ++ch)
      std::copy(c.win[ch].begin() + (k_lo - ws), c.win[ch].begin() + (k_lo - ws + span),
                slice.begin() + size_t(ch) * size_t(span));
    epoch = c.epoch;
    tp = &t;
  }
  const size_t count = size_t(end - next);
  made.resize(count * chans);
  for (uint32_t ch = 0; ch < chans; ++ch)
    Resample(*tp, slice.data() + size_t(ch) * size_t(span), k_lo, k_lo + span, next, end,
             made.data() + size_t(ch) * count);
  std::lock_guard<std::mutex> lock(s.mutex);
  auto it = s.cursors.find(voice);
  if (it == s.cursors.end()) return false;
  Cursor& c = *it->second;
  if (c.epoch != epoch || c.out_start + int64_t(c.out[0].size()) != next) return false;
  for (uint32_t ch = 0; ch < chans; ++ch)
    c.out[ch].insert(c.out[ch].end(), made.begin() + ch * count, made.begin() + (ch + 1) * count);
  return true;
}

void DecodeAheadRound(std::vector<float>& pcm) {
  std::vector<std::shared_ptr<StreamData>> streams;
  {
    ActiveList& a = GetActive();
    std::lock_guard<std::mutex> lock(a.mutex);
    for (const auto& w : a.streams)
      if (auto sp = w.lock()) streams.push_back(std::move(sp));
  }
  std::vector<uint64_t> voices;
  thread_local std::vector<float> slice, made;
  for (bool more = true; more;) {
    more = false;
    for (const auto& sp : streams) {
      voices.clear();
      {
        std::lock_guard<std::mutex> lock(sp->mutex);
        for (const auto& [voice, cp] : sp->cursors) voices.push_back(voice);
      }
      for (uint64_t voice : voices) {
        if (AheadStep(sp, voice, pcm)) more = true;
        if (AheadOut(sp, voice, slice, made)) more = true;
      }
    }
  }
}

void DecodeAheadLoop() {
#if REX_PLATFORM_SWITCH
  const bool floats = RexSwitchSetCurrentThreadCoresWithSystem(-1, RexSwitchProcessCoreMask());
  RexSwitchPerfSetThreadName(RexSwitchCurrentThreadHandle(), "adxo decode");
  REXFS_INFO("[adxo] decode-ahead thread: priority 0x{:X}, every core of the process (mask 0x{:X}){}", kAheadPriority,
             RexSwitchProcessCoreMask(), floats ? "" : " (NOT accepted)");
#endif
  g_ahead_running.store(true, std::memory_order_relaxed);
  std::vector<float> pcm;
  for (;;) {
    DecodeAheadRound(pcm);
    TrimCache();
    std::this_thread::sleep_for(kAheadSleep);
  }
}

void StartDecodeAhead() {
  static std::once_flag once;
  std::call_once(once, [] {
#if REX_PLATFORM_SWITCH
    static Thread thread;
    const bool ok =
        R_SUCCEEDED(threadCreate(&thread, [](void*) { DecodeAheadLoop(); }, nullptr, nullptr, 256 * 1024,
                                 kAheadPriority, -2)) &&
        R_SUCCEEDED(threadStart(&thread));
#else
    std::thread(DecodeAheadLoop).detach();
    const bool ok = true;
#endif
    if (!ok) REXFS_ERROR("[adxo] the decode-ahead thread did not start: Opus is decoded in the game's calls");
  });
}

class AdxOpusHandle final : public FileHandle {
 public:
  AdxOpusHandle(std::unique_ptr<FileHandle> packed, const Header& header, std::vector<Segment> segments,
                std::vector<std::shared_ptr<StreamData>> streams)
      : FileHandle(packed->path()),
        packed_(std::move(packed)),
        header_(header),
        segments_(std::move(segments)),
        streams_(std::move(streams)) {}
  ~AdxOpusHandle() override {
    Registry& r = GetRegistry();
    std::lock_guard<std::mutex> lock(r.mutex);
    const auto now = Clock::now();
    for (const auto& s : streams_) {
      auto it = r.streams.find(s->id);
      if (it != r.streams.end() && --it->second.open == 0) it->second.closed = now;
    }
  }

  bool Read(size_t file_offset, void* buffer, size_t buffer_length, size_t* out_bytes_read) override {
    *out_bytes_read = 0;
    if (file_offset >= header_.size) return true;
    const size_t want = size_t(std::min<uint64_t>(buffer_length, header_.size - file_offset));
    auto* out = static_cast<uint8_t*>(buffer);
    size_t si = size_t(std::upper_bound(segments_.begin(), segments_.end(), uint64_t(file_offset),
                                        [](uint64_t v, const Segment& s) { return v < s.offset; }) -
                       segments_.begin());
    if (si == 0) return false;
    --si;
    size_t done = 0;
    while (done < want && si < segments_.size()) {
      const Segment& seg = segments_[si];
      const uint64_t inside = file_offset + done - seg.offset;
      const size_t take = size_t(std::min<uint64_t>(want - done, seg.length - inside));
      if (seg.kind == 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!ReadExactly(*packed_, header_.stored_offset + seg.source + inside, out + done, take)) {
          LogBad(path_, "a read of its stored bytes failed");
          return false;
        }
      } else if (seg.kind == 1) {
        std::memset(out + done, 0, take);
      } else {
        const StreamData& lead = *streams_[seg.stream];
        const uint32_t group = lead.group, width = lead.channels;
        uint64_t byte = seg.source + inside;
        size_t w = 0;
        const uint64_t first_frame = byte / kAdxBlockBytes / group;
        const uint64_t end_frame = (byte + take + kAdxBlockBytes - 1) / kAdxBlockBytes / group + 1;
        for (uint32_t j = 0; j * width < group; ++j)
          ReadAhead(streams_[seg.stream + j], uint32_t(first_frame),
                    uint32_t(std::min<uint64_t>(end_frame, lead.blocks)));
        uint8_t tag[kAdxBlockBytes];
        uint64_t tag_block = UINT64_MAX;
        while (w < take) {
          const uint64_t blk = byte / kAdxBlockBytes;
          const uint32_t in_block = uint32_t(byte % kAdxBlockBytes);
          if (blk != tag_block) {
            const uint32_t ch = uint32_t(blk % group);
            MakeAdxOpusTag(streams_[seg.stream + ch / width]->id, uint32_t(blk / group), ch % width, tag);
            tag_block = blk;
          }
          const size_t n = std::min<size_t>(take - w, kAdxBlockBytes - in_block);
          std::memcpy(out + done + w, tag + in_block, n);
          w += n;
          byte += n;
        }
      }
      done += take;
      ++si;
    }
    *out_bytes_read = done;
    return true;
  }

  bool Write(size_t, const void*, size_t, size_t* out_bytes_written) override {
    *out_bytes_written = 0;
    return false;
  }
  bool SetLength(size_t) override { return false; }
  void Flush() override {}

 private:
  std::unique_ptr<FileHandle> packed_;
  const Header header_;
  const std::vector<Segment> segments_;
  const std::vector<std::shared_ptr<StreamData>> streams_;
  std::mutex mutex_;
};

bool GroupFits(const std::vector<std::shared_ptr<StreamData>>& streams, uint32_t lead) {
  const StreamData& l = *streams[lead];
  if (l.first != 0) return false;
  const uint32_t parts = (l.group + l.channels - 1) / l.channels;
  if (uint64_t(lead) + parts > streams.size()) return false;
  for (uint32_t j = 0; j < parts; ++j) {
    const StreamData& p = *streams[lead + j];
    if (p.group != l.group || p.first != j * l.channels || p.blocks != l.blocks ||
        p.channels != std::min(l.channels, l.group - j * l.channels))
      return false;
  }
  return true;
}

bool IsPacked(const std::filesystem::path& path) { return HasLz4BlocksSuffix(rex::path_to_utf8(path.filename())); }

std::unique_ptr<FileHandle> Unpacked(std::unique_ptr<FileHandle> f) {
  if (!f || !IsPacked(f->path())) return f;
  return OpenLz4Blocks(std::move(f));
}

bool UnpackedSize(const std::filesystem::path& path, uint64_t* out_size) {
  if (IsPacked(path)) return ReadLz4BlocksSize(path, out_size);
  FileInfo info;
  if (!GetInfo(path, &info)) return false;
  *out_size = info.total_size;
  return true;
}

}  // namespace

bool HasAdxOpusSuffix(std::string_view name) {
  if (name.size() <= kAdxOpusSuffix.size()) return false;
  const std::string_view tail = name.substr(name.size() - kAdxOpusSuffix.size());
  for (size_t i = 0; i < tail.size(); ++i) {
    char c = tail[i];
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    if (c != kAdxOpusSuffix[i]) return false;
  }
  return true;
}

bool AdxOpusSizeFromHeader(const uint8_t* h, size_t length, uint64_t* out_size) {
  Header header;
  if (length < kAdxOpusHeaderBytes || !ParseHeader(h, &header)) return false;
  *out_size = header.size;
  return true;
}

bool ReadAdxOpusSize(const std::filesystem::path& path, uint64_t* out_size) {
  auto f = Unpacked(FileHandle::OpenExisting(path, FileAccess::kFileReadData));
  if (!f) return false;
  uint8_t h[kAdxOpusHeaderBytes];
  return ReadExactly(*f, 0, h, sizeof(h)) && AdxOpusSizeFromHeader(h, sizeof(h), out_size);
}

std::unique_ptr<FileHandle> OpenAdxOpus(std::unique_ptr<FileHandle> packed) {
  if (!packed) return nullptr;
  const std::filesystem::path path = packed->path();
  uint64_t size = 0;
  if (!UnpackedSize(path, &size)) {
    LogBad(path, "cannot be read");
    return nullptr;
  }
  return OpenAdxOpusFrom(Unpacked(std::move(packed)),
                         Unpacked(FileHandle::OpenExisting(path, FileAccess::kFileReadData)), size);
}

std::unique_ptr<FileHandle> OpenAdxOpusFrom(std::unique_ptr<FileHandle> packed, std::unique_ptr<FileHandle> opus_file,
                                            uint64_t file_size) {
  if (!packed || !opus_file) return nullptr;
  const std::filesystem::path path = packed->path();
  uint8_t h[kAdxOpusHeaderBytes];
  Header header;
  if (file_size < sizeof(h) || !ReadExactly(*packed, 0, h, sizeof(h)) || !ParseHeader(h, &header)) {
    LogBad(path, "not an .adxo file (header)");
    return nullptr;
  }
  auto within = [&](uint64_t offset, uint64_t length) { return offset <= file_size && length <= file_size - offset; };
  if (!within(header.segments_offset, uint64_t(header.segments) * kSegmentSize) ||
      !within(header.stored_offset, header.stored_length) ||
      !within(header.streams_offset, uint64_t(header.streams) * kStreamSize)) {
    LogBad(path, "its tables are not inside it");
    return nullptr;
  }
  std::vector<uint8_t> raw(size_t(header.streams) * kStreamSize);
  if (!ReadExactly(*packed, header.streams_offset, raw.data(), raw.size())) {
    LogBad(path, "its streams could not be read");
    return nullptr;
  }
  std::filesystem::path base = path.filename();
  base.replace_extension();
  const std::string name = rex::path_to_utf8(base);
  auto shared_file = std::shared_ptr<FileHandle>(std::move(opus_file));
  auto file_mutex = std::make_shared<std::mutex>();
  std::vector<std::shared_ptr<StreamData>> streams(header.streams);
  for (uint32_t i = 0; i < header.streams; ++i) {
    const uint8_t* p = raw.data() + size_t(i) * kStreamSize;
    auto s = std::make_shared<StreamData>();
    s->channels = Le32(p);
    s->rate = Le32(p + 4);
    s->blocks = Le32(p + 8);
    s->packets = Le32(p + 12);
    s->pre_skip = uint16_t(p[16] | (p[17] << 8));
    s->table_offset = Le64(p + 24);
    s->data_offset = Le64(p + 32);
    s->data_length = Le64(p + 40);
    s->group = p[52] ? p[52] : s->channels;
    s->first = p[53];
    s->file = shared_file;
    s->file_mutex = file_mutex;
    s->name = header.streams > 1 ? fmt::format("{} #{}", name, i) : name;
    if (s->channels < 1 || s->channels > 2 || s->rate < 4000 || s->rate > 96000 || !s->packets || s->group > 16 ||
        s->first + s->channels > s->group || !within(s->table_offset, uint64_t(s->packets) * 4) ||
        !within(s->data_offset, s->data_length) || s->data_length >= (1ull << 32)) {
      LogBad(path, "a stream's fields are not valid");
      return nullptr;
    }
    streams[i] = std::move(s);
  }
  raw.assign(size_t(header.segments) * kSegmentSize, 0);
  if (!ReadExactly(*packed, header.segments_offset, raw.data(), raw.size())) {
    LogBad(path, "its segments could not be read");
    return nullptr;
  }
  std::vector<Segment> segments(header.segments);
  uint64_t expect = 0;
  for (uint32_t i = 0; i < header.segments; ++i) {
    const uint8_t* p = raw.data() + size_t(i) * kSegmentSize;
    Segment& s = segments[i];
    s.offset = Le64(p);
    s.length = Le64(p + 8);
    s.kind = Le32(p + 16);
    s.stream = Le32(p + 20);
    s.source = Le64(p + 24);
    bool ok = s.offset == expect && s.length > 0;
    if (s.kind == 0)
      ok = ok && s.source <= header.stored_length && s.length <= header.stored_length - s.source;
    else if (s.kind == 3)
      ok = ok && s.stream < header.streams && GroupFits(streams, s.stream) &&
           s.source + s.length <= uint64_t(streams[s.stream]->blocks) * streams[s.stream]->group * kAdxBlockBytes;
    else
      ok = ok && s.kind == 1;
    if (!ok) {
      LogBad(path, "its segments do not cover the file in order");
      return nullptr;
    }
    expect += s.length;
  }
  if (expect != header.size) {
    LogBad(path, "its segments do not end at its size");
    return nullptr;
  }
  {
    Registry& r = GetRegistry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.Prune();
    for (auto& s : streams) {
      s->id = r.NewId();
      auto& e = r.streams[s->id];
      e.stream = s;
      e.open = 1;
    }
    ++r.files;
  }
  static std::atomic<int> said{0};
  if (said.fetch_add(1, std::memory_order_relaxed) < 8)
    REXFS_INFO("[adxo] {}: {} Opus streams for its ADX (ids {} on)", name, header.streams, streams.front()->id);
  return std::make_unique<AdxOpusHandle>(std::move(packed), header, std::move(segments), std::move(streams));
}

bool AdxOpusBlocks(uint32_t id, uint64_t voice, uint32_t first_block, uint32_t blocks, uint32_t channel,
                   float* out) {
  StartDecodeAhead();
  std::shared_ptr<StreamData> sp;
  {
    Registry& r = GetRegistry();
    std::lock_guard<std::mutex> lock(r.mutex);
    auto it = r.streams.find(id);
    if (it != r.streams.end()) sp = it->second.stream;
  }
  if (!sp) {
    g_unknown.fetch_add(blocks, std::memory_order_relaxed);
    return false;
  }
  StreamData& s = *sp;
  {
    std::unique_lock<std::mutex> lock(s.mutex);
    if (channel >= s.channels || !Index(s)) return false;
    Cursor& c = CursorOf(sp, voice);
    c.used = Clock::now();
    g_blocks.fetch_add(blocks, std::memory_order_relaxed);
    const size_t count = size_t(blocks) * kAdxBlockSamples;
    if (c.silent) {
      std::fill(out, out + count, 0.0f);
    } else {
      const Taps& t = *s.taps;
      const int64_t n0 = int64_t(first_block) * kAdxBlockSamples;
      const int64_t n1 = n0 + int64_t(count);
      const int64_t lo = (n0 * t.num) / t.den - t.first;
      const int64_t hi = ((n1 - 1) * t.num) / t.den - t.first + t.taps;
      c.read_lo = lo;
      const std::vector<float>& o = c.out[channel];
      if (t.taps > 1) c.out_want = n1;
      if (t.taps > 1 && n0 >= c.out_start && n1 <= c.out_start + int64_t(o.size())) {
        std::copy(o.begin() + (n0 - c.out_start), o.begin() + (n1 - c.out_start), out);
        c.want_end = hi;
        g_resampled_ready.fetch_add(1, std::memory_order_relaxed);
        const int64_t drop = n0 - c.out_start;
        if (drop > kOutTrim) {
          for (uint32_t ch = 0; ch < s.channels; ++ch) c.out[ch].erase(c.out[ch].begin(), c.out[ch].begin() + drop);
          c.out_start += drop;
        }
      } else {
        if (c.busy && !Covered(s, c, lo, hi)) {
          g_waits.fetch_add(1, std::memory_order_relaxed);
          s.idle.wait(lock, [&c] { return !c.busy; });
        }
        Ensure(sp, c, lo, hi);
        c.want_end = hi;
        const std::vector<float>& w = c.win[channel];
        const int64_t ws = c.win_start, we = ws + int64_t(w.size());
        if (t.taps == 1) {
          for (int64_t n = n0; n < n1; ++n) out[n - n0] = n >= ws && n < we ? w[size_t(n - ws)] : 0.0f;
        } else {
          Resample(t, w.data(), ws, we, n0, n1, out);
          g_resampled_here.fetch_add(1, std::memory_order_relaxed);
          for (uint32_t ch = 0; ch < s.channels; ++ch) c.out[ch].clear();
          c.out_start = n1;
          ++c.epoch;
        }
      }
    }
  }
  if (g_calls.fetch_add(1, std::memory_order_relaxed) % kSweepCalls == kSweepCalls - 1) Sweep();
  return true;
}

AdxOpusCounts GetAdxOpusCounts() {
  AdxOpusCounts c;
  {
    Registry& r = GetRegistry();
    std::lock_guard<std::mutex> lock(r.mutex);
    c.streams = r.files;
  }
  c.packets = g_packets.load(std::memory_order_relaxed);
  c.seeks = g_seeks.load(std::memory_order_relaxed);
  c.blocks = g_blocks.load(std::memory_order_relaxed);
  c.unknown = g_unknown.load(std::memory_order_relaxed);
  c.evicted = g_evicted.load(std::memory_order_relaxed);
  c.voices = g_voices.load(std::memory_order_relaxed);
  c.ahead_reads = g_ahead_reads.load(std::memory_order_relaxed);
  c.late_reads = g_late_reads.load(std::memory_order_relaxed);
  c.cache_bytes = g_cache_bytes.load(std::memory_order_relaxed);
  c.ahead_packets = g_ahead_packets.load(std::memory_order_relaxed);
  c.waits = g_waits.load(std::memory_order_relaxed);
  c.resampled_ready = g_resampled_ready.load(std::memory_order_relaxed);
  c.resampled_here = g_resampled_here.load(std::memory_order_relaxed);
  return c;
}

bool ParseAdxOpusTag(const uint8_t* p, uint32_t* id, uint32_t* block, uint32_t* channel) {
  if (p[0] != kTagMagic[0] || p[1] != kTagMagic[1] || p[2] != kTagMagic[2]) return false;
  uint32_t sum = 0;
  for (int i = 3; i < 10; ++i) {
    if (!(p[i] & 0x80)) return false;
    sum += p[i];
  }
  if (p[10] != (0x80 | (sum & 0x7F))) return false;
  for (int i = 11; i < int(kAdxBlockBytes); ++i)
    if (p[i]) return false;
  *id = (uint32_t(p[3] & 0x7F) << 14) | (uint32_t(p[4] & 0x7F) << 7) | (p[5] & 0x7F);
  *block = (uint32_t(p[6] & 0x7F) << 14) | (uint32_t(p[7] & 0x7F) << 7) | (p[8] & 0x7F);
  *channel = p[9] & 0x7F;
  return true;
}

void MakeAdxOpusTag(uint32_t id, uint32_t block, uint32_t channel, uint8_t* out) {
  out[0] = kTagMagic[0];
  out[1] = kTagMagic[1];
  out[2] = kTagMagic[2];
  out[3] = uint8_t(0x80 | ((id >> 14) & 0x7F));
  out[4] = uint8_t(0x80 | ((id >> 7) & 0x7F));
  out[5] = uint8_t(0x80 | (id & 0x7F));
  out[6] = uint8_t(0x80 | ((block >> 14) & 0x7F));
  out[7] = uint8_t(0x80 | ((block >> 7) & 0x7F));
  out[8] = uint8_t(0x80 | (block & 0x7F));
  out[9] = uint8_t(0x80 | channel);
  uint32_t sum = 0;
  for (int i = 3; i < 10; ++i) sum += out[i];
  out[10] = uint8_t(0x80 | (sum & 0x7F));
  std::memset(out + 11, 0, kAdxBlockBytes - 11);
}

}  // namespace rex::filesystem
