/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thumbnails kept on disk
 *   Desktop Files
 **********************************************************/
#include "thumbnailstore.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sys/file.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <utility>
#include <vector>

namespace desktop::files {
namespace {
namespace fs = std::filesystem;

constexpr std::string_view kExtension = ".webp";

// How a thumbnail begins to be written, under a name of its own.
constexpr std::string_view kUnfinished = ".new-";

// What a small file takes of the volume at least.
constexpr uint64_t kBlock = 4096;

// The volume's identity as a name holds it (FNV-1a).
uint64_t hashed(std::string_view text) {
  uint64_t hash = 0xcbf29ce484222325;
  for (unsigned char byte : text) {
    hash = (hash ^ byte) * 0x100000001b3;
  }
  return hash;
}

std::string hexadecimal(uint64_t value, int digits) {
  std::array<char, 20> text = {};
  std::snprintf(text.data(), text.size(), "%0*llx", digits, static_cast<unsigned long long>(value));
  return text.data();
}

bool touch(const std::string &path, time_t now) {
  std::array<timespec, 2> times = {};
  times[0].tv_sec = times[1].tv_sec = now;
  return ::utimensat(AT_FDCWD, path.c_str(), times.data(), 0) == 0;
}

// The names in a folder, whole before any is removed.
std::vector<std::string> namesIn(const std::string &folder) {
  std::vector<std::string> names;
  std::error_code error;
  for (fs::directory_iterator next(folder, error), end; !error && next != end;
       next.increment(error)) {
    names.push_back(next->path().filename().string());
  }
  return names;
}
} // namespace

ThumbnailStore::ThumbnailStore(std::string folder, std::function<Room()> room)
    : folder_(std::move(folder)), room_(std::move(room)) {
  if (!room_) {
    room_ = [this] {
      std::error_code error;
      auto space = fs::space(folder_, error);
      return error ? Room{} : Room{space.capacity, space.available};
    };
  }
}

ThumbnailStore::Place ThumbnailStore::placeOf(const std::string &volume, uint64_t file) const {
  auto identity = hashed(volume);
  // Spread among 256 folders, so that none is long to look through.
  return {folder_ + "/" + hexadecimal((identity ^ file) & 0xff, 2),
          hexadecimal(identity, 16) + "-" + hexadecimal(file, 1) + "-"};
}

std::string ThumbnailStore::name(const Key &key) {
  return hexadecimal(key.size, 1) + "-" + hexadecimal(key.modified, 1) + std::string(kExtension);
}

uint64_t ThumbnailStore::limit() const {
  auto size = room_().size;
  return size ? std::min(kMost, size / 100) : kMost;
}

std::optional<std::string> ThumbnailStore::read(const Key &key, time_t now) {
  auto place = placeOf(key.volume, key.file);
  auto path = place.folder + "/" + place.prefix + name(key);
  struct stat about = {};
  if (::stat(path.c_str(), &about) != 0) {
    return std::nullopt;
  }
  std::ifstream in(path, std::ios::binary);
  std::string bytes(std::istreambuf_iterator<char>(in), {});
  if (!in || bytes.empty()) {
    return std::nullopt;
  }
  if (now - about.st_mtime >= kRenewed) {
    (void)touch(path, now);
  }
  return bytes;
}

bool ThumbnailStore::write(const Key &key, std::string_view bytes, time_t now) {
  auto place = placeOf(key.volume, key.file);
  std::error_code error;
  fs::create_directories(place.folder, error);
  auto room = room_();
  if (error || room.free < room.size / 20) {
    return false;
  }
  for (const auto &there : namesIn(place.folder)) {
    if (there.starts_with(place.prefix)) {
      fs::remove(place.folder + "/" + there, error);
    }
  }
  // Written whole before it has its name, which another window may be looking for.
  auto unfinished = place.folder + "/" + std::string(kUnfinished) + std::to_string(::getpid());
  bool written = false;
  {
    std::ofstream out(unfinished, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    written = out.good();
  }
  if (written) {
    fs::rename(unfinished, place.folder + "/" + place.prefix + name(key), error);
    written = !error && touch(place.folder + "/" + place.prefix + name(key), now);
  }
  if (!written) {
    fs::remove(unfinished, error);
    return false;
  }
  added_ += bytes.size();
  if (added_ >= kAdded || now / kRenewed != trimmed_ / kRenewed) {
    trim(now);
  }
  return true;
}

void ThumbnailStore::forget(const std::string &volume, uint64_t file) {
  auto place = placeOf(volume, file);
  std::error_code error;
  for (const auto &there : namesIn(place.folder)) {
    if (there.starts_with(place.prefix)) {
      fs::remove(place.folder + "/" + there, error);
    }
  }
}

bool ThumbnailStore::trim(time_t now) {
  added_ = 0;
  trimmed_ = now;
  auto lock = ::open((folder_ + "/.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
  if (lock < 0 || ::flock(lock, LOCK_EX | LOCK_NB) != 0) {
    if (lock >= 0) {
      ::close(lock);
    }
    return false;
  }
  struct Kept {
    std::string path;
    uint64_t bytes = 0;
    time_t shown = 0;
  };
  std::vector<Kept> kept;
  uint64_t total = 0;
  std::error_code error;
  for (const auto &folder : namesIn(folder_)) {
    for (const auto &there : namesIn(folder_ + "/" + folder)) {
      auto path = folder_ + "/" + folder + "/" + there;
      struct stat about = {};
      if (::stat(path.c_str(), &about) != 0) {
        continue;
      }
      // One begun and never finished goes too, once its window has had a while to finish it.
      bool unfinished = there.starts_with(kUnfinished);
      if (now - about.st_mtime > (unfinished ? kRenewed : kKept)) {
        fs::remove(path, error);
      } else if (!unfinished) {
        auto bytes = (static_cast<uint64_t>(about.st_size) + kBlock - 1) / kBlock * kBlock;
        total += bytes;
        kept.push_back({std::move(path), bytes, about.st_mtime});
      }
    }
  }
  if (auto most = limit(); total > most) {
    std::ranges::sort(kept, {}, &Kept::shown);
    for (const auto &each : kept) {
      if (total <= most / 4 * 3) {
        break;
      }
      if (fs::remove(each.path, error)) {
        total -= each.bytes;
      }
    }
  }
  ::close(lock);
  return true;
}
} // namespace desktop::files
