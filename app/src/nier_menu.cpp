#include "nier_menu.h"

#include <array>
#include <cmath>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

#include <imgui.h>
#include <rex/cvar.h>
#include <rex/logging.h>

REXCVAR_DECLARE(uint32_t, user_language);
REXCVAR_DECLARE(std::string, nier_language_dir);
REXCVAR_DECLARE(int32_t, nier_resolution_level);
REXCVAR_DECLARE(double, nier_level1_scale);
REXCVAR_DECLARE(double, nier_level2_scale);
REXCVAR_DECLARE(bool, nier_dynamic_resolution);
REXCVAR_DECLARE(bool, nier_fsr);
REXCVAR_DECLARE(double, nier_npc_update_scale);

namespace nier::menu {
namespace {

constexpr const char* kFileName = "nier_menu.txt";
constexpr int kRussian = 4;
constexpr int kFullResolution = 0;
constexpr int kRows = 5;
constexpr float kFontScale = 1.5f;
constexpr float kWidth = 560.0f;
constexpr float kLabelColumn = 26.0f;
constexpr float kValueColumn = 270.0f;

struct Language {
  const char* key;
  const char* label;
  uint32_t id;
};
constexpr std::array<Language, 5> kLanguages = {{
    {"en", "English", 1},
    {"de", "Deutsch", 3},
    {"fr", "Francais", 4},
    {"ja", "Japanese", 2},
    {"ru", "Russian", 1},
}};

struct Resolution {
  const char* key;
  double scale;
  double reduced_scale;
};
constexpr std::array<Resolution, 4> kResolutions = {{
    {"1280x720", 1.0, 1.0},
    {"1024x576", 0.8, 0.6},
    {"768x432", 0.6, 0.5},
    {"640x360", 0.5, 0.4},
}};

struct Distance {
  const char* key;
  double scale;
};
constexpr std::array<Distance, 5> kDistances = {{
    {"100", 1.0},
    {"90", 0.9},
    {"80", 0.8},
    {"70", 0.7},
    {"60", 0.6},
}};

std::filesystem::path g_dir;
std::string g_pack_dir;

bool HasPack(const std::string& dir) {
  std::error_code ec;
  return !dir.empty() && std::filesystem::exists(std::filesystem::path(dir) / "files.txt", ec);
}

Choices Current() {
  Choices choices;
  if (!REXCVAR_GET(nier_language_dir).empty()) {
    choices.language = kRussian;
  } else {
    for (int i = 0; i < kRussian; ++i) {
      if (kLanguages[i].id == REXCVAR_GET(user_language)) {
        choices.language = i;
      }
    }
  }
  const int32_t level = REXCVAR_GET(nier_resolution_level);
  if (level <= 0) {
    choices.resolution = kFullResolution;
  } else {
    const double scale = level == 1 ? REXCVAR_GET(nier_level1_scale) : REXCVAR_GET(nier_level2_scale);
    double best = 2.0;
    for (int i = 1; i < int(kResolutions.size()); ++i) {
      if (const double distance = std::abs(kResolutions[i].scale - scale); distance < best) {
        best = distance;
        choices.resolution = i;
      }
    }
  }
  choices.fsr = REXCVAR_GET(nier_fsr);
  double nearest = 2.0;
  for (int i = 0; i < int(kDistances.size()); ++i) {
    if (const double distance = std::abs(kDistances[i].scale - REXCVAR_GET(nier_npc_update_scale));
        distance < nearest) {
      nearest = distance;
      choices.character_distance = i;
    }
  }
  choices.dynamic_resolution = REXCVAR_GET(nier_dynamic_resolution);
  return choices;
}

void Apply(const Choices& choices) {
  if (choices.language == kRussian && !g_pack_dir.empty()) {
    REXCVAR_SET(nier_language_dir, g_pack_dir);
  } else {
    REXCVAR_SET(nier_language_dir, std::string());
  }
  REXCVAR_SET(user_language, kLanguages[choices.language].id);
  const Resolution& resolution = kResolutions[choices.resolution];
  if (choices.resolution == kFullResolution) {
    REXCVAR_SET(nier_resolution_level, 0);
  } else {
    REXCVAR_SET(nier_resolution_level, 1);
    REXCVAR_SET(nier_level1_scale, resolution.scale);
    REXCVAR_SET(nier_level2_scale, resolution.reduced_scale);
  }
  REXCVAR_SET(nier_dynamic_resolution, choices.dynamic_resolution && choices.resolution != kFullResolution);
  REXCVAR_SET(nier_fsr, choices.fsr);
  REXCVAR_SET(nier_npc_update_scale, kDistances[choices.character_distance].scale);
}

bool Load(Choices& choices) {
  std::ifstream file(g_dir / kFileName);
  if (!file) {
    return false;
  }
  for (std::string line; std::getline(file, line);) {
    const size_t split = line.find(" = ");
    if (split == std::string::npos) {
      continue;
    }
    const std::string_view key = std::string_view(line).substr(0, split);
    std::string_view value = std::string_view(line).substr(split + 3);
    if (!value.empty() && value.back() == '\r') {
      value.remove_suffix(1);
    }
    if (key == "language") {
      for (int i = 0; i < int(kLanguages.size()); ++i) {
        if (value == kLanguages[i].key) {
          choices.language = i;
        }
      }
    } else if (key == "resolution") {
      for (int i = 0; i < int(kResolutions.size()); ++i) {
        if (value == kResolutions[i].key) {
          choices.resolution = i;
        }
      }
    } else if (key == "fsr") {
      choices.fsr = value == "on";
    } else if (key == "dynamic_resolution") {
      choices.dynamic_resolution = value == "on";
    } else if (key == "character_distance") {
      for (int i = 0; i < int(kDistances.size()); ++i) {
        if (value == kDistances[i].key) {
          choices.character_distance = i;
        }
      }
    }
  }
  return true;
}

void Save(const Choices& choices) {
  std::ofstream file(g_dir / kFileName, std::ios::trunc);
  file << "language = " << kLanguages[choices.language].key << "\n"
       << "resolution = " << kResolutions[choices.resolution].key << "\n"
       << "fsr = " << (choices.fsr ? "on" : "off") << "\n"
       << "dynamic_resolution = " << (choices.dynamic_resolution ? "on" : "off") << "\n"
       << "character_distance = " << kDistances[choices.character_distance].key << "\n";
  REXLOG_INFO("[menu] saved {}", (g_dir / kFileName).string());
}

bool Pressed(std::initializer_list<ImGuiKey> keys) {
  for (const ImGuiKey key : keys) {
    if (ImGui::IsKeyPressed(key, true)) {
      return true;
    }
  }
  return false;
}

int Wrapped(int value, int count) {
  return (value % count + count) % count;
}

}  // namespace

void ApplySaved(const std::filesystem::path& dir) {
  g_dir = dir;
  const std::string configured = REXCVAR_GET(nier_language_dir);
  const std::string beside = (dir / "lang" / "ru").string();
  g_pack_dir = HasPack(configured) ? configured : HasPack(beside) ? beside : std::string();
  Choices choices = Current();
  if (Load(choices)) {
    Apply(choices);
  }
}

Dialog::Dialog(rex::ui::ImGuiDrawer* drawer, std::atomic<Dialog*>& slot)
    : ImGuiDialog(drawer), slot_(slot), choices_(Current()) {
  Choices saved = choices_;
  if (Load(saved)) {
    choices_ = saved;
  }
  slot_.store(this, std::memory_order_release);
}

void Dialog::RequestClose() {
  Close();
}

void Dialog::OnClose() {
  slot_.store(nullptr, std::memory_order_release);
}

void Dialog::OnDraw(ImGuiIO& io) {
  const int languages = g_pack_dir.empty() ? kRussian : int(kLanguages.size());
  const bool full = choices_.resolution == kFullResolution;
  const ImGuiKey confirm = io.ConfigNavSwapGamepadButtons ? ImGuiKey_GamepadFaceRight : ImGuiKey_GamepadFaceDown;
  const ImGuiKey cancel = io.ConfigNavSwapGamepadButtons ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight;

  if (Pressed({ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp, ImGuiKey_UpArrow})) {
    row_ = Wrapped(row_ - 1, kRows);
  }
  if (Pressed({ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown, ImGuiKey_DownArrow})) {
    row_ = Wrapped(row_ + 1, kRows);
  }
  int step = 0;
  if (Pressed({ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft, ImGuiKey_LeftArrow})) {
    step = -1;
  }
  if (Pressed({ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight, ImGuiKey_RightArrow})) {
    step = 1;
  }
  if (step != 0) {
    switch (row_) {
      case 0:
        choices_.language = Wrapped(choices_.language + step, languages);
        break;
      case 1:
        choices_.resolution = Wrapped(choices_.resolution + step, int(kResolutions.size()));
        break;
      case 2:
        choices_.fsr = !choices_.fsr;
        break;
      case 3:
        choices_.dynamic_resolution = !choices_.dynamic_resolution;
        break;
      default:
        choices_.character_distance = Wrapped(choices_.character_distance + step, int(kDistances.size()));
        break;
    }
  }

  const std::string distance = std::string(kDistances[choices_.character_distance].key) + " %";
  const std::array<const char*, kRows> labels = {"Language", "Scene resolution", "FSR upscaling", "Dynamic resolution",
                                                 "Character distance"};
  const std::array<const char*, kRows> values = {
      kLanguages[choices_.language].label,
      kResolutions[choices_.resolution].key,
      choices_.fsr ? "On" : "Off",
      full ? "Not at 1280x720" : choices_.dynamic_resolution ? "On" : "Off",
      distance.c_str(),
  };

  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                          ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(kWidth * kFontScale, 0.0f));
  if (!focused_) {
    ImGui::SetNextWindowFocus();
    focused_ = true;
  }
  ImGui::Begin("NieR settings", nullptr,
               ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                   ImGuiWindowFlags_NoSavedSettings);
  ImGui::SetWindowFontScale(kFontScale);
  for (int i = 0; i < kRows; ++i) {
    const bool selected = i == row_;
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(selected ? ImGuiCol_Text : ImGuiCol_TextDisabled));
    ImGui::TextUnformatted(selected ? ">" : " ");
    ImGui::SameLine(kLabelColumn * kFontScale);
    ImGui::TextUnformatted(labels[i]);
    ImGui::SameLine(kValueColumn * kFontScale);
    ImGui::Text("< %s >", values[i]);
    ImGui::PopStyleColor();
  }
  ImGui::Separator();
  ImGui::TextWrapped("Language and resolution apply at the next start.");
  ImGui::Separator();
  ImGui::TextUnformatted("Up/Down choose   Left/Right change   A save   B close");
  ImGui::End();

  if (Pressed({confirm, ImGuiKey_Enter})) {
    Save(choices_);
    REXCVAR_SET(nier_fsr, choices_.fsr);
    REXCVAR_SET(nier_npc_update_scale, kDistances[choices_.character_distance].scale);
    Close();
  } else if (Pressed({cancel, ImGuiKey_Escape})) {
    Close();
  }
}

}  // namespace nier::menu
