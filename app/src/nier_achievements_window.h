#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include <rex/ui/imgui_dialog.h>

struct ImFontAtlas;
struct ImGuiIO;

namespace rex {
class Runtime;
namespace system {
class AchievementManager;
}  // namespace system
namespace ui {
class AchievementIconCache;
class ImmediateDrawer;
}  // namespace ui
}  // namespace rex

namespace nier {

void AddAchievementsFonts(ImFontAtlas* atlas);

class AchievementsWindow : public rex::ui::ImGuiDialog {
 public:
  AchievementsWindow(rex::ui::ImGuiDrawer* drawer, std::function<rex::Runtime*()> runtime,
                     std::function<rex::ui::ImmediateDrawer*()> immediate_drawer);
  ~AchievementsWindow() override;

  void Toggle();
  bool WantsFrame() const override { return state_ != State::kClosed; }

 protected:
  void OnDraw(ImGuiIO& io) override;

 private:
  enum class State { kClosed, kOpening, kOpen, kClosing };

  void Open();
  void BeginClose();
  bool AnyButtonDown() const;
  rex::system::AchievementManager* Achievements() const;
  void DrawList(float height);

  std::function<rex::Runtime*()> runtime_;
  std::function<rex::ui::ImmediateDrawer*()> immediate_drawer_;
  std::unique_ptr<rex::ui::AchievementIconCache> icons_;
  State state_ = State::kClosed;
  int row_ = 0;
  bool scroll_to_row_ = false;
};

}  // namespace nier
