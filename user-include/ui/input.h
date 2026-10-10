#pragma once
#include <ui/controls.h>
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
  bool clipboardPending() const { return clipboard_.has_value(); }
  base::Async<bool> clipboard(Tree &tree, window::Window &window);

private:
  enum class Clipboard { Copy, Cut, Paste };
  struct ClipboardRequest {
    Clipboard kind;
    TextTarget target;
  };
  std::optional<ClipboardRequest> clipboard_;
  uint64_t clipboardGeneration_ = 0;
  uint64_t clickTime_ = 0;
  int32_t clickX_ = 0, clickY_ = 0;
  unsigned clicks_ = 0;
  Id clickField_;
  bool leftShift_ = false, rightShift_ = false, caps_ = false;
  bool leftControl_ = false, rightControl_ = false, leftAlt_ = false, rightAlt_ = false;
};
} // namespace desktop::ui
