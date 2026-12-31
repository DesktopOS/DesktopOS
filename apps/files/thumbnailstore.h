/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thumbnails kept on disk
 *   Desktop Files
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

// The thumbnails every window has made, each a small file named for the file it is of, in a folder
// kept to a limit. Reads and writes files alone, so the build machine tests it. See
// apps/files/README.md#thumbnails.
namespace desktop::files {

class ThumbnailStore {
public:
  // What a thumbnail is of: a file, by its volume's identity and its number there, as it was when
  // it was so long and modified then. A file renamed keeps its thumbnail, and one edited does not.
  struct Key {
    std::string volume;
    uint64_t file = 0;
    uint64_t size = 0;
    uint64_t modified = 0;
    bool operator==(const Key &) const = default;
  };

  // The volume the folder is on, in bytes.
  struct Room {
    uint64_t size = 0, free = 0;
  };

  // The most it holds, or a hundredth of the volume where that is less; how long a thumbnail is
  // kept that is not shown; how much one window adds before it looks at the limit again; and how
  // long after a thumbnail was last shown showing it is written down again.
  static constexpr uint64_t kMost = 256ull << 20;
  static constexpr time_t kKept = 30 * 24 * 60 * 60;
  static constexpr uint64_t kAdded = 16ull << 20;
  static constexpr time_t kRenewed = 24 * 60 * 60;

  // `room` measures the folder's volume, by default by asking the file system.
  explicit ThumbnailStore(std::string folder, std::function<Room()> room = {});

  // A thumbnail's bytes, saying it was shown, or nothing where there is none.
  std::optional<std::string> read(const Key &key, time_t now);

  // Keeps a thumbnail, in place of any made of the file before. Nothing is kept while less than a
  // twentieth of the volume is free. The first each day, and one every kAdded, trims.
  bool write(const Key &key, std::string_view bytes, time_t now);

  // Drops every thumbnail of a file.
  void forget(const std::string &volume, uint64_t file);

  // Drops what has not been shown for kKept, and then, over the limit, what was shown longest ago
  // until three quarters of it are left. False when another window is doing it.
  bool trim(time_t now);

private:
  // The folder within the folder a file's thumbnails are in, and how their names begin.
  struct Place {
    std::string folder, prefix;
  };
  Place placeOf(const std::string &volume, uint64_t file) const;
  static std::string name(const Key &key);
  uint64_t limit() const;

  std::string folder_;
  std::function<Room()> room_;
  uint64_t added_ = 0;
  time_t trimmed_ = 0;
};
} // namespace desktop::files
