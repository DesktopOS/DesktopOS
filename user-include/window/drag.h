#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace desktop::window {
// What dropping what a drag carries does, as bits of a set where a drag offers several: the actions
// Window.drag offers, those a target may choose among, and the one it chooses. A drag carries the
// same items, under the same bounds, as the clipboard (window/clipboard.h). See
// services/windows.md, Drag and drop.
inline constexpr uint8_t kDragNone = 0;
inline constexpr uint8_t kDragCopy = 1;
inline constexpr uint8_t kDragMove = 2;
inline constexpr uint8_t kDragLink = 4;
inline constexpr uint8_t kDragActions = kDragCopy | kDragMove | kDragLink;

// The actions a drag offering `offered` may end in while Shift and Control are as given: Control
// asks for a copy, Shift for a move and both for a link, and neither leaves the target to choose
// among all it offers. None when the source does not offer what the keys ask for.
constexpr uint8_t narrowDrag(uint8_t offered, bool shift, bool control) {
  offered &= kDragActions;
  if (shift && control) {
    return offered & kDragLink;
  }
  if (control) {
    return offered & kDragCopy;
  }
  if (shift) {
    return offered & kDragMove;
  }
  return offered;
}

// Whether `action` is exactly one action, as a target chooses.
constexpr bool singleDrag(uint8_t action) {
  return action == kDragCopy || action == kDragMove || action == kDragLink;
}

// The widest and tallest a drag's icon may be, in logical units.
inline constexpr uint32_t kMaximumDragIcon = 256;

// A file or folder a drag hands to the program whose window it is dropped on, which sees it from
// the drop for as long as it runs, as the dragging program sees it: to change where `write` asks
// and the dragging program may change it, and otherwise to read. See services/windows.md, Drag and
// drop.
struct DragFile {
  // An absolute path without `.` or `..`.
  std::string path;
  bool write = false;

  bool operator==(const DragFile &) const = default;
};

// The most files one drag hands over.
inline constexpr size_t kMaximumDragFiles = 64;

// How long, from the release, the place a drag that carried a window left (Event::placement) can
// be used: by Window::open for a new window or Window::place for an open one. See
// services/windows.md, Carrying a window.
inline constexpr uint64_t kPlacementMicroseconds = 5'000'000;
} // namespace desktop::window
