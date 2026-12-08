#pragma once

#include <cstdint>

namespace nier {

struct AchievementText {
  const char* label;
  const char* description;
  const char* locked;
};

const AchievementText* RussianAchievement(uint32_t id);

}  // namespace nier
