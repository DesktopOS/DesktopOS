#pragma once
#include <optional>
#include <string>
#include <ui/controls.h>
#include <utility>
#include <vector>
#include <window/window.h>

namespace desktop::ui {
// Window input and standard editing requests, with US physical-key text entry.
// Text composition needs a separate protocol.
class Export Input {
public:
  // Pass the most recently opened popup's trigger, retaining it after closure. A press that
  // dismisses that popup is consumed on its trigger so it cannot reopen on press or release.
  bool accept(Tree &tree, const window::Event &event, const Id &popupTrigger = {});
  // The owning input coroutine services clipboard work after each event. The answer reports
  // whether editing changed (copy returns false). No detached tasks are created. Keep this Input,
  // Tree and Window alive until the call completes or drains.
  bool clipboardPending() const { return clipboard_.has_value() || !copies_.empty(); }
  base::Async<bool> clipboard(Tree &tree, window::Window &window);

  // Writes text a control asked to have copied (Tree::takeCopy) at the next clipboard().
  void copy(std::string text);

  // What Super+O asked to be opened: the focused text field's selection, or all of it when nothing
  // is selected, which the owner sends to Open.plumb. Taken once. See services/open.md#plumbing.
  bool plumbPending() const { return plumb_.has_value(); }
  std::string takePlumb() { return std::exchange(plumb_, std::nullopt).value_or(std::string()); }

private:
  struct ClipboardRequest {
    Tree::Edit kind;
    TextTarget target;
  };
  std::optional<ClipboardRequest> clipboard_;
  std::vector<std::string> copies_;
  uint64_t clipboardGeneration_ = 0;
  std::optional<std::string> plumb_;
  uint64_t clickTime_ = 0;
  int32_t clickX_ = 0, clickY_ = 0;
  unsigned clicks_ = 0;
  Id clickField_;
  bool leftShift_ = false, rightShift_ = false;
  bool leftControl_ = false, rightControl_ = false, leftAlt_ = false, rightAlt_ = false;
};
} // namespace desktop::ui
