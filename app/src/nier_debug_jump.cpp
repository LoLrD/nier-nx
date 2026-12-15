#include "nier_debug.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <fstream>
#include <system_error>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc.h>

REXCVAR_DEFINE_BOOL(nier_debug, false, "NieR",
                    "The debug window (L+R+PLUS on the Switch, F9 elsewhere): jumps to scenes with the loaded "
                    "character, the hero's life held, the frame's times, the clocks and the memory")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82596750);
REX_EXTERN(sub_82337E78);
REX_EXTERN(sub_82337F20);
REX_EXTERN(sub_8239CA90);
REX_EXTERN(sub_821B8A78);

namespace {

constexpr uint32_t kFlags = 0x84C01E80, kPhases = 0x84DFD610, kHero = 0x848BE4B0, kMapName = 0x84CC6BA4;
constexpr uint32_t kHeroLevel = 4764, kFullLife = 99999;
constexpr uint32_t kMapNameSize = 32;
constexpr int64_t kRunningForMs = 1000;

std::atomic<int> g_jump{-1};
std::atomic<int64_t> g_running_ms{0};
std::atomic<bool> g_hold_life{false};

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t value;
  std::memcpy(&value, base + address, sizeof(value));
  return __builtin_bswap32(value);
}

void StoreFloat(uint8_t* base, uint32_t address, float value) {
  uint32_t bits;
  std::memcpy(&bits, &value, sizeof(bits));
  bits = __builtin_bswap32(bits);
  std::memcpy(base + address, &bits, sizeof(bits));
}

nier::DebugScene HookScene(const char* ru, const char* en, uint32_t last) {
  constexpr uint32_t kFirst = 376, kLast = 387;
  nier::DebugScene scene{ru, en, "A_CLIFF_VILLAGE_01", {127, 202, 374, 375}, {}};
  for (uint32_t flag = kFirst; flag <= kLast; ++flag) (flag <= last ? scene.on : scene.off).push_back(flag);
  return scene;
}

void Jump(PPCContext& ctx, uint8_t* base, const nier::DebugScene& scene) {
  const PPCContext keep = ctx;
  for (const bool on : {true, false}) {
    for (const uint32_t flag : on ? scene.on : scene.off) {
      ctx.r3.u64 = kFlags;
      ctx.r4.u64 = flag;
      if (on) {
        sub_82337E78(ctx, base);
      } else {
        sub_82337F20(ctx, base);
      }
      ctx = keep;
    }
  }
  const uint32_t stack = (ctx.r1.u32 - 1024) & ~15u;
  const uint32_t matrix = stack + 256, name = matrix + 64;
  for (uint32_t i = 0; i < 16; ++i) StoreFloat(base, matrix + i * 4, i % 5 == 0 ? 1.0f : 0.0f);
  std::memset(base + name, 0, kMapNameSize);
  std::memcpy(base + name, scene.map.data(), scene.map.size());
  ctx.r1.u64 = stack;
  ctx.r3.u64 = kPhases;
  ctx.r4.u64 = name;
  ctx.r5.u64 = matrix;
  sub_8239CA90(ctx, base);
  ctx = keep;
  REXLOG_INFO("[nier] debug: jump to {} ({}), {} flags on, {} off", scene.en, scene.map, scene.on.size(),
              scene.off.size());
}

void HoldLife(PPCContext& ctx, uint8_t* base) {
  if (!Load32(base, kHero + kHeroLevel)) return;
  const PPCContext keep = ctx;
  ctx.r3.u64 = kHero;
  ctx.r4.u64 = kFullLife;
  sub_821B8A78(ctx, base);
  ctx = keep;
}

bool CopyFile(const std::filesystem::path& from, const std::filesystem::path& to) {
  std::ifstream in(from, std::ios::binary);
  if (!in.is_open()) return false;
  std::ofstream out(to, std::ios::binary | std::ios::trunc);
  std::vector<char> buffer(1 << 16);
  while (in.read(buffer.data(), std::streamsize(buffer.size())) || in.gcount() > 0)
    out.write(buffer.data(), in.gcount());
  out.close();
  std::error_code ec;
  return out.good() && std::filesystem::file_size(from, ec) == std::filesystem::file_size(to, ec) && !ec;
}

}  // namespace

namespace nier {

bool DebugOn() {
  static const bool on = REXCVAR_GET(nier_debug);
  return on;
}

const std::vector<DebugScene>& DebugScenes() {
  static const std::vector<DebugScene> scenes = {HookScene("Хук: фаза 1", "Hook: phase 1", 376),
                                                 HookScene("Хук: фаза 2", "Hook: phase 2", 379),
                                                 HookScene("Хук: погоня", "Hook: the chase", 381),
                                                 HookScene("Хук: фаза 3", "Hook: phase 3", 383),
                                                 HookScene("Хук: финал", "Hook: the end", 385)};
  return scenes;
}

bool GameRunning() { return NowMs() - g_running_ms.load(std::memory_order_relaxed) < kRunningForMs; }

void RequestJump(size_t scene) { g_jump.store(int(scene), std::memory_order_relaxed); }

bool HeroLifeHeld() { return g_hold_life.load(std::memory_order_relaxed); }

void SetHeroLifeHeld(bool held) {
  g_hold_life.store(held, std::memory_order_relaxed);
  REXLOG_INFO("[nier] debug: the hero's life {}", held ? "held full" : "as the game has it");
}

bool CopySaves(const std::filesystem::path& user_root, uint32_t title_id, std::string* copied_to) {
  namespace fs = std::filesystem;
  const std::string title = fmt::format("{:08X}", title_id);
  std::error_code ec;
  std::vector<fs::path> folders;
  if (fs::is_directory(user_root / title, ec)) folders.push_back(title);
  for (fs::directory_iterator it(user_root, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->is_directory(ec) && fs::is_directory(it->path() / title, ec))
      folders.push_back(it->path().filename() / title);
  }
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  localtime_r(&now, &local);
  char stamp[32];
  std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
  const fs::path to = user_root / "saves_before_debug" / stamp;
  size_t files = 0;
  for (const fs::path& folder : folders) {
    const fs::path from = user_root / folder;
    for (fs::recursive_directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
      const fs::path target = to / folder / it->path().lexically_relative(from);
      if (it->is_directory(ec)) {
        fs::create_directories(target, ec);
        continue;
      }
      fs::create_directories(target.parent_path(), ec);
      if (ec || !CopyFile(it->path(), target)) {
        REXLOG_ERROR("[nier] debug: {} was not copied to {}", it->path().string(), target.string());
        return false;
      }
      ++files;
    }
  }
  if (ec) {
    REXLOG_ERROR("[nier] debug: the saves under {} were not copied: {}", user_root.string(), ec.message());
    return false;
  }
  *copied_to = to.string();
  REXLOG_INFO("[nier] debug: {} save file(s) in {} folder(s) copied to {}", files, folders.size(), *copied_to);
  return true;
}

}  // namespace nier

REX_HOOK_RAW(sub_82596750) {
  __imp__sub_82596750(ctx, base);
  if (!nier::DebugOn() || !Load32(base, kHero + kHeroLevel) || !base[kMapName]) return;
  g_running_ms.store(NowMs(), std::memory_order_relaxed);
  if (const int scene = g_jump.exchange(-1, std::memory_order_relaxed); scene >= 0)
    Jump(ctx, base, nier::DebugScenes()[size_t(scene)]);
  if (g_hold_life.load(std::memory_order_relaxed)) HoldLife(ctx, base);
}
