#include "nier_window_style.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include <rex/cvar.h>
#include <rex/platform.h>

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

namespace nier::style {

namespace {

ImFont* g_main[2] = {};
ImFont* g_small[2] = {};
constexpr float kMainSize[2] = {22.0f, 33.0f};
constexpr float kSmallSize[2] = {18.0f, 27.0f};

const ImGuiKey kButtons[] = {
    ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight, ImGuiKey_GamepadFaceLeft, ImGuiKey_GamepadFaceUp,
    ImGuiKey_GamepadDpadUp,   ImGuiKey_GamepadDpadDown,  ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight,
    ImGuiKey_GamepadL1,       ImGuiKey_GamepadR1,        ImGuiKey_GamepadL2,       ImGuiKey_GamepadR2,
    ImGuiKey_GamepadStart,    ImGuiKey_GamepadBack,      ImGuiKey_GamepadL3,       ImGuiKey_GamepadR3,
    ImGuiKey_Escape,          ImGuiKey_F8,               ImGuiKey_F9,              ImGuiKey_Enter,
};

int Big(const ImGuiIO& io) { return io.DisplaySize.y > 900.0f ? 1 : 0; }

ImFont* InAtlas(const ImGuiIO& io, ImFont* font) {
  return font && io.Fonts && io.Fonts->Fonts.contains(font) ? font : nullptr;
}

}  // namespace

const ImVec4 kBlack(0.012f, 0.020f, 0.014f, 0.80f);
const ImVec4 kText(0.880f, 1.000f, 0.900f, 1.00f);
const ImVec4 kTextDim(0.500f, 0.660f, 0.540f, 1.00f);
const ImVec4 kAccent(0.200f, 0.930f, 0.420f, 1.00f);
const ImVec4 kAccentDim(0.090f, 0.420f, 0.190f, 1.00f);
const ImVec4 kAccentDark(0.050f, 0.230f, 0.105f, 1.00f);
const ImVec4 kPanel(0.030f, 0.060f, 0.038f, 1.00f);

void AddFonts(ImFontAtlas* atlas) {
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

bool Russian() {
  static const bool ru = !rex::cvar::GetFlagByName("nier_language_dir").empty();
  return ru;
}

const char* T(const char* ru, const char* en) { return Russian() ? ru : en; }

ImFont* MainFont(const ImGuiIO& io) { return InAtlas(io, g_main[Big(io)]); }
ImFont* SmallFont(const ImGuiIO& io) { return InAtlas(io, g_small[Big(io)]); }
float MainSize(const ImGuiIO& io) { return kMainSize[Big(io)]; }
float SmallSize(const ImGuiIO& io) { return kSmallSize[Big(io)]; }

ImU32 U32(const ImVec4& c, float alpha) { return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alpha)); }

bool Pressed(ImGuiKey a, ImGuiKey b, ImGuiKey c, bool repeat) {
  return ImGui::IsKeyPressed(a, repeat) || (b != ImGuiKey_None && ImGui::IsKeyPressed(b, repeat)) ||
         (c != ImGuiKey_None && ImGui::IsKeyPressed(c, repeat));
}

bool AnyButtonDown() {
  return std::any_of(std::begin(kButtons), std::end(kButtons), [](ImGuiKey k) { return ImGui::IsKeyDown(k); });
}

bool Begin(const ImGuiIO& io, const char* id, float width, float height) {
  ImFont* main = MainFont(io);
  if (main) ImGui::PushFont(main, MainSize(io));
  const ImVec2 size(std::floor(io.DisplaySize.x * width), std::floor(io.DisplaySize.y * height));
  ImGui::SetNextWindowPos(
      ImVec2(std::floor((io.DisplaySize.x - size.x) * 0.5f), std::floor((io.DisplaySize.y - size.y) * 0.5f)),
      ImGuiCond_Always);
  ImGui::SetNextWindowSize(size, ImGuiCond_Always);
  ImGui::SetNextWindowFocus();
  ImGui::PushStyleColor(ImGuiCol_WindowBg, kBlack);
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_Border, kAccent);
  ImGui::PushStyleColor(ImGuiCol_Text, kText);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f, 14.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar |
                                 ImGuiWindowFlags_NoScrollWithMouse;
  return ImGui::Begin(id, nullptr, flags);
}

void End(const ImGuiIO& io) {
  ImGui::End();
  ImGui::PopStyleVar(4);
  ImGui::PopStyleColor(4);
  if (MainFont(io)) ImGui::PopFont();
}

}  // namespace nier::style
