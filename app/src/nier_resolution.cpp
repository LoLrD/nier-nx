#include <atomic>
#include <chrono>
#include <cstring>

#include <rex/chrono/clock.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "renut_engine/gpu/guest/guest_memory.h"

REXCVAR_DEFINE_BOOL(nier_gpu_timer_real, true, "NieR/GPU",
                    "The game's own dynamic resolution (sub_82191D60: 1280x720, 1024x576 or 768x432 by its \"GPU\" "
                    "timer against 31.2 ms) gets the GPU's real time a frame: its GPU stamps are callbacks the render "
                    "thread runs while recording, which measured the recording (0.3-1.8 ms), so it never lowered the "
                    "scene. false: the game's own stamps")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(nier_resolution_test_s, 0, "NieR/GPU",
                     "A test of the game's three scene sizes: every this many seconds the next of 1280x720, 1024x576 "
                     "and 768x432, whatever the GPU's time. 0: the game chooses")
    .range(0, 600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {

using renut::gpu::GuestPtr;

constexpr u32 kGpuStampCallback = 0x825A6EC0;
constexpr u32 kGpuStampEnd = 1;
constexpr u32 kGpuFrameIndex = 0x1E1D0;
constexpr u32 kGpuStamps = 0x1E1F0;
constexpr u32 kWantedLevel = 0x827CE7E4;
constexpr u32 kGovernor = 0x848416E8;
constexpr u32 kProfilerPointer = 0x84841AF8;
constexpr u32 kGovernorOffFlag = 0x84B8C9A0;
constexpr u32 kGovernorOffWords = 0x84C13F44;
constexpr u32 kProfileFrameBytes = 41088;
constexpr u32 kProfileGroupBytes = 5136;
constexpr u32 kProfileEntryBytes = 80;

std::atomic<double> g_gpu_ms{0.0};

u32 LoadU32(u32 va) {
  return u32(*GuestPtr<const be_u32>(va));
}

u64 LoadU64(u32 va) {
  return u64(*GuestPtr<const be_u64>(va));
}

void StoreU32(u32 va, u32 value) {
  *GuestPtr<be_u32>(va) = value;
}

void StoreU64(u32 va, u64 value) {
  *GuestPtr<be_u64>(va) = value;
}

f32 LoadF32(u32 va) {
  return f32(*GuestPtr<const be_f32>(va));
}

double ProfileMs(u32 profiler, const char *name) {
  const u32 frame = profiler + LoadU32(profiler + 76) * kProfileFrameBytes + 80;
  const u32 groups = LoadU32(profiler + 36);
  for (u32 g = 0; g < groups; ++g) {
    const u32 group = frame + g * kProfileGroupBytes;
    const u32 entries = LoadU32(group);
    for (u32 e = 0; e < entries; ++e) {
      const u32 entry = group + 16 + e * kProfileEntryBytes;
      if (std::strcmp(GuestPtr<const char>(entry), name) == 0)
        return (LoadF32(entry + 68) - LoadF32(entry + 64)) * 1000.0;
    }
  }
  return 0.0;
}

bool GovernorActive() {
  if (*GuestPtr<const u8>(kGovernorOffFlag))
    return false;
  for (u32 i = 0; i < 4; ++i)
    if (LoadU32(kGovernorOffWords + i * 4))
      return false;
  return true;
}

}  // namespace

void NierNoteGpuFrame(double gpu_ms) {
  g_gpu_ms.store(gpu_ms, std::memory_order_relaxed);
}

void NierAfterGuestCallback(u32 function, u32 context) {
  if (function != kGpuStampCallback || context != kGpuStampEnd)
    return;
  static const int32_t test_s = REXCVAR_GET(nier_resolution_test_s);
  if (test_s > 0) {
    static const auto start = std::chrono::steady_clock::now();
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start);
    StoreU32(kWantedLevel, u32(seconds.count() / test_s % 3));
  }
  static const bool on = REXCVAR_GET(nier_gpu_timer_real);
  if (!on)
    return;
  const double gpu_ms = g_gpu_ms.load(std::memory_order_relaxed);
  const u32 profiler = LoadU32(kProfilerPointer);
  if (gpu_ms <= 0.0 || !profiler)
    return;
  const u32 stamps = profiler + LoadU32(profiler + kGpuFrameIndex) * kProfileFrameBytes + kGpuStamps;
  const u64 ticks = u64(gpu_ms * 1e-3 * double(rex::chrono::Clock::guest_tick_frequency()));
  const u64 begin = LoadU64(stamps + 56) - ticks;
  StoreU64(stamps + 48, begin);
  StoreU64(profiler + LoadU32(profiler + 72) * kProfileFrameBytes + 144, begin);
  StoreU64(profiler + LoadU32(profiler + 76) * kProfileFrameBytes + 144, begin);
}

void NierResolutionReport() {
  const u32 profiler = LoadU32(kProfilerPointer);
  if (!profiler)
    return;
  REXLOG_INFO("[nier] resolution level {} (governor {}, {} frames over, {} under, {}); the game's GPU {:.2f} ms, "
              "Main {:.2f} ms",
              LoadU32(kWantedLevel), LoadU32(kGovernor), LoadU32(kGovernor + 4), LoadU32(kGovernor + 8),
              GovernorActive() ? "active" : "off", ProfileMs(profiler, "GPU"), ProfileMs(profiler, "Main"));
}
