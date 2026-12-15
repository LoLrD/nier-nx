#pragma once

#include <chrono>
#include <functional>
#include <string>

#include <rex/ui/imgui_dialog.h>

struct ImGuiIO;

namespace rex {
class Runtime;
}  // namespace rex

namespace nier {

class DebugWindow : public rex::ui::ImGuiDialog {
 public:
  DebugWindow(rex::ui::ImGuiDrawer* drawer, std::function<rex::Runtime*()> runtime);
  ~DebugWindow() override;

  void Toggle();
  bool WantsFrame() const override { return state_ != State::kClosed; }

 protected:
  void OnDraw(ImGuiIO& io) override;

 private:
  enum class State { kClosed, kOpening, kOpen, kClosing };
  enum Row { kScene, kLife, kVideo, kRows };

  void Open();
  void BeginClose();
  void Act(int row, int dir);
  void Jump();
  void Refresh();

  std::function<rex::Runtime*()> runtime_;
  State state_ = State::kClosed;
  int row_ = kScene;
  size_t scene_ = 0;
  bool saves_copied_ = false;
  std::string status_;
  std::string lines_[3];
  std::chrono::steady_clock::time_point refreshed_{};
};

}  // namespace nier
