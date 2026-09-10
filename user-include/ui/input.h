#pragma once
#include <ui/controls.h>
#include <window/window.h>

namespace desktop::ui {
// Temporary US physical-key adapter. Text composition is a separate future protocol.
class Input {
public:
  bool accept(Tree &tree, const window::Event &event);

private:
  bool leftShift_ = false, rightShift_ = false, caps_ = false;
  bool leftControl_ = false, rightControl_ = false, leftAlt_ = false, rightAlt_ = false;
};
} // namespace desktop::ui
