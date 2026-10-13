#include <cmath>
#include <ctime>
#include <keyboard.capnp.h>
#include <pointer.capnp.h>
#include <ui/input.h>
#include <utility>

namespace desktop::ui {
bool Input::accept(Tree &tree, const window::Event &event, const Id &popupTrigger) {
  if (event.kind == window::Input::kReset || event.kind == window::Input::kUnfocused ||
      event.kind == window::Input::kFocused) {
    // Losing the focus or the input ends clipboard work. Regaining the focus does not: a window
    // host's overlay popup hands it back just after its menu asks for an edit, and the host passes
    // on no loss while the popup has it.
    if (event.kind != window::Input::kFocused) {
      ++clipboardGeneration_;
      clipboard_.reset();
    }
    clicks_ = 0;
    leftShift_ = rightShift_ = caps_ = false;
    leftControl_ = rightControl_ = leftAlt_ = rightAlt_ = false;
    tree.focusWindow(event.kind == window::Input::kFocused);
    // A held press ends with the window's focus, and with lost input, which may have held its
    // release.
    if (event.kind != window::Input::kFocused) {
      tree.cancel();
    }
    if (event.kind == window::Input::kReset) {
      tree.unhover();
    }
    return true;
  }
  if (event.kind == window::Input::kCopy || event.kind == window::Input::kCut ||
      event.kind == window::Input::kPaste) {
    auto target = tree.textTarget();
    if (clipboard_ || !target ||
        (event.kind != window::Input::kPaste && target->selected().empty())) {
      return false;
    }
    auto kind = event.kind == window::Input::kCopy  ? Clipboard::Copy
                : event.kind == window::Input::kCut ? Clipboard::Cut
                                                    : Clipboard::Paste;
    clipboard_ = ClipboardRequest{kind, std::move(*target)};
    return false;
  }
  // A crossing repaints and a report inside the same control does not, which is what the answer
  // from hover() says. Window focus is left alone: the pointer is over what it is over whether or
  // not this window is the one being typed at.
  if (event.kind == window::Input::kMotion || event.kind == window::Input::kEnter) {
    if (std::abs(event.x - clickX_) > 4 || std::abs(event.y - clickY_) > 4) {
      clicks_ = 0;
    }
    return tree.hover(event.x, event.y);
  }
  if (event.kind == window::Input::kLeave) {
    return tree.unhover();
  }
  // The right button is a secondary press, as for a text field's context menu. It ends a run of
  // left clicks.
  if (event.kind == window::Input::kButton &&
      event.button == static_cast<uint16_t>(::Button::RIGHT)) {
    clicks_ = 0;
    return event.buttonAction == static_cast<uint8_t>(::ButtonAction::PRESS) &&
           tree.context(static_cast<float>(event.x), static_cast<float>(event.y));
  }
  if (event.kind == window::Input::kButton &&
      event.button == static_cast<uint16_t>(::Button::LEFT)) {
    if (event.buttonAction == static_cast<uint8_t>(::ButtonAction::PRESS)) {
      if (event.dismissedPopup && !popupTrigger.empty()) {
        if (const auto *trigger = tree.find(popupTrigger);
            trigger && trigger->bounds.contains(event.x, event.y)) {
          clicks_ = 0;
          tree.cancel();
          return true;
        }
      }
      timespec time{};
      bool timed = clock_gettime(CLOCK_MONOTONIC, &time) == 0;
      uint64_t now = uint64_t(time.tv_sec) * 1000000 + time.tv_nsec / 1000;
      bool adjacent = !leftShift_ && !rightShift_ && timed && clicks_ && now >= clickTime_ &&
                      now - clickTime_ <= 500000 && std::abs(event.x - clickX_) <= 4 &&
                      std::abs(event.y - clickY_) <= 4 && tree.focus() == clickField_;
      clicks_ = adjacent ? clicks_ % 3 + 1 : 1;
      clickTime_ = now;
      clickX_ = event.x;
      clickY_ = event.y;
      bool changed = tree.press(event.x, event.y, leftShift_ || rightShift_, clicks_);
      clickField_ = tree.focus();
      return changed;
    }
    if (event.buttonAction == static_cast<uint8_t>(::ButtonAction::RELEASE)) {
      return tree.release(event.x, event.y);
    }
  }
  // Scrolling arrives in 120ths of a detent; see window.capnp.
  if (event.kind == window::Input::kScroll) {
    return tree.wheel(event.x, event.y, -float(event.scrollVertical) * kWheelDetent / 120);
  }
  if (event.kind != window::Input::kKey) {
    return false;
  }
  bool press = event.keyAction != static_cast<uint8_t>(::KeyAction::RELEASE);
  bool repeat = event.keyAction == static_cast<uint8_t>(::KeyAction::REPEAT);
  auto physical = static_cast<::Key>(event.key);
  if (physical == ::Key::KP_ENTER) {
    physical = ::Key::ENTER;
  }
  switch (physical) {
  case ::Key::LEFT_SHIFT:
    leftShift_ = press;
    return false;
  case ::Key::RIGHT_SHIFT:
    rightShift_ = press;
    return false;
  case ::Key::LEFT_CONTROL:
    leftControl_ = press;
    return false;
  case ::Key::RIGHT_CONTROL:
    rightControl_ = press;
    return false;
  case ::Key::LEFT_ALT:
    leftAlt_ = press;
    return false;
  case ::Key::RIGHT_ALT:
    rightAlt_ = press;
    return false;
  case ::Key::CAPS_LOCK:
    if (press && !repeat) {
      caps_ = !caps_;
    }
    return false;
  default:
    break;
  }
  // Space acts on its release, so its release is the one key-up the tree hears.
  if (physical == ::Key::SPACE && !press) {
    return tree.keyUp(Key::Space);
  }
  if (!press || leftAlt_ || rightAlt_) {
    return false;
  }
  clicks_ = 0;
  bool shift = leftShift_ || rightShift_;
  bool control = leftControl_ || rightControl_;
  auto key = [&](Key value) { return tree.key(value, shift, repeat, control); };
  if (control) {
    switch (physical) {
    case ::Key::A:
      return key(Key::SelectAll);
    case ::Key::Z:
      return key(shift ? Key::Redo : Key::Undo);
    case ::Key::Y:
      return key(Key::Redo);
    case ::Key::LEFT:
      return key(Key::Left);
    case ::Key::RIGHT:
      return key(Key::Right);
    case ::Key::HOME:
      return key(Key::Home);
    case ::Key::END:
      return key(Key::End);
    case ::Key::BACKSPACE:
      return key(Key::Backspace);
    case ::Key::DELETE:
      return key(Key::Delete);
    default:
      return false;
    }
  }
  switch (physical) {
  case ::Key::TAB:
    return key(Key::Tab);
  case ::Key::ENTER:
    return key(Key::Enter);
  case ::Key::BACKSPACE:
    return key(Key::Backspace);
  case ::Key::DELETE:
    return key(Key::Delete);
  case ::Key::LEFT:
    return key(Key::Left);
  case ::Key::RIGHT:
    return key(Key::Right);
  case ::Key::HOME:
    return key(Key::Home);
  case ::Key::END:
    return key(Key::End);
  case ::Key::UP:
    return key(Key::Up);
  case ::Key::DOWN:
    return key(Key::Down);
  case ::Key::PAGE_UP:
    return key(Key::PageUp);
  case ::Key::PAGE_DOWN:
    return key(Key::PageDown);
  case ::Key::ESCAPE:
    return key(Key::Escape);
  case ::Key::SPACE:
    if (key(Key::Space)) {
      return true;
    }
    return tree.text(" ");
  default:
    break;
  }
  char character = 0;
  if (physical >= ::Key::A && physical <= ::Key::Z) {
    character = (shift != caps_ ? 'A' : 'a') + event.key - static_cast<uint16_t>(::Key::A);
  } else if (physical >= ::Key::DIGIT0 && physical <= ::Key::DIGIT9) {
    auto index = event.key - static_cast<uint16_t>(::Key::DIGIT0);
    character = shift ? ")!@#$%^&*("[index] : '0' + index;
  } else if (physical >= ::Key::GRAVE && physical <= ::Key::SLASH) {
    auto index = event.key - static_cast<uint16_t>(::Key::GRAVE);
    character = shift ? "~_+{}|:\"<>?"[index] : "`-=[]\\;',./"[index];
  } else if (physical >= ::Key::KP_DIVIDE && physical <= ::Key::KP_EQUAL) {
    // The keypad types as Num Lock does when on, which nothing tracks; Shift does not change it.
    // Its Enter, between + and 0, became Enter above.
    character = "/*-+_0123456789.="[event.key - static_cast<uint16_t>(::Key::KP_DIVIDE)];
  }
  return character && tree.text(std::string(1, character));
}
base::Async<bool> Input::clipboard(Tree &tree, window::Window &window) {
  auto generation = clipboardGeneration_;
  auto pending = std::exchange(clipboard_, {});
  if (!pending) {
    co_return false;
  }
  if (pending->kind != Clipboard::Paste) {
    bool copied = co_await window.writeClipboard(pending->target.selected());
    bool removed = copied && generation == clipboardGeneration_ &&
                   pending->kind == Clipboard::Cut && tree.replace(pending->target, {});
    co_return removed;
  }
  std::string text;
  if (!co_await window.readClipboard(text) || generation != clipboardGeneration_) {
    co_return false;
  }
  // A single-line field takes the first line and treats tabs as spaces. Unsupported bytes or
  // a value above the field limit reject the entire insertion in Tree::replace.
  auto end = text.find_first_of("\r\n");
  if (end != std::string::npos) {
    text.resize(end);
  }
  std::replace(text.begin(), text.end(), '\t', ' ');
  co_return !text.empty() && tree.replace(pending->target, std::move(text));
}
} // namespace desktop::ui
