#include "nier_debug_window.h"

#include <algorithm>
#include <cstdint>
#include <string>

#include <fmt/format.h>
#include <imgui.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/keybinds.h>

#if REX_PLATFORM_SWITCH
#include <rex/input/switch/switch_input_driver.h>
#endif

#include "nier_debug.h"
#include "nier_window_style.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/overlays/app_imgui.h"
#include "renut_engine/perf/frame_stats.h"

#if REX_PLATFORM_SWITCH
extern "C" void RexSwitchPerfClocks(uint32_t mhz[3], float* soc_degrees);
#endif

namespace renut::gpu {
uint64_t StreamCacheBytes();
}  // namespace renut::gpu

namespace nier {

namespace {

using namespace style;

constexpr auto kRefresh = std::chrono::milliseconds(500);
constexpr uint32_t kNoFigure = UINT32_MAX;

#if REX_PLATFORM_SWITCH
std::string Known(uint32_t value) { return value ? std::to_string(value) : "?"; }
#endif

std::string FreeMb(uint32_t mb) { return mb == kNoFigure ? "?" : std::to_string(mb); }

}  // namespace

DebugWindow::DebugWindow(rex::ui::ImGuiDrawer* drawer, std::function<rex::Runtime*()> runtime)
    : rex::ui::ImGuiDialog(drawer), runtime_(std::move(runtime)) {
  rex::ui::RegisterBind("bind_debug_menu", "F9", "Open or close the debug window (L+R+PLUS on the Switch)",
                        [this] { Toggle(); });
#if REX_PLATFORM_SWITCH
  rex::input::nx::SetDebugMenuCombo("L+R+PLUS");
#endif
}

DebugWindow::~DebugWindow() {
  rex::ui::UnregisterBind("bind_debug_menu");
  if (state_ != State::kClosed) rex::ui::SetGameInputBlocked(false);
}

void DebugWindow::Toggle() {
  if (state_ == State::kClosed) {
    Open();
  } else if (state_ == State::kOpening || state_ == State::kOpen) {
    BeginClose();
  }
}

void DebugWindow::Open() {
  rex::ui::SetGameInputBlocked(true);
  state_ = State::kOpening;
  refreshed_ = {};
  REXLOG_INFO("[nier] debug window: open");
}

void DebugWindow::BeginClose() {
  state_ = State::kClosing;
  REXLOG_INFO("[nier] debug window: closed");
}

void DebugWindow::Jump() {
  const DebugScene& scene = DebugScenes()[scene_];
  if (!GameRunning()) {
    status_ = T("Сначала загрузите сохранение: прыжок работает только в игре.",
                "Load a save first: a jump works only in the game.");
    return;
  }
  rex::Runtime* runtime = runtime_();
  if (!saves_copied_ && runtime && runtime->kernel_state()) {
    std::string to;
    if (!CopySaves(runtime->user_data_root(), runtime->kernel_state()->title_id(), &to)) {
      status_ = T("Сохранения не скопировались, прыжка не будет (подробности в журнале).",
                  "The saves were not copied, no jump (the log has why).");
      return;
    }
    saves_copied_ = true;
  }
  RequestJump(scene_);
  status_ = fmt::format("{}: {}", T("Прыжок", "Jump"), Russian() ? scene.ru : scene.en);
  BeginClose();
}

void DebugWindow::Act(int row, int dir) {
  const size_t scenes = DebugScenes().size();
  switch (row) {
    case kScene:
      if (dir == 0) {
        Jump();
      } else {
        scene_ = (scene_ + scenes + size_t(dir > 0 ? 1 : scenes - 1)) % scenes;
      }
      break;
    case kLife:
      SetHeroLifeHeld(!HeroLifeHeld());
      break;
    case kVideo:
      if (dir == 0) {
        const int closed = HevcCloseDecoders();
        status_ = fmt::format("{}: {}", T("Закрыто декодеров", "Decoders closed"), closed);
      }
      break;
  }
}

void DebugWindow::Refresh() {
  const auto now = std::chrono::steady_clock::now();
  if (now - refreshed_ < kRefresh) return;
  refreshed_ = now;
  const renut::frame_stats::Snapshot frame = renut::frame_stats::Get();
  const renut::frame_stats::PacingSnapshot pacing = renut::frame_stats::GetPacingSnapshot();
  lines_[0] = fmt::format("{:.1f} {}   {} {:.1f} {}   {} {:.1f}   GPU {:.1f}   {} {:.0f} {}", frame.fps,
                          T("к/с", "fps"), T("игра", "game"), pacing.avg_cpu_active_ms, T("мс", "ms"),
                          T("рендер", "render"), frame.render_thread_ms, frame.gpu_ms, T("худший", "worst"),
                          frame.worst_ms, T("мс", "ms"));
#if REX_PLATFORM_SWITCH
  uint32_t mhz[3];
  float soc = 0.0f;
  RexSwitchPerfClocks(mhz, &soc);
  lines_[1] = fmt::format("CPU {}   GPU {}   {} {} {}   {} {} °C   ({})", Known(mhz[0]), Known(mhz[1]),
                          T("память", "memory"), Known(mhz[2]), T("МГц", "MHz"), T("чип", "SoC"),
                          Known(uint32_t(soc)), T("раз в 10 с", "every 10 s"));
#else
  lines_[1] = T("Частоты и температура: только на Switch.", "Clocks and temperature: on the Switch only.");
#endif
  const char* memory = banjo::renut_gpu::MemoryCritical() ? T("критично", "critical")
                       : banjo::renut_gpu::MemoryLow()    ? T("мало", "low")
                                                          : T("норма", "fine");
  lines_[2] = fmt::format("{} {} {} (CPU {})   {} {}   {} {:.0f} {}", T("свободно", "free"),
                          FreeMb(banjo::renut_gpu::g_heap_free_mb.load(std::memory_order_relaxed)), T("МБ", "MB"),
                          FreeMb(banjo::renut_gpu::g_cpu_free_mb.load(std::memory_order_relaxed)),
                          T("память:", "memory:"), memory, T("кэш геометрии", "geometry cache"),
                          double(renut::gpu::StreamCacheBytes()) / double(1u << 20), T("МБ", "MB"));
}

void DebugWindow::OnDraw(ImGuiIO& io) {
  if (state_ == State::kClosed || !AppImGuiReady()) return;
  rex::ui::NoteGameInputBlockDrawn();
  if (state_ == State::kClosing) {
    if (!AnyButtonDown()) {
      rex::ui::SetGameInputBlocked(false);
      state_ = State::kClosed;
    }
    return;
  }
  rex::ui::SetGameInputBlocked(true);
  if (state_ == State::kOpening && !AnyButtonDown()) state_ = State::kOpen;

  if (state_ == State::kOpen) {
    const ImGuiKey cancel = io.ConfigNavSwapGamepadButtons ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight;
    const ImGuiKey accept = io.ConfigNavSwapGamepadButtons ? ImGuiKey_GamepadFaceRight : ImGuiKey_GamepadFaceDown;
    if (Pressed(ImGuiKey_GamepadStart, ImGuiKey_Escape, cancel, false)) {
      BeginClose();
      return;
    }
    if (Pressed(ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp, ImGuiKey_UpArrow)) row_ = (row_ + kRows - 1) % kRows;
    if (Pressed(ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown, ImGuiKey_DownArrow)) row_ = (row_ + 1) % kRows;
    if (Pressed(ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft, ImGuiKey_LeftArrow)) Act(row_, -1);
    if (Pressed(ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight, ImGuiKey_RightArrow)) Act(row_, +1);
    if (Pressed(accept, ImGuiKey_Enter, ImGuiKey_None, false)) Act(row_, 0);
    if (state_ != State::kOpen) return;
  }
  Refresh();

  ImFont* small = SmallFont(io);
  const float scale = MainFont(io) ? 1.0f : std::max(1.0f, io.DisplaySize.y / 720.0f) * 1.55f;
  if (Begin(io, "##nier_debug", 0.80f, 0.66f)) {
    if (!MainFont(io)) ImGui::SetWindowFontScale(scale);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float width = ImGui::GetContentRegionAvail().x;
    const float font = ImGui::GetFontSize();
    ImFont* text_font = small ? small : ImGui::GetFont();
    const float text_size = small ? SmallSize(io) : font * 0.8f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    dl->AddText(p, U32(kAccent), T("Отладка", "Debug"));
    dl->AddText(ImVec2(p.x + width - ImGui::CalcTextSize("nier_debug").x, p.y), U32(kTextDim), "nier_debug");
    float y = p.y + font * 1.8f;

    const DebugScene& scene = DebugScenes()[scene_];
    const int decoders = HevcOpenDecoders();
    const std::string values[kRows] = {
        fmt::format("<  {}  >", Russian() ? scene.ru : scene.en),
        fmt::format("<  {}  >", HeroLifeHeld() ? T("не кончается", "held full") : T("обычная", "as in the game")),
        decoders ? fmt::format("{} ({})", T("открыт", "open"), decoders) : std::string(T("закрыт", "closed"))};
    const char* labels[kRows] = {T("Сцена", "Scene"), T("Жизнь героя", "Hero's life"),
                                 T("Видеодекодер", "Video decoder")};
    const char* hints[kRows] = {T("A: перейти", "A: jump"), T("A: переключить", "A: toggle"),
                                decoders ? T("A: закрыть", "A: close") : ""};
    const float row_h = font * 1.9f;
    for (int i = 0; i < kRows; ++i) {
      const ImVec2 a(p.x, y), b(p.x + width, y + row_h - 4.0f);
      if (i == row_) {
        dl->AddRectFilled(a, b, U32(kAccentDark), 6.0f);
        dl->AddRectFilled(a, ImVec2(a.x + 5.0f, b.y), U32(kAccent), 2.0f);
      }
      const float ty = y + (row_h - 4.0f - font) * 0.5f;
      dl->AddText(ImVec2(p.x + font * 0.7f, ty), U32(kText), labels[i]);
      dl->AddText(ImVec2(p.x + width * 0.34f, ty), U32(i == row_ ? kAccent : kText), values[i].c_str());
      const float hw = ImGui::CalcTextSize(hints[i]).x;
      dl->AddText(ImVec2(b.x - font * 0.7f - hw, ty), U32(kTextDim), hints[i]);
      y += row_h;
    }
    y += font * 0.4f;
    dl->AddLine(ImVec2(p.x - 4.0f, y), ImVec2(p.x + width + 4.0f, y), U32(kAccentDim), 2.0f);
    y += font * 0.6f;
    for (const std::string& line : lines_) {
      dl->AddText(text_font, text_size, ImVec2(p.x, y), U32(kText), line.c_str());
      y += text_size * 1.5f;
    }
    if (!status_.empty()) {
      y += text_size * 0.4f;
      dl->AddText(text_font, text_size, ImVec2(p.x, y), U32(kAccent), status_.c_str(), nullptr);
    }
    ImGui::Dummy(ImVec2(width, ImGui::GetContentRegionAvail().y - text_size * 1.9f));
    const ImVec2 f = ImGui::GetCursorScreenPos();
    dl->AddLine(ImVec2(f.x - 4.0f, f.y + text_size * 0.3f), ImVec2(f.x + width + 4.0f, f.y + text_size * 0.3f),
                U32(kAccentDim), 2.0f);
    dl->AddText(text_font, text_size, ImVec2(f.x, f.y + text_size * 0.6f), U32(kTextDim),
                T("Вверх/вниз: строка   Влево/вправо: значение   A: действие   B или +: закрыть",
                  "Up/Down: row   Left/Right: value   A: act   B or +: close"));
  }
  End(io);
}

}  // namespace nier
