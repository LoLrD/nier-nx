#include "nier_achievements_window.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

#include <imgui.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/runtime.h>
#include <rex/system/achievement_manager.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/immediate_drawer.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/overlay/achievement_icon_cache.h>

#include "nier_achievements_ru.h"

#if REX_PLATFORM_SWITCH
extern "C" {
struct NierPlFontData {
  uint32_t type, offset, size;
  void* address;
};
uint32_t plInitialize(int service_type);
uint32_t plGetSharedFontByType(NierPlFontData* font, int shared_font_type);
}
#endif

namespace nier {

namespace {

ImFont* g_main[2] = {};
ImFont* g_small[2] = {};
constexpr float kMainSize[2] = {22.0f, 33.0f};
constexpr float kSmallSize[2] = {18.0f, 27.0f};
constexpr uint32_t kShowUnachieved = 0x8;
constexpr int kPageRows = 5;

const ImVec4 kBlack(0.012f, 0.020f, 0.014f, 0.80f);
const ImVec4 kText(0.880f, 1.000f, 0.900f, 1.00f);
const ImVec4 kTextDim(0.500f, 0.660f, 0.540f, 1.00f);
const ImVec4 kAccent(0.200f, 0.930f, 0.420f, 1.00f);
const ImVec4 kAccentDim(0.090f, 0.420f, 0.190f, 1.00f);
const ImVec4 kAccentDark(0.050f, 0.230f, 0.105f, 1.00f);
const ImVec4 kPanel(0.030f, 0.060f, 0.038f, 1.00f);

const ImGuiKey kGamepadKeys[] = {
    ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight, ImGuiKey_GamepadFaceLeft, ImGuiKey_GamepadFaceUp,
    ImGuiKey_GamepadDpadUp,   ImGuiKey_GamepadDpadDown,  ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight,
    ImGuiKey_GamepadL1,       ImGuiKey_GamepadR1,        ImGuiKey_GamepadL2,       ImGuiKey_GamepadR2,
    ImGuiKey_GamepadStart,    ImGuiKey_GamepadBack,      ImGuiKey_GamepadL3,       ImGuiKey_GamepadR3,
    ImGuiKey_Escape,          ImGuiKey_F8,               ImGuiKey_Enter,
};

bool Russian() {
  static const bool ru = !rex::cvar::GetFlagByName("nier_language_dir").empty();
  return ru;
}

const char* T(const char* ru, const char* en) { return Russian() ? ru : en; }

int Big(const ImGuiIO& io) { return io.DisplaySize.y > 900.0f ? 1 : 0; }

ImFont* InAtlas(const ImGuiIO& io, ImFont* font) {
  return font && io.Fonts && io.Fonts->Fonts.contains(font) ? font : nullptr;
}

ImU32 U32(const ImVec4& c, float alpha = 1.0f) { return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alpha)); }

bool Pressed(ImGuiKey a, ImGuiKey b = ImGuiKey_None, ImGuiKey c = ImGuiKey_None, bool repeat = true) {
  return ImGui::IsKeyPressed(a, repeat) || (b != ImGuiKey_None && ImGui::IsKeyPressed(b, repeat)) ||
         (c != ImGuiKey_None && ImGui::IsKeyPressed(c, repeat));
}

std::string UnlockDate(uint64_t filetime) {
  const std::time_t time = std::time_t(filetime / 10000000ULL - 11644473600ULL);
  std::tm local{};
  localtime_r(&time, &local);
  char text[16];
  std::strftime(text, sizeof(text), Russian() ? "%d.%m.%Y" : "%Y-%m-%d", &local);
  return text;
}

struct Entry {
  rex::system::AchievementInfo info;
  std::string label;
  std::string text;
  bool unlocked = false;
  uint64_t time = 0;
};

