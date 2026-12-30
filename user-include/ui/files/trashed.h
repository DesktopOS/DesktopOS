#pragma once
#include <cstdint>
#include <string>

namespace desktop::ui::files {

// Something in a Trash: where it is there, where it was, and when it was deleted, in Unix seconds.
// Separate from trash.h so the build machine's tests can have it.
struct Trashed {
  std::string held;
  std::string from;
  uint64_t deleted = 0;
  bool folder = false;
  uint64_t size = 0; // bytes; nothing for a folder
};
} // namespace desktop::ui::files
