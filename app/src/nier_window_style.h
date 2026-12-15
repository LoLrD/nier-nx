#pragma once

#include <imgui.h>

namespace nier::style {

extern const ImVec4 kBlack, kText, kTextDim, kAccent, kAccentDim, kAccentDark, kPanel;

void AddFonts(ImFontAtlas* atlas);
bool Russian();
const char* T(const char* ru, const char* en);
ImFont* MainFont(const ImGuiIO& io);
ImFont* SmallFont(const ImGuiIO& io);
float MainSize(const ImGuiIO& io);
float SmallSize(const ImGuiIO& io);
ImU32 U32(const ImVec4& c, float alpha = 1.0f);
bool Pressed(ImGuiKey a, ImGuiKey b = ImGuiKey_None, ImGuiKey c = ImGuiKey_None, bool repeat = true);
bool AnyButtonDown();
bool Begin(const ImGuiIO& io, const char* id, float width, float height);
void End(const ImGuiIO& io);

}  // namespace nier::style
