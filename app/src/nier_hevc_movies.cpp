#include <rex/platform.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/filesystem/sfd_hevc.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/system/xmemory.h>

#include "nier_debug.h"

#if RENUT_NXVIDEO
#include "nxvideo.h"
#endif
#if RENUT_NXVIDEO && REX_PLATFORM_SWITCH
#include <switch.h>
#endif

REXCVAR_DEFINE_BOOL(nier_hevc_movies, true, "NieR",
                    "The movies the installer made H.265 (NAME.hevc) shown from H.265; false: their tags are not looked "
                    "for (such a movie then shows nothing)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nier_hevc_nvdec, true, "NieR",
                    "The H.265 movies on the Switch's video hardware (NVDEC); false: FFmpeg's software decoder")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nier_hevc_log, false, "NieR",
                    "One [hevc] line every 300 pictures shown from H.265: the time reading, decoding and copying")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nier_hevc_diag, false, "NieR",
                    "Log CRI MPV's fields at the first slices of each picture type and the first frames "
                    "mwPlyGetCurFrm gives the game")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(nier_hevc_decode_priority, 0x2C, "NieR",
                     "The thread's priority while it waits for an H.265 picture on NVDEC (0x1C-0x3B, lower runs first); "
                     "0 = the thread's own")
    .range(0, 0x3B)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82625E00);
REX_EXTERN(__imp__sub_82626950);
REX_EXTERN(__imp__sub_82626368);
REX_EXTERN(__imp__sub_82536460);