std::vector<Entry> Entries(const rex::system::AchievementManager& manager) {
  std::vector<rex::system::AchievementInfo> list = manager.ListAchievements();
  std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
  std::vector<Entry> entries;
  entries.reserve(list.size());
  for (auto& info : list) {
    Entry e;
    e.unlocked = manager.IsUnlocked(info.id);
    e.time = e.unlocked ? manager.GetUnlockTime(info.id) : 0;
    const AchievementText* ru = Russian() ? RussianAchievement(info.id) : nullptr;
    e.label = ru ? ru->label : info.label;
    e.text = e.unlocked ? (ru ? ru->description : info.description) : (ru ? ru->locked : info.unachieved_description);
    if (!e.unlocked && !(info.flags & kShowUnachieved)) e.label = T("Секретное достижение", "Secret Achievement");
    e.info = std::move(info);
    entries.push_back(std::move(e));
  }
  return entries;
}

}  // namespace

void AddAchievementsFonts(ImFontAtlas* atlas) {
#if REX_PLATFORM_SWITCH
  plInitialize(0);
  NierPlFontData font{};
  if (plGetSharedFontByType(&font, 0) != 0 || !font.address || !font.size) return;
  static const ImWchar kRanges[] = {0x0020, 0x017F, 0x0400, 0x045F, 0x2010, 0x2027, 0};
  ImFontConfig config;
  config.FontDataOwnedByAtlas = false;
  config.OversampleH = 2;
  config.OversampleV = 1;
  for (int big : {0, 1}) {
    g_main[big] = atlas->AddFontFromMemoryTTF(font.address, int(font.size), kMainSize[big], &config, kRanges);
    g_small[big] = atlas->AddFontFromMemoryTTF(font.address, int(font.size), kSmallSize[big], &config, kRanges);
  }
#else
  (void)atlas;
#endif
}

AchievementsWindow::AchievementsWindow(rex::ui::ImGuiDrawer* drawer, std::function<rex::Runtime*()> runtime,
                                       std::function<rex::ui::ImmediateDrawer*()> immediate_drawer)
    : rex::ui::ImGuiDialog(drawer), runtime_(std::move(runtime)), immediate_drawer_(std::move(immediate_drawer)) {
  rex::ui::RegisterBind("bind_game_menu", "F8", "Open or close the achievements (L+R+MINUS on the Switch)",
                        [this] { Toggle(); });
}

AchievementsWindow::~AchievementsWindow() {
  rex::ui::UnregisterBind("bind_game_menu");
  if (state_ != State::kClosed) rex::ui::SetGameInputBlocked(false);
}

void AchievementsWindow::Toggle() {
  if (state_ == State::kClosed) {
    Open();
  } else if (state_ == State::kOpening || state_ == State::kOpen) {
    BeginClose();
  }
}

void AchievementsWindow::Open() {
  rex::ui::SetGameInputBlocked(true);
  state_ = State::kOpening;
  scroll_to_row_ = true;
  REXLOG_INFO("[nier] achievements: open");
}

void AchievementsWindow::BeginClose() {
  state_ = State::kClosing;
  REXLOG_INFO("[nier] achievements: closed");
}

bool AchievementsWindow::AnyButtonDown() const {
  return std::any_of(std::begin(kGamepadKeys), std::end(kGamepadKeys), [](ImGuiKey k) { return ImGui::IsKeyDown(k); });
}

rex::system::AchievementManager* AchievementsWindow::Achievements() const {
  rex::Runtime* runtime = runtime_();
  return runtime && runtime->kernel_state() ? &runtime->kernel_state()->achievements() : nullptr;
}

