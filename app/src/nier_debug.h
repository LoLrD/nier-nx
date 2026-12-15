#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace nier {

struct DebugScene {
  std::string ru;
  std::string en;
  std::string map;
  std::vector<uint32_t> on;
  std::vector<uint32_t> off;
};

bool DebugOn();
const std::vector<DebugScene>& DebugScenes();
bool GameRunning();
void RequestJump(size_t scene);
bool HeroLifeHeld();
void SetHeroLifeHeld(bool held);
bool CopySaves(const std::filesystem::path& user_root, uint32_t title_id, std::string* copied_to);

int HevcOpenDecoders();
int HevcCloseDecoders();

}  // namespace nier