namespace {

constexpr uint32_t kChunk = 0x14AC;
constexpr uint32_t kMbNow = 0x1458;
constexpr uint32_t kMbLast = 0x1464;
constexpr uint32_t kPictureY = 0x13BC;
constexpr uint32_t kIndexUnknown = 0x1FFFFF;

uint8_t* Host(uint8_t* base, uint32_t a) { return rex::memory::GuestPtr(base, a); }

uint32_t Ld32(uint8_t* base, uint32_t a) {
  const uint8_t* p = Host(base, a);
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

void St32(uint8_t* base, uint32_t a, uint32_t v) {
  uint8_t* p = Host(base, a);
  p[0] = uint8_t(v >> 24);
  p[1] = uint8_t(v >> 16);
  p[2] = uint8_t(v >> 8);
  p[3] = uint8_t(v);
  rex::memory::MarkStoreCardsAt(base, a, 4);
}

std::atomic<uint64_t> g_tagged_slices{0}, g_shown{0}, g_missing{0}, g_cut_tags{0};
std::mutex g_mpv_mutex;
std::map<uint32_t, uint32_t> g_mpv_movie;

uint32_t PeekSlice(PPCContext& ctx, uint8_t* base, uint32_t mpv, uint32_t sj, uint8_t* out, uint32_t n) {
  if (!sj) return 0;
  const uint32_t vtable = Ld32(base, sj);
  PPCFunc* get = rex::runtime::ResolveIndirectFunction(Ld32(base, vtable + 24));
  PPCFunc* unget = rex::runtime::ResolveIndirectFunction(Ld32(base, vtable + 28));
  if (!get || !unget) return 0;
  const uint64_t r1 = ctx.r1.u64, r3 = ctx.r3.u64, r4 = ctx.r4.u64, r5 = ctx.r5.u64, r6 = ctx.r6.u64;
  ctx.r1.u64 = r1 - 128;
  ctx.r3.u64 = sj;
  ctx.r4.u64 = 1;
  ctx.r5.u64 = 0x7FFFFFFF;
  ctx.r6.u64 = mpv + kChunk;
  get(ctx, base);
  const uint32_t p = Ld32(base, mpv + kChunk), len = Ld32(base, mpv + kChunk + 4);
  const uint32_t have = p ? std::min(len, n) : 0;
  if (have) std::memcpy(out, Host(base, p), have);
  ctx.r1.u64 = r1 - 128;
  ctx.r3.u64 = sj;
  ctx.r4.u64 = 1;
  ctx.r5.u64 = mpv + kChunk;
  unget(ctx, base);
  ctx.r1.u64 = r1;
  ctx.r3.u64 = r3;
  ctx.r4.u64 = r4;
  ctx.r5.u64 = r5;
  ctx.r6.u64 = r6;
  return have;
}

void SliceDiag(uint8_t* base, const char* type, uint32_t mpv, uint32_t sj, const uint8_t* bytes, uint32_t have,
               std::atomic<int>& count) {
  if (count.fetch_add(1, std::memory_order_relaxed) >= 4) return;
  std::string fields;
  for (uint32_t off : {0x12DCu, 0x12E0u, 0x12E4u, 0x1390u, 0x1394u, 0x1398u, 0x13A0u, 0x13B4u, 0x13B8u, 0x13BCu,
                       0x13E0u, 0x1458u, 0x1464u, 0x14ACu, 0x14B0u, 0x14B4u})
    fields += fmt::format(" +{:X}={:08X}", off, Ld32(base, mpv + off));
  std::string hex;
  for (uint32_t i = 0; i < have; ++i) hex += fmt::format(" {:02X}", bytes[i]);
  REXLOG_INFO("[hevc] {} slice: mpv {:08X} sj {:08X}:{}; slice bytes ({}):{}", type, mpv, sj, fields, have, hex);
}

bool TaggedSlice(PPCContext& ctx, uint8_t* base, const char* type, std::atomic<int>& diag_count) {
  static const bool on = REXCVAR_GET(nier_hevc_movies);
  static const bool diag = REXCVAR_GET(nier_hevc_diag);
  if (!on && !diag) return false;
  const uint32_t mpv = ctx.r3.u32, sj = ctx.r4.u32;
  uint8_t head[1 + 4 + rex::filesystem::kSfdHevcTagBytes] = {};
  const uint32_t have = PeekSlice(ctx, base, mpv, sj, head, sizeof(head));
  if (diag) SliceDiag(base, type, mpv, sj, head, have, diag_count);
  if (!on || !have) return false;
  bool tagged = false;
  uint8_t tag[rex::filesystem::kSfdHevcTagBytes];
  for (uint32_t off = 1; off <= 4 && off + rex::filesystem::kSfdHevcTagBytes <= have && !tagged; ++off) {
    uint32_t id, index;
    if (rex::filesystem::ParseSfdHevcTag(head + off, &id, &index)) {
      tagged = true;
      std::memcpy(tag, head + off, sizeof(tag));
      std::lock_guard<std::mutex> lock(g_mpv_mutex);
      g_mpv_movie[mpv] = id;
    }
  }
  if (!tagged && have < sizeof(head)) {
    std::lock_guard<std::mutex> lock(g_mpv_mutex);
    auto it = g_mpv_movie.find(mpv);
    if (it != g_mpv_movie.end()) {
      tagged = true;
      rex::filesystem::MakeSfdHevcTag(it->second, kIndexUnknown, tag);
      g_cut_tags.fetch_add(1, std::memory_order_relaxed);
    }
  }
  if (!tagged) return false;
  const uint32_t y = Ld32(base, mpv + kPictureY);
  if (y) {
    std::memcpy(Host(base, y), tag, sizeof(tag));
    rex::memory::MarkStoreCardsAt(base, y, sizeof(tag));
  }
  St32(base, mpv + kMbNow, Ld32(base, mpv + kMbLast));
  g_tagged_slices.fetch_add(1, std::memory_order_relaxed);
  ctx.r3.u64 = 0;
  return true;
}

struct Planes {
  uint32_t y, cb, cr, y_pitch, c_pitch;
};

Planes SofdecPlanes(uint32_t buf, uint32_t w, uint32_t h) {
  const uint32_t w16 = (w + 15) & ~15u, h16 = (h + 15) & ~15u;
  Planes p;
  p.y_pitch = (w16 + 127) & ~127u;
  p.c_pitch = ((w16 / 2) + 127) & ~127u;
  p.y = buf;
  p.cb = buf + p.y_pitch * h16;
  p.cr = p.cb + p.c_pitch * (h16 / 2);
  return p;
}

#if RENUT_NXVIDEO
constexpr int64_t kAhead = 45;

struct Prefetch {
  std::shared_ptr<const rex::filesystem::SfdHevcMovie> movie;
  std::mutex m;
  int64_t want = 0;
  std::map<uint32_t, std::vector<uint8_t>> ready;
  uint64_t hits = 0, misses = 0;
};

std::mutex g_ahead_mutex;
std::condition_variable g_ahead_cv;
std::vector<std::weak_ptr<Prefetch>> g_ahead;

void AheadLoop() {
  std::vector<uint8_t> bytes;
  for (;;) {
    std::shared_ptr<Prefetch> job;
    uint32_t frame = 0;
    {
      std::unique_lock<std::mutex> lock(g_ahead_mutex);
      for (;;) {
        g_ahead.erase(std::remove_if(g_ahead.begin(), g_ahead.end(), [](const auto& w) { return w.expired(); }),
                      g_ahead.end());
        for (const auto& w : g_ahead) {
          auto p = w.lock();
          if (!p) continue;
          std::lock_guard<std::mutex> pl(p->m);
          const int64_t end = std::min<int64_t>(p->want + kAhead, int64_t(p->movie->frames.size()));
          for (int64_t f = std::max<int64_t>(p->want, 0); f < end; ++f) {
            if (!p->ready.count(uint32_t(f))) {
              job = std::move(p);
              frame = uint32_t(f);
              break;
            }
          }
          if (job) break;
        }
        if (job) break;
        g_ahead_cv.wait_for(lock, std::chrono::milliseconds(50));
      }
    }
    if (!job->movie->ReadFrame(frame, &bytes)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      continue;
    }
    std::lock_guard<std::mutex> pl(job->m);
    if (int64_t(frame) >= job->want && int64_t(frame) < job->want + kAhead) job->ready[frame].swap(bytes);
  }
}

bool StartAheadThread() {
#if REX_PLATFORM_SWITCH
  static Thread thread;
  const int prio = REXCVAR_GET(nier_hevc_decode_priority);
  return R_SUCCEEDED(threadCreate(&thread, [](void*) { AheadLoop(); }, nullptr, nullptr, 256 * 1024,
                                  prio > 0 ? prio : 0x2C, -2)) &&
         R_SUCCEEDED(threadStart(&thread));
#else
  std::thread(AheadLoop).detach();
  return true;
#endif
}

std::shared_ptr<Prefetch> StartAhead(std::shared_ptr<const rex::filesystem::SfdHevcMovie> movie) {
  static const bool running = [] {
    const bool ok = StartAheadThread();
    if (!ok) REXLOG_WARN("[hevc] the read-ahead thread did not start: the frames are read on the game's thread");
    return ok;
  }();
  if (!running) return nullptr;
  auto p = std::make_shared<Prefetch>();
  p->movie = std::move(movie);
  {
    std::lock_guard<std::mutex> lock(g_ahead_mutex);
    g_ahead.push_back(p);
  }
  g_ahead_cv.notify_one();
  return p;
}

bool TakeFrame(Prefetch& p, uint32_t f, std::vector<uint8_t>* out) {
  bool hit = false;
  {
    std::lock_guard<std::mutex> lock(p.m);
    p.want = int64_t(f) + 1;
    auto it = p.ready.find(f);
    if (it != p.ready.end()) {
      out->swap(it->second);
      hit = true;
    }
    for (auto i = p.ready.begin(); i != p.ready.end();) {
      if (int64_t(i->first) < p.want || int64_t(i->first) >= p.want + kAhead)
        i = p.ready.erase(i);
      else
        ++i;
    }
    ++(hit ? p.hits : p.misses);
  }
  g_ahead_cv.notify_one();
  return hit || p.movie->ReadFrame(f, out);
}

struct Decoder {
  std::shared_ptr<const rex::filesystem::SfdHevcMovie> movie;
  std::shared_ptr<Prefetch> ahead;
  NxvDecoder* d = nullptr;
  int64_t next = 0;
  std::vector<uint8_t> bytes;
  std::chrono::steady_clock::time_point used;
  double decode_ms = 0, copy_ms = 0, read_ms = 0, nxv_ms = 0;
  uint64_t frames = 0;
};

int DecodeRaised(Decoder& dc, NxvPicture* pic) {
#if REX_PLATFORM_SWITCH
  static const int boost = REXCVAR_GET(nier_hevc_decode_priority);
  s32 own = 0;
  const bool raised = boost > 0 && R_SUCCEEDED(svcGetThreadPriority(&own, CUR_THREAD_HANDLE)) && own > boost &&
                      R_SUCCEEDED(svcSetThreadPriority(CUR_THREAD_HANDLE, u32(boost)));
#endif
  const auto t0 = std::chrono::steady_clock::now();
  const int r = nxv_decode(dc.d, dc.bytes.data(), int(dc.bytes.size()), pic);
  dc.nxv_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
#if REX_PLATFORM_SWITCH
  if (raised) svcSetThreadPriority(CUR_THREAD_HANDLE, u32(own));
#endif
  return r;
}

void NxvLine(Decoder& dc) {
  NxvStats st;
  nxv_stats(dc.d, &st);
  if (!st.frames) return;
  const double n = double(st.frames);
  REXLOG_INFO("[hevc] {}: nxvideo a picture ({}): send {:.2f} ms, receive {:.2f} ms, transfer {:.2f} ms; NVDEC {} MHz "
              "(DFS's start {} MHz, put back {} times), VIC {} MHz; copied out by the VIC {}, by the CPU {}",
              dc.movie->name, st.frames, st.send_ms / n, st.receive_ms / n, st.transfer_ms / n, st.nvdec_hz / 1000000,
              st.nvdec_max_hz / 1000000, st.restores, st.vic_hz / 1000000, st.vic_frames, st.cpu_frames);
}

std::mutex g_mutex;
std::map<uint32_t, Decoder> g_decoders;

void CloseIdle() {
  const auto now = std::chrono::steady_clock::now();
  for (auto it = g_decoders.begin(); it != g_decoders.end();) {
    if (now - it->second.used > std::chrono::seconds(15)) {
      if (it->second.d) {
        nxv_close(it->second.d);
        REXLOG_INFO("[hevc] {}: the idle decoder closed", it->second.movie->name);
      }
      it = g_decoders.erase(it);
    } else {
      ++it;
    }
  }
}

void IdleCloserLoop() {
  for (;;) {
    std::this_thread::sleep_for(std::chrono::seconds(5));
    std::lock_guard<std::mutex> lock(g_mutex);
    CloseIdle();
  }
}

void StartIdleCloser() {
  static std::once_flag once;
  std::call_once(once, [] {
#if REX_PLATFORM_SWITCH
    static Thread thread;
    if (R_SUCCEEDED(threadCreate(&thread, [](void*) { IdleCloserLoop(); }, nullptr, nullptr, 256 * 1024, 0x2C, -2)))
      threadStart(&thread);
#else
    std::thread(IdleCloserLoop).detach();
#endif
  });
}

bool DecodeTo(Decoder& dc, uint32_t index, NxvPicture* pic) {
  const auto& frames = dc.movie->frames;
  if (index >= frames.size()) return false;
  if (!dc.d) {
    char why[256] = {};
    static const bool hw = REXCVAR_GET(nier_hevc_nvdec);
    dc.d = nxv_open(NXV_HEVC, nullptr, 0, int(dc.movie->width), int(dc.movie->height), hw ? 1 : 0, why, sizeof(why));
    REXLOG_INFO("[hevc] {}: {}", dc.movie->name, dc.d ? why : "the H.265 decoder did not open");
    if (!dc.d) return false;
    dc.next = 0;
  }
  if (int64_t(index) < dc.next || int64_t(index) > dc.next + 120) {
    int64_t k = index;
    while (k > 0 && !frames[size_t(k)].keyframe) --k;
    if (!(int64_t(index) >= dc.next && k <= dc.next)) {
      nxv_flush(dc.d);
      dc.next = k;
    }
  }
  bool got = false;
  while (dc.next <= int64_t(index)) {
    const uint32_t f = uint32_t(dc.next++);
    const auto t0 = std::chrono::steady_clock::now();
    if (!(dc.ahead ? TakeFrame(*dc.ahead, f, &dc.bytes) : dc.movie->ReadFrame(f, &dc.bytes))) return false;
    dc.read_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const int r = DecodeRaised(dc, pic);
    got = r == 1 && f == index;
    if (r < 0) {
      REXLOG_WARN("[hevc] {}: frame {} did not decode", dc.movie->name, f);
      return false;
    }
  }
  return got;
}

void WritePicture(uint8_t* base, const NxvPicture& pic, const Planes& pl, uint32_t w, uint32_t h) {
  const uint32_t fw = std::min<uint32_t>(w, uint32_t(pic.width)), fh = std::min<uint32_t>(h, uint32_t(pic.height));
  for (uint32_t y = 0; y < fh; ++y)
    std::memcpy(Host(base, pl.y + y * pl.y_pitch), pic.data[0] + size_t(y) * size_t(pic.linesize[0]), fw);
  const uint32_t cw = fw / 2, ch = fh / 2;
  for (uint32_t y = 0; y < ch; ++y) {
    uint8_t* u = Host(base, pl.cb + y * pl.c_pitch);
    uint8_t* v = Host(base, pl.cr + y * pl.c_pitch);
    if (pic.nv12) {
      const uint8_t* s = pic.data[1] + size_t(y) * size_t(pic.linesize[1]);
      for (uint32_t x = 0; x < cw; ++x) {
        u[x] = s[2 * x];
        v[x] = s[2 * x + 1];
      }
    } else {
      std::memcpy(u, pic.data[1] + size_t(y) * size_t(pic.linesize[1]), cw);
      std::memcpy(v, pic.data[2] + size_t(y) * size_t(pic.linesize[2]), cw);
    }
  }
  rex::memory::MarkStoreCardsAt(base, pl.y, pl.y_pitch * ((h + 15) & ~15u));
  rex::memory::MarkStoreCardsAt(base, pl.cb, pl.c_pitch * ((h + 15) & ~15u));
}

void ShowHevc(uint8_t* base, uint32_t id, uint32_t index, const Planes& pl, uint32_t w, uint32_t h) {
  std::lock_guard<std::mutex> lock(g_mutex);
  auto it = g_decoders.find(id);
  if (it == g_decoders.end()) {
    CloseIdle();
    StartIdleCloser();
    auto movie = rex::filesystem::FindSfdHevcMovie(id);
    if (!movie) {
      if (g_missing.fetch_add(1, std::memory_order_relaxed) < 4)
        REXLOG_WARN("[hevc] a tagged picture of movie id {} that is not open", id);
      return;
    }
    it = g_decoders.emplace(id, Decoder{}).first;
    it->second.ahead = StartAhead(movie);
    it->second.movie = std::move(movie);
  }
  Decoder& dc = it->second;
  dc.used = std::chrono::steady_clock::now();
  if (index == kIndexUnknown) {
    index = uint32_t(dc.next);
    if (index >= dc.movie->frames.size()) return;
  }
  const auto t0 = std::chrono::steady_clock::now();
  NxvPicture pic{};
  if (!DecodeTo(dc, index, &pic)) return;
  const auto t1 = std::chrono::steady_clock::now();
  WritePicture(base, pic, pl, w, h);
  const auto t2 = std::chrono::steady_clock::now();
  dc.decode_ms += std::chrono::duration<double, std::milli>(t1 - t0).count();
  dc.copy_ms += std::chrono::duration<double, std::milli>(t2 - t1).count();
  ++dc.frames;
  const uint64_t shown = g_shown.fetch_add(1, std::memory_order_relaxed) + 1;
  static const bool log = REXCVAR_GET(nier_hevc_log);
  if (shown == 1 || dc.frames == 1 || (log && dc.frames % 300 == 0)) {
    uint64_t hits = 0, misses = 0;
    if (dc.ahead) {
      std::lock_guard<std::mutex> ahead_lock(dc.ahead->m);
      hits = dc.ahead->hits;
      misses = dc.ahead->misses;
    }
    REXLOG_INFO("[hevc] {}: picture {} of {} shown from H.265 ({}x{}); {} pictures, {:.2f} ms decoding ({:.2f} taking "
                "the frames: {} from the read-ahead, {} read here; {:.2f} in nxv_decode) and {:.2f} ms copying a "
                "picture; {} slices skipped in all ({} tags cut short)",
                dc.movie->name, index, dc.movie->frames.size(), w, h, dc.frames, dc.decode_ms / double(dc.frames),
                dc.read_ms / double(dc.frames), hits, misses, dc.nxv_ms / double(dc.frames),
                dc.copy_ms / double(dc.frames), g_tagged_slices.load(std::memory_order_relaxed),
                g_cut_tags.load(std::memory_order_relaxed));
    if (log) NxvLine(dc);
  }
}

int OpenDecoders() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return int(std::count_if(g_decoders.begin(), g_decoders.end(), [](const auto& entry) { return entry.second.d; }));
}

int CloseDecoders() {
  std::lock_guard<std::mutex> lock(g_mutex);
  int closed = 0;
  for (auto& [id, dc] : g_decoders) {
    if (!dc.d) continue;
    nxv_close(dc.d);
    ++closed;
  }
  g_decoders.clear();
  REXLOG_INFO("[hevc] {} decoder(s) closed from the debug window", closed);
  return closed;
}
#else
void ShowHevc(uint8_t* base, uint32_t id, uint32_t, const Planes& pl, uint32_t w, uint32_t h) {
  for (uint32_t y = 0; y < h; ++y) std::memset(Host(base, pl.y + y * pl.y_pitch), 0x80, w);
  for (uint32_t y = 0; y < h / 2; ++y) {
    std::memset(Host(base, pl.cb + y * pl.c_pitch), 0x80, w / 2);
    std::memset(Host(base, pl.cr + y * pl.c_pitch), 0x80, w / 2);
  }
  rex::memory::MarkStoreCardsAt(base, pl.y, pl.y_pitch * ((h + 15) & ~15u));
  rex::memory::MarkStoreCardsAt(base, pl.cb, pl.c_pitch * ((h + 15) & ~15u));
  if (g_missing.fetch_add(1, std::memory_order_relaxed) == 0)
    REXLOG_WARN("[hevc] movie id {} ({}x{}): an H.265 movie, and this build has no H.265 decoder: its pictures are grey",
                id, w, h);
}
#endif

std::atomic<int> g_diag_i{0}, g_diag_p{0}, g_diag_b{0}, g_diag_frames{0};

}  // namespace

