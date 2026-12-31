/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thumbnails for the icon view
 *   Desktop Files
 **********************************************************/
#pragma once
#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"
#include "thumbnailstore.h"
#include <base/executor.h>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <ui/files/browser.h>
#include <ui/files/preview.h>
#include <ui/image.h>
#include <vector>

// Pictures of what the files in the icon view hold, made as they come into view and kept, here and
// on disk, for the next time. See apps/files/README.md#thumbnails.
namespace desktop::files {

// How large a thumbnail is on its longer side at most, in pixels: the largest icons at 200%.
inline constexpr uint32_t kThumbnail = 256;

// A picture no larger than that as the WebP file the store keeps, and one of those files as the
// picture it holds, or null for anything else. The files are the only ones this program decodes
// itself, and it wrote them.
std::string encodeThumbnail(const SkImage &picture);
sk_sp<SkImage> decodeThumbnail(std::string_view bytes);

// Finds each thumbnail wanted on disk, on a thread of its own, or has Previewer make it, a few at a
// time. Belongs to the executor's thread but for forget(); stop it before the executor drains.
class Thumbnails {
public:
  struct Options {
    // A thumbnail came that of() now answers.
    std::function<void()> changed;

    // The last of what was under way as this was stopped has ended.
    std::function<void()> idle;
  };

  Thumbnails(base::Executor &executor, std::string folder, Options options);
  ~Thumbnails();
  Thumbnails(const Thumbnails &) = delete;
  Thumbnails &operator=(const Thumbnails &) = delete;

  // An item's thumbnail, or null while there is none. For one changed since, the last there was.
  std::shared_ptr<const ui::Thumbnail> of(const ui::files::Item &item) const;

  // What is in view, in order, which is found and made in that order. What was wanted before and
  // is no longer is left, or stopped if it is being made.
  void want(const std::vector<const ui::files::Item *> &items);

  // The volumes whose thumbnails are kept on disk, by device number, with what identifies each.
  // Nothing is looked for until this is known.
  void keep(std::map<uint64_t, std::string> volumes);

  // The file at `path` is about to be deleted for good, and its thumbnail goes too. Any thread may
  // call it, before the file is gone.
  void forget(const std::string &path);

  void stop();
  bool busy() const { return making_ != 0; }

private:
  // A file as the folder's listing has it.
  struct Version {
    uint64_t size = 0, modified = 0;
    bool operator==(const Version &) const = default;
  };
  struct Wanted {
    std::string path;
    Version version;
    bool operator==(const Wanted &) const = default;
  };
  // What is in memory: a thumbnail, or null for a file that has none, and when it was last wanted.
  struct Held {
    Version version;
    std::shared_ptr<const ui::Thumbnail> thumbnail;
    size_t bytes = 0;
    uint64_t used = 0;
  };
  // What the disk has not got, and what it would be kept as, if it is to be.
  struct Missing {
    Version version;
    std::optional<ThumbnailStore::Key> key;
  };
  // One being made, in a helper of its own.
  struct Making {
    explicit Making(base::Executor &executor) : previewer(executor) {}
    ui::files::Previewer previewer;
    std::string path; // empty while none is
  };

  // Goes on to what can be looked for or made next.
  void next();
  void look(const Wanted &wanted);
  void looked(const Wanted &wanted, std::optional<ThumbnailStore::Key> key, sk_sp<SkImage> picture);
  base::Task make(Making &making, Wanted wanted, std::optional<ThumbnailStore::Key> key);
  void hold(const Wanted &wanted, sk_sp<SkImage> picture);
  bool wants(const std::string &path) const { return wantedPaths_.contains(path); }

  // Runs something on the thread, starting it with the first.
  void queue(std::function<void()> work);
  void run();
  // The key of the file at `path` as it is now, if its thumbnail is to be kept. On the thread.
  std::optional<ThumbnailStore::Key> keyOf(const std::string &path);

  base::Executor &executor_;
  Options options_;
  bool running_ = true, ready_ = false;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

  std::vector<Wanted> wanted_;
  std::set<std::string, std::less<>> wantedPaths_;
  std::map<std::string, Held, std::less<>> held_;
  size_t bytes_ = 0;
  uint64_t used_ = 0;
  std::set<std::string, std::less<>> looking_;
  std::map<std::string, Missing, std::less<>> missing_;
  std::vector<std::unique_ptr<Making>> makers_;
  unsigned making_ = 0;

  ThumbnailStore store_; // on the thread alone

  // Shared with the thread.
  std::mutex lock_;
  std::condition_variable waiting_;
  std::deque<std::function<void()>> work_;
  std::map<uint64_t, std::string> kept_;
  bool stopping_ = false;
  std::thread thread_;
};
} // namespace desktop::files
