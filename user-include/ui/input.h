#pragma once
#include <ui/controls.h>
#include <window/window.h>

namespace desktop::ui {
// Temporary US physical-key adapter. Text composition is a separate future protocol.
class Input {
public:
  bool accept(Tree &tree, const window::Event &event);

private:
  uint64_t clickTime_ = 0;
  int32_t clickX_ = 0, clickY_ = 0;
  unsigned clicks_ = 0;
  Id clickField_;
  bool leftShift_ = false, rightShift_ = false, caps_ = false;
  bool leftControl_ = false, rightControl_ = false, leftAlt_ = false, rightAlt_ = false;
};
} // namespace desktop::ui
