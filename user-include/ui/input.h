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

  // A drag over the window (library/ui/README.md#drag-and-drop): accept asks the tree what a drop
  // where the drag is would do, and the owning input coroutine then answers the compositor with
  // drag(), which also reads what a drop holds and gives it to the tree. Pending as clipboard work
  // is, and kept alive the same way. The answer reports whether the drop changed anything.
  bool dragPending() const { return answer_.has_value() || dropping_.has_value(); }
  base::Async<bool> drag(Tree &tree, window::Window &window);
  // Asks the tree again where the drag last was, as after a table scrolled under it, and whether
  // that changed how anything looks; an answer that changed is pending for drag().
  bool redrag(Tree &tree);

private:
  struct ClipboardRequest {
    Tree::Edit kind;
    TextTarget target;
  };
  std::optional<ClipboardRequest> clipboard_;
  std::vector<std::string> copies_;
  uint64_t clipboardGeneration_ = 0;
  std::optional<std::string> plumb_;
  // The drag over the window: what it offers, where it last was, the answer to send and the one
  // sent, and a drop whose items are still to be read.
  struct Dropping {
    float x = 0, y = 0;
    uint8_t action = 0;
  };
  bool dragOver(Tree &tree, float x, float y, bool entered);
  std::optional<DragOffer> offer_;
  float dragX_ = 0, dragY_ = 0;
  std::optional<uint8_t> answer_;
  uint8_t answered_ = 0;
  std::optional<Dropping> dropping_;
  uint64_t clickTime_ = 0;
  int32_t clickX_ = 0, clickY_ = 0;
  unsigned clicks_ = 0;
  Id clickField_;
  bool leftShift_ = false, rightShift_ = false;
  bool leftControl_ = false, rightControl_ = false, leftAlt_ = false, rightAlt_ = false;
};
} // namespace desktop::ui
