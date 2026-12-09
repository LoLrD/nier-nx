#pragma once

#include <filesystem>
#include <string_view>

namespace nier {

void InstallOptionsMenu(std::filesystem::path config_path);
void ReplaceVulkanSettings(const std::filesystem::path& path, std::string_view player_defaults);

}  // namespace nier