namespace nier {

#if RENUT_NXVIDEO
int HevcOpenDecoders() { return OpenDecoders(); }
int HevcCloseDecoders() { return CloseDecoders(); }
#else
int HevcOpenDecoders() { return 0; }
int HevcCloseDecoders() { return 0; }
#endif

}  // namespace nier

REX_HOOK_RAW(sub_82625E00) {
  if (!TaggedSlice(ctx, base, "I", g_diag_i)) __imp__sub_82625E00(ctx, base);
}

REX_HOOK_RAW(sub_82626950) {
  if (!TaggedSlice(ctx, base, "P", g_diag_p)) __imp__sub_82626950(ctx, base);
}

REX_HOOK_RAW(sub_82626368) {
  if (!TaggedSlice(ctx, base, "B", g_diag_b)) __imp__sub_82626368(ctx, base);
}

REX_HOOK_RAW(sub_82536460) {
  const uint32_t frm = ctx.r4.u32;
  __imp__sub_82536460(ctx, base);
  static const bool on = REXCVAR_GET(nier_hevc_movies);
  static const bool diag = REXCVAR_GET(nier_hevc_diag);
  if (!frm) return;
  const uint32_t buf = Ld32(base, frm + 0);
  if (!buf) return;
  if (diag && g_diag_frames.fetch_add(1, std::memory_order_relaxed) < 6) {
    const uint8_t* q = Host(base, buf);
    REXLOG_INFO("[hevc] mwPlyGetCurFrm: buffer {:08X} {}x{}, first bytes {:02X} {:02X} {:02X} {:02X} {:02X}; {} slices "
                "skipped so far",
                buf, Ld32(base, frm + 12), Ld32(base, frm + 16), q[0], q[1], q[2], q[3], q[4],
                g_tagged_slices.load(std::memory_order_relaxed));
  }
  if (!on) return;
  uint32_t id, index;
  if (!rex::filesystem::ParseSfdHevcTag(Host(base, buf), &id, &index)) {
    static std::atomic<uint64_t> last_tagged{0}, untagged{0};
    const uint64_t now = g_tagged_slices.load(std::memory_order_relaxed);
    if (now && now != last_tagged.exchange(now, std::memory_order_relaxed)) {
      const uint64_t n = untagged.fetch_add(1, std::memory_order_relaxed) + 1;
      if (n <= 4 || n % 1000 == 0)
        REXLOG_WARN("[hevc] a frame without a tag while an H.265 movie plays ({} so far): buffer {:08X} {}x{}", n, buf,
                    Ld32(base, frm + 12), Ld32(base, frm + 16));
    }
    return;
  }
  const uint32_t w = Ld32(base, frm + 12), h = Ld32(base, frm + 16);
  if (!w || !h || w > 4096 || h > 4096) return;
  ShowHevc(base, id, index, SofdecPlanes(buf, w, h), w, h);
}
