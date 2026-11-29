#pragma once

#include <atomic>
#include <filesystem>
#include <string>

#include <rex/ui/imgui_dialog.h>

namespace nier::menu {

struct Choices {
  int language = 0;
  int resolution = 3;
  bool fsr = true;
  bool dynamic_resolution = false;
  int character_distance = 2;
};

void ApplySaved(const std::filesystem::path& dir);

class Dialog : public rex::ui::ImGuiDialog {
 public:
  Dialog(rex::ui::ImGuiDrawer* drawer, std::atomic<Dialog*>& slot);
  void RequestClose();

 protected:
  void OnDraw(ImGuiIO& io) override;
  void OnClose() override;

 private:
  std::atomic<Dialog*>& slot_;
  Choices choices_;
  int row_ = 0;
  bool focused_ = false;
};

}  // namespace nier::menu
