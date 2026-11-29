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

ClipboardPins::ClipboardPins(base::Executor &executor,
                             std::function<void(std::vector<PinnedCopy>)> restore)
    : executor_(executor), restore_(std::move(restore)) {
  // /User is a link the namespace publishes once the user volume attaches, which can be after the
  // compositor starts. Following it calls back at the start and when it appears.
  user_ = std::make_unique<vfs::PathWatch>(executor_, "/User", [this] { load(); });
}

ClipboardPins::~ClipboardPins() = default;

std::string ClipboardPins::indexPath() {
  return settings::state::file("Compositor", "Clipboard.json");
}

std::string ClipboardPins::directory() { return settings::state::file("Compositor", "Clipboard"); }

void ClipboardPins::load() {
  struct stat user = {};
  if (loaded_ || ::stat("/User", &user) != 0 || !S_ISDIR(user.st_mode)) {
    return;
  }
  loaded_ = true;
  settings::Value saved;
  settings::Diagnostic error;
  bool missing = false;
  if (!settings::state::read(indexPath(), saved, missing, error)) {
    if (!missing) {
      base::logWarning("The pinned copies could not be read (%s).", error.format().c_str());
    }
    return;
  }
  std::string why;
  auto copies = parsePinned(saved, why);
  if (!why.empty()) {
    base::logWarning("Some pinned copies were left out: %s.", why.c_str());
  }
  restore_(std::move(copies));
}

std::string ClipboardPins::write(const Clip &clip) {
  if (!loaded_) {
    return {};
  }
  auto folder = directory();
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

std::shared_ptr<const Clip> ClipboardPins::read(const PinnedCopy &copy) const {
  if (!pinned::fileName(copy.file)) {
    return nullptr;
  }
  auto path = directory() + "/" + copy.file;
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

void ClipboardPins::remove(const std::string &file) {
  if (loaded_ && pinned::fileName(file)) {
    (void)::unlink((directory() + "/" + file).c_str());
  }
}

void ClipboardPins::save(const std::vector<PinnedCopy> &copies) {
  if (!loaded_) {
    return;
  }
  settings::Diagnostic error;
  if (!settings::state::write(indexPath(), formatPinned(copies), error)) {
    base::logWarning("The pinned copies could not be saved: %s.", error.format().c_str());
  }
}
} // namespace desktop::compositor