void AchievementsWindow::OnDraw(ImGuiIO& io) {
  if (state_ == State::kClosed) return;
  rex::ui::NoteGameInputBlockDrawn();
  if (state_ == State::kClosing) {
    if (!AnyButtonDown()) {
      rex::ui::SetGameInputBlocked(false);
      state_ = State::kClosed;
    }
    return;
  }
  if (state_ == State::kOpening && !AnyButtonDown()) state_ = State::kOpen;
  rex::system::AchievementManager* manager = Achievements();
  if (!manager) return;
  if (!icons_) {
    rex::ui::ImmediateDrawer* immediate = immediate_drawer_();
    if (immediate) icons_ = std::make_unique<rex::ui::AchievementIconCache>(immediate, runtime_());
  }
  const std::vector<Entry> entries = Entries(*manager);
  const int rows = int(entries.size());

  if (state_ == State::kOpen) {
    const ImGuiKey cancel = io.ConfigNavSwapGamepadButtons ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight;
    if (Pressed(ImGuiKey_GamepadStart, ImGuiKey_Escape, cancel, false)) {
      BeginClose();
      return;
    }
    if (rows > 0) {
      const int before = row_;
      if (Pressed(ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp, ImGuiKey_UpArrow)) row_ = (row_ + rows - 1) % rows;
      if (Pressed(ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown, ImGuiKey_DownArrow)) row_ = (row_ + 1) % rows;
      if (Pressed(ImGuiKey_GamepadL1, ImGuiKey_PageUp)) row_ -= kPageRows;
      if (Pressed(ImGuiKey_GamepadR1, ImGuiKey_PageDown)) row_ += kPageRows;
      row_ = std::clamp(row_, 0, rows - 1);
      if (row_ != before) scroll_to_row_ = true;
    }
  }

  ImFont* main = InAtlas(io, g_main[Big(io)]);
  ImFont* small = InAtlas(io, g_small[Big(io)]);
  const float scale = main ? 1.0f : std::max(1.0f, io.DisplaySize.y / 720.0f) * 1.55f;
  if (main) ImGui::PushFont(main, kMainSize[Big(io)]);

  const ImVec2 pad(22.0f, 14.0f);
  const float win_w = std::floor(io.DisplaySize.x * 0.88f);
  const float win_h = std::floor(io.DisplaySize.y * 0.92f);
  ImGui::SetNextWindowPos(ImVec2(std::floor((io.DisplaySize.x - win_w) * 0.5f), std::floor((io.DisplaySize.y - win_h) * 0.5f)),
                          ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_Always);
  ImGui::SetNextWindowFocus();
  ImGui::PushStyleColor(ImGuiCol_WindowBg, kBlack);
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_Border, kAccent);
  ImGui::PushStyleColor(ImGuiCol_Text, kText);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, pad);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar |
                                 ImGuiWindowFlags_NoScrollWithMouse;
  if (ImGui::Begin("##nier_achievements", nullptr, flags)) {
    if (!main) ImGui::SetWindowFontScale(scale);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float width = ImGui::GetContentRegionAvail().x;
    const float font = ImGui::GetFontSize();
    ImFont* text_font = small ? small : ImGui::GetFont();
    const float text_size = small ? kSmallSize[Big(io)] : font * 0.8f;

    int unlocked = 0, earned = 0, total = 0;
    for (const Entry& e : entries) {
      total += int(e.info.gamerscore);
      if (e.unlocked) {
        ++unlocked;
        earned += int(e.info.gamerscore);
      }
    }
    const ImVec2 p = ImGui::GetCursorScreenPos();
    dl->AddText(p, U32(kAccent), T("Достижения", "Achievements"));
    char line[96];
    std::snprintf(line, sizeof(line), "%dG / %dG", earned, total);
    dl->AddText(ImVec2(p.x + width - ImGui::CalcTextSize(line).x, p.y), U32(kAccent), line);
    std::snprintf(line, sizeof(line), T("Получено %d из %d", "%d of %d unlocked"), unlocked, rows);
    dl->AddText(ImVec2(p.x, p.y + font * 1.3f), U32(kText), line);
    const float by = p.y + font * 2.65f, bh = font * 0.32f;
    dl->AddRectFilled(ImVec2(p.x, by), ImVec2(p.x + width, by + bh), U32(kAccentDark), bh * 0.5f);
    if (unlocked > 0) {
      dl->AddRectFilled(ImVec2(p.x, by), ImVec2(p.x + width * float(unlocked) / float(rows), by + bh), U32(kAccent),
                        bh * 0.5f);
    }
    ImGui::Dummy(ImVec2(width, font * 3.4f));

    const float footer_h = text_size * 1.9f;
    const float list_h = ImGui::GetContentRegionAvail().y - footer_h;
    const float row_h = font * 2.9f;
    const float icon = row_h - font * 0.6f;
    const float rpad = font * 0.7f;
    ImGui::BeginChild("##list", ImVec2(0.0f, list_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar);
    if (!main) ImGui::SetWindowFontScale(scale);
    ImDrawList* cl = ImGui::GetWindowDrawList();
    const float cw = ImGui::GetContentRegionAvail().x;
    for (int i = 0; i < rows; ++i) {
      const Entry& e = entries[size_t(i)];
      const bool sel = i == row_;
      const ImVec2 rp = ImGui::GetCursorScreenPos();
      ImGui::Dummy(ImVec2(cw, row_h));
      if (sel && scroll_to_row_) {
        const int visible = std::max(1, int(ImGui::GetWindowHeight() / row_h + 0.01f));
        const int first = std::clamp(i - visible / 2, 0, std::max(0, rows - visible));
        ImGui::SetScrollY(float(first) * row_h);
        scroll_to_row_ = false;
      }
      const ImVec2 ra(rp.x, rp.y + 2.0f), rb(rp.x + cw, rp.y + row_h - 2.0f);
      if (sel) {
        cl->AddRectFilled(ra, rb, U32(kAccentDark), 6.0f);
        cl->AddRectFilled(ra, ImVec2(ra.x + 5.0f, rb.y), U32(kAccent), 2.0f);
      } else if (e.unlocked) {
        cl->AddRectFilled(ra, rb, U32(kPanel), 6.0f);
      }
      const ImVec2 ia(rp.x + rpad * 1.4f, rp.y + (row_h - icon) * 0.5f), ib(ia.x + icon, ia.y + icon);
      rex::ui::ImmediateTexture* tex = icons_ ? icons_->GetIcon(e.info) : nullptr;
      if (tex) {
        cl->AddImage(reinterpret_cast<ImTextureID>(tex), ia, ib, ImVec2(0, 0), ImVec2(1, 1),
                     e.unlocked ? IM_COL32_WHITE : IM_COL32(90, 110, 95, 255));
      }
      cl->AddRect(ia, ib, U32(e.unlocked ? kAccent : kAccentDim), 4.0f, 0, e.unlocked ? 2.0f : 1.0f);
      const float tx = ib.x + rpad;
      char score[16];
      std::snprintf(score, sizeof(score), "%uG", e.info.gamerscore);
      const float sw = ImGui::CalcTextSize(score).x;
      cl->AddText(ImVec2(rp.x + cw - rpad - sw, rp.y + font * 0.35f), U32(e.unlocked ? kAccent : kTextDim), score);
      cl->AddText(ImVec2(tx, rp.y + font * 0.35f), U32(e.unlocked ? kText : kTextDim), e.label.c_str());
      std::string tag;
      if (e.unlocked) tag = e.time ? std::string(T("Получено ", "Unlocked ")) + UnlockDate(e.time) : T("Получено", "Unlocked");
      const float tw = tag.empty() ? 0.0f : text_font->CalcTextSizeA(text_size, FLT_MAX, 0.0f, tag.c_str()).x;
      const float text_w = rp.x + cw - rpad - tx - (tw > 0.0f ? tw + rpad : 0.0f);
      cl->AddText(text_font, text_size, ImVec2(tx, rp.y + font * 1.55f), U32(kTextDim, e.unlocked ? 1.0f : 0.8f),
                  e.text.c_str(), nullptr, text_w);
      if (!tag.empty()) {
        cl->AddText(text_font, text_size, ImVec2(rp.x + cw - rpad - tw, rp.y + font * 1.55f), U32(kAccent), tag.c_str());
      }
    }
    ImGui::EndChild();

    const ImVec2 f = ImGui::GetCursorScreenPos();
    dl->AddLine(ImVec2(f.x - 4.0f, f.y + text_size * 0.3f), ImVec2(f.x + width + 4.0f, f.y + text_size * 0.3f),
                U32(kAccentDim), 2.0f);
    dl->AddText(text_font, text_size, ImVec2(f.x, f.y + text_size * 0.6f), U32(kTextDim),
                T("Вверх/вниз: выбор   L/R: на 5 строк   B или +: закрыть",
                  "Up/Down: select   L/R: 5 rows   B or +: close"));
  }
  ImGui::End();
  ImGui::PopStyleVar(4);
  ImGui::PopStyleColor(4);
  if (main) ImGui::PopFont();
}

}  // namespace nier
