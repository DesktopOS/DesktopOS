/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   The file workspaces are kept in
 *   Desktop Core Program
 **********************************************************/
#include "workspace-file.h"
#include <base/log.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <settings/json.h>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

namespace desktop::compositor {
namespace {

// The file's text, or false with `missing` set when there is no file, or with neither when it
// could not be read.
bool readAll(const char *path, std::string &text, bool &missing) {
  missing = false;
  text.clear();
  auto descriptor = ::open(path, O_RDONLY);
  if (descriptor < 0) {
    missing = errno == ENOENT;
    return false;
  }

  char buffer[4096];
  while (true) {
    auto count = ::read(descriptor, buffer, sizeof(buffer));
    if (count == 0) {
      break;
    }
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      ::close(descriptor);
      return false;
    }
    text.append(buffer, static_cast<size_t>(count));
  }
  return ::close(descriptor) == 0;
}

// Writes the whole file under a temporary name and renames it over the old one, so a reader sees
// the old file or the new one and never part of either. Makes the directories it is in.
bool writeAll(const std::string &path, std::string_view text) {
  for (auto slash = path.find('/', 1); slash != std::string::npos;
       slash = path.find('/', slash + 1)) {
    ::mkdir(path.substr(0, slash).c_str(), 0700);
  }

  auto temporary = path + ".tmp";
  ::unlink(temporary.c_str());
  auto descriptor = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (descriptor < 0) {
    return false;
  }
  size_t written = 0;
  while (written < text.size()) {
    auto count = ::write(descriptor, text.data() + written, text.size() - written);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      ::close(descriptor);
      ::unlink(temporary.c_str());
      return false;
    }
    written += static_cast<size_t>(count);
  }
  auto synced = ::fsync(descriptor) == 0;
  if (::close(descriptor) != 0 || !synced || ::rename(temporary.c_str(), path.c_str()) != 0) {
    ::unlink(temporary.c_str());
    return false;
  }
  return true;
}
} // namespace

WorkspaceFile::WorkspaceFile(base::Executor &executor, Save save, Restore restore)
    : executor_(executor), save_(std::move(save)), restore_(std::move(restore)) {
  // /User is a link the namespace publishes once the user volume attaches, which can be after the
  // compositor starts. Following it calls back at the start and when it appears.
  user_ = std::make_unique<vfs::PathWatch>(executor_, "/User", [this] { load(); });
}

WorkspaceFile::~WorkspaceFile() = default;

void WorkspaceFile::load() {
  struct stat user = {};
  if (loaded_ || ::stat("/User", &user) != 0 || !S_ISDIR(user.st_mode)) {
    return;
  }
  loaded_ = true;

  std::string text;
  bool missing = false;
  if (!readAll(kPath, text, missing)) {
    if (!missing) {
      base::logWarning("The workspaces in %s could not be read: %s. They will be replaced.", kPath,
                       std::strerror(errno));
    }
    changed();
    return;
  }

  settings::Value saved;
  settings::Diagnostic error;
  if (!settings::parseJson(text, saved, error)) {
    base::logWarning("The workspaces in %s are not JSON (%s). They will be replaced.", kPath,
                     error.format().c_str());
    changed();
    return;
  }
  written_ = std::move(text);
  restore_(saved);
}

void WorkspaceFile::changed() {
  if (!loaded_ || held_) {
    return;
  }

  try {
    if (!timer_.valid()) {
      timer_ = base::Timer::create();
    }
    // Arming again moves the deadline a waiting save is bound to.
    timer_.setAfter(std::chrono::microseconds(kSaveDelay),
                    std::chrono::microseconds(kSaveDelay / 10));
  } catch (const std::exception &thrown) {
    base::logWarning("Could not make the workspace timer (%s); saving now.", thrown.what());
    save();
    return;
  }
  if (!waiting_) {
    waiting_ = true;
    executor_.spawn(saveLater());
  }
}

void WorkspaceFile::hold() {
  if (!held_) {
    save();
    held_ = true;
  }
}

void WorkspaceFile::resume() { held_ = false; }

base::Task WorkspaceFile::saveLater() {
  auto status = co_await base::Awaitable(executor_, timer_.handle());
  waiting_ = false;
  if (status != SystemCallError::kSuccess) {
    base::logError("Waiting to save the workspaces failed with %ld.", static_cast<long>(status));
    co_return;
  }
  if (!held_) {
    save();
  }
}

void WorkspaceFile::save() {
  if (!loaded_) {
    return;
  }

  std::string text;
  settings::Diagnostic error;
  if (!settings::formatJson(save_(), text, error)) {
    base::logWarning("The workspaces could not be written out: %s.", error.format().c_str());
    return;
  }
  if (text == written_) {
    return;
  }
  if (!writeAll(kPath, text)) {
    base::logWarning("The workspaces could not be saved to %s: %s.", kPath, std::strerror(errno));
    return;
  }
  written_ = std::move(text);
}
} // namespace desktop::compositor
