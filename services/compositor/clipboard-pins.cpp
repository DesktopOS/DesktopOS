/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pinned copies, kept on the user volume
 *   Desktop Core Program
 **********************************************************/
#include "clipboard-pins.h"
#include <base/log.h>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <random>
#include <settings/state.h>
#include <sys/stat.h>
#include <unistd.h>

namespace desktop::compositor {
namespace {

// Each of these runs on the worker.

std::string writeCopy(const Clip &clip) {
  auto folder = ClipboardPins::directory();
  for (auto at = folder.find('/', 1); at != std::string::npos; at = folder.find('/', at + 1)) {
    (void)::mkdir(folder.substr(0, at).c_str(), 0700);
  }
  (void)::mkdir(folder.c_str(), 0700);
  std::random_device random;
  char name[17] = {};
  std::snprintf(name, sizeof(name), "%08x%08x", random(), random());
  auto path = folder + "/" + name;
  auto partial = folder + "/." + name;
  auto descriptor = ::open(partial.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (descriptor < 0) {
    base::logWarning("A pinned copy could not be kept (errno %d).", errno);
    return {};
  }
  auto written = false;
  (void)clip.view([&](std::string_view bytes) {
    while (!bytes.empty()) {
      auto wrote = ::write(descriptor, bytes.data(), bytes.size());
      if (wrote <= 0) {
        if (wrote < 0 && errno == EINTR) {
          continue;
        }
        return;
      }
      bytes.remove_prefix(static_cast<size_t>(wrote));
    }
    written = true;
  });
  written = (::close(descriptor) == 0) && written;
  if (!written || ::rename(partial.c_str(), path.c_str()) != 0) {
    base::logWarning("A pinned copy could not be kept (errno %d).", errno);
    (void)::unlink(partial.c_str());
    return {};
  }
  return name;
}

std::shared_ptr<const Clip> readCopy(const PinnedCopy &copy) {
  if (!pinned::fileName(copy.file)) {
    return nullptr;
  }
  auto path = ClipboardPins::directory() + "/" + copy.file;
  auto descriptor = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (descriptor < 0) {
    base::logWarning("A pinned copy could not be read (errno %d).", errno);
    return nullptr;
  }
  struct stat status = {};
  std::shared_ptr<const Clip> clip;
  if (::fstat(descriptor, &status) == 0 && S_ISREG(status.st_mode) &&
      static_cast<uint64_t>(status.st_size) == copy.bytes()) {
    std::vector<Clip::Format> formats;
    for (const auto &[name, size] : copy.formats) {
      formats.push_back({name, 0, size});
    }
    clip = Clip::make(
        std::move(formats),
        [&](uint8_t *into) {
          auto left = copy.bytes();
          while (left) {
            auto got = ::read(descriptor, into, left);
            if (got <= 0) {
              if (got < 0 && errno == EINTR) {
                continue;
              }
              return false;
            }
            into += got;
            left -= static_cast<uint64_t>(got);
          }
          return true;
        },
        nullptr);
  }
  ::close(descriptor);
  if (!clip) {
    base::logWarning("The pinned copy %s is missing or damaged.", copy.file.c_str());
  }
  return clip;
}
} // namespace

ClipboardPins::ClipboardPins(base::Executor &executor, base::Worker &files,
                             std::function<void(std::vector<PinnedCopy>)> restore)
    : executor_(executor), files_(files), restore_(std::move(restore)) {
  // The namespace publishes /User once the user volume attaches, which can be after the compositor
  // starts. Following it calls back at the start and when it appears.
  user_ = std::make_unique<vfs::PathWatch>(executor_, "/User", [this] { load(); });
}

ClipboardPins::~ClipboardPins() = default;

std::string ClipboardPins::indexPath() {
  return settings::state::file("Compositor", "Clipboard.json");
}

std::string ClipboardPins::directory() { return settings::state::file("Compositor", "Clipboard"); }

void ClipboardPins::load() {
  struct stat user = {};
  if (loading_ || loaded_ || ::stat("/User", &user) != 0 || !S_ISDIR(user.st_mode)) {
    return;
  }
  loading_ = true;
  executor_.spawn(readIndex());
}

base::Task ClipboardPins::readIndex() {
  struct Index {
    std::vector<PinnedCopy> copies;
    bool found = false;
  };
  auto index = co_await files_.run([] {
    Index index;
    settings::Value saved;
    settings::Diagnostic error;
    bool missing = false;
    if (!settings::state::read(indexPath(), saved, missing, error)) {
      if (!missing) {
        base::logWarning("The pinned copies could not be read (%s).", error.format().c_str());
      }
      return index;
    }
    std::string why;
    index.copies = parsePinned(saved, why);
    index.found = true;
    if (!why.empty()) {
      base::logWarning("Some pinned copies were left out: %s.", why.c_str());
    }
    return index;
  });
  loaded_ = true;
  if (index.found) {
    restore_(std::move(index.copies));
  }
}

base::Async<std::string> ClipboardPins::write(std::shared_ptr<const Clip> clip) {
  if (!loaded_ || !clip) {
    co_return std::string();
  }
  co_return co_await files_.run([clip] { return writeCopy(*clip); });
}

base::Async<std::shared_ptr<const Clip>> ClipboardPins::read(PinnedCopy copy) const {
  co_return co_await files_.run([copy] { return readCopy(copy); });
}

base::Async<bool> ClipboardPins::remove(std::string file) {
  if (!loaded_ || !pinned::fileName(file)) {
    co_return false;
  }
  co_return co_await files_.run([file] { (void)::unlink((directory() + "/" + file).c_str()); });
}

base::Async<bool> ClipboardPins::save(std::vector<PinnedCopy> copies) {
  if (!loaded_) {
    co_return false;
  }
  co_return co_await files_.run([copies] {
    settings::Diagnostic error;
    if (!settings::state::write(indexPath(), formatPinned(copies), error)) {
      base::logWarning("The pinned copies could not be saved: %s.", error.format().c_str());
    }
  });
}
} // namespace desktop::compositor
