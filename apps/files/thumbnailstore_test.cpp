/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include "thumbnailstore.h"

#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <sys/file.h>
#include <unistd.h>

// The thumbnails Files keeps: what finds one again and what does not, how one is dropped with its
// file, and what trimming leaves.
namespace {
using desktop::files::ThumbnailStore;
namespace fs = std::filesystem;

int failures = 0;
void check(bool ok, const char *what) {
  if (!ok) {
    ++failures;
    std::printf("%s\n", what);
  }
}

constexpr time_t kNow = 1800000000, kDay = 24 * 60 * 60;
constexpr uint64_t kMegabyte = 1 << 20;

size_t held(const std::string &folder) {
  size_t count = 0;
  for (const auto &entry : fs::recursive_directory_iterator(folder)) {
    count += entry.is_regular_file() && entry.path().extension() == ".webp";
  }
  return count;
}
} // namespace

int main() {
  std::string folder = (fs::temp_directory_path() / "desktop-thumbnails-XXXXXX").string();
  if (!mkdtemp(folder.data())) {
    std::printf("No folder to test in.\n");
    return 1;
  }
  folder += "/Thumbnails";
  ThumbnailStore::Room room{100ull << 30, 50ull << 30};
  ThumbnailStore store(folder, [&] { return room; });
  const ThumbnailStore::Key key{"desktopfs:one", 42, 1000, kNow - 50};

  check(!store.read(key, kNow), "one was found before any was kept");
  check(store.write(key, "first", kNow) && store.read(key, kNow) == "first", "one was not kept");
  auto other = key;
  other.volume = "desktopfs:two";
  auto edited = key;
  edited.modified = kNow;
  check(!store.read(other, kNow) && !store.read(edited, kNow),
        "one was found for a file on another volume, or since edited");
  check(store.write(edited, "second", kNow) && !store.read(key, kNow) && held(folder) == 1,
        "the one made before an edit was left");
  auto longer = key;
  longer.file = 421;
  check(store.write(longer, "another", kNow), "another was not kept");
  store.forget(key.volume, key.file);
  check(!store.read(edited, kNow) && store.read(longer, kNow) == "another",
        "forgetting a file's did not drop only its own");

  // Shown within a month they stay, and what is shown is counted from then.
  auto shown = key;
  shown.file = 7;
  check(store.write(shown, "shown", kNow), "one to show was not kept");
  check(store.read(shown, kNow + 20 * kDay).has_value() && store.trim(kNow + 40 * kDay) &&
            store.read(shown, kNow + 40 * kDay) && !store.read(longer, kNow + 40 * kDay),
        "trimming did not drop only what had not been shown for a month");

  // Over the limit, which is a hundredth of a small volume, the longest unseen go.
  room = {400 * kMegabyte, 200 * kMegabyte};
  const std::string large(kMegabyte / 2, 'x');
  for (uint64_t file = 100; file < 110; ++file) {
    check(store.write({"desktopfs:one", file, 1, 1}, large,
                      kNow + 41 * kDay + static_cast<time_t>(file)),
          "one of many was not kept");
  }
  check(store.trim(kNow + 41 * kDay + 200) && held(folder) == 6 &&
            !store.read({"desktopfs:one", 103, 1, 1}, kNow + 41 * kDay) &&
            store.read({"desktopfs:one", 104, 1, 1}, kNow + 41 * kDay),
        "trimming did not leave the last shown within three quarters of the limit");

  // One window at a time.
  auto lock = ::open((folder + "/.lock").c_str(), O_RDWR);
  check(lock >= 0 && ::flock(lock, LOCK_EX) == 0 && !store.trim(kNow),
        "two trimmed at the same time");
  ::close(lock);
  check(store.trim(kNow + 41 * kDay), "trimming waits after another is done");

  room.free = 19 * kMegabyte;
  check(!store.write(key, "full", kNow) && !store.read(key, kNow), "one was kept on a full volume");

  fs::remove_all(fs::path(folder).parent_path());
  if (failures == 0) {
    std::printf("Thumbnails are kept as expected.\n");
  }
  return failures ? 1 : 0;
}
