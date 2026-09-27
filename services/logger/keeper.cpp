/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kept log
 *   Desktop Core Program
 **********************************************************/
#include "keeper.h"

#include <algorithm>
#include <base/log.h>
#include <base/process.h>
#include <base/system/debug.h>
#include <base/system/futex.h>
#include <cerrno>
#include <cstdarg>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

namespace desktop::logger {
namespace {

// How often new text is stored when nobody asks. A hang loses at most this much, less whatever a
// program stored with logSync before the step that hung.
constexpr int64_t kIntervalMicroseconds = 1000 * 1000;

// Read from the kernel this much at a time.
constexpr size_t kChunk = 64 * 1024;

// The most kept per boot. Enough for a boot at log=debug; a program logging in a loop would
// otherwise fill the volume.
constexpr uint64_t kFileLimit = 16ull << 20;

// Beside the home directory, on the same volume: this boot's log, and the one before it.
constexpr const char *kDirectory = "Logs";
constexpr const char *kCurrent = "System.log";
constexpr const char *kPrevious = "Previous.log";

// This thread's own lines. Straight to the port, like the executor's, but unfiltered: the filter
// belongs to the executor's thread, and these are warnings about the kept log itself.
void note(base::LogLevel level, const char *format, ...) __attribute__((format(printf, 2, 3)));

void note(base::LogLevel level, const char *format, ...) {
  char message[256];
  va_list arguments;
  va_start(arguments, format);
  auto count = vsnprintf(message, sizeof(message), format, arguments);
  va_end(arguments);
  if (count > 0) {
    base::logToPort(level, base::logTag(), message,
                    std::min(static_cast<size_t>(count), sizeof(message) - 1));
  }
}
} // namespace

void Keeper::resume(const PortPacket &packet) {
  if (packet.type != PortPacket::Type::kUser) {
    return;
  }

  std::coroutine_handle<>::from_address(reinterpret_cast<void *>(packet.key)).resume();
}

void Keeper::submit(uintptr_t key, bool open) {
  pthread_mutex_lock(&lock_);
  waiting_.push_back({key, open});
  pthread_mutex_unlock(&lock_);

  // Only keep starts the thread, and only the executor's thread submits, so this needs no lock.
  if (open && !started_.load(std::memory_order_relaxed)) {
    if (pthread_create(&thread_, nullptr, run, this) != 0) {
      note(base::LogLevel::kError, "Could not start the thread that keeps the log.");
      pthread_mutex_lock(&lock_);
      waiting_.clear();
      pthread_mutex_unlock(&lock_);

      PortPacket packet = {.key = key, .type = PortPacket::Type::kUser, .status = 0, .signal = {}};
      base::portSend(port_, &packet);
      return;
    }

    started_.store(true, std::memory_order_release);
  }

  __atomic_add_fetch(&requests_, 1, __ATOMIC_RELEASE);
  base::futexWake(&requests_, 1);
}

void *Keeper::run(void *self) {
  static_cast<Keeper *>(self)->loop();
  return nullptr;
}

void Keeper::loop() {
  for (;;) {
    auto seen = __atomic_load_n(&requests_, __ATOMIC_ACQUIRE);

    pthread_mutex_lock(&lock_);
    std::vector<Waiting> answering;
    answering.swap(waiting_);
    pthread_mutex_unlock(&lock_);

    // Requests taken before storing are answered after, so each caller's earlier lines are in.
    try {
      for (const auto &request : answering) {
        if (request.open && !opened_) {
          opened_ = true;
          open();
        }
      }

      drain();
    } catch (const std::exception &thrown) {
      note(base::LogLevel::kError, "Keeping the log failed: %s.", thrown.what());
    }

    for (const auto &request : answering) {
      PortPacket packet = {
          .key = request.key, .type = PortPacket::Type::kUser, .status = 0, .signal = {}};
      if (base::portSend(port_, &packet) != SystemCallError::kSuccess) {
        note(base::LogLevel::kError, "Could not answer a caller waiting for the log; it waits on.");
      }
    }

    if (answering.empty()) {
      base::futexWait(&requests_, seen, kIntervalMicroseconds);
    }
  }
}

void Keeper::open() {
  char target[PATH_MAX];
  auto length = readlink("/Home", target, sizeof(target) - 1);
  if (length <= 0) {
    note(base::LogLevel::kWarning, "There is no /Home, so the log is not kept.");
    return;
  }

  std::string home(target, static_cast<size_t>(length));
  auto slash = home.rfind('/');
  if ((slash == std::string::npos) || !slash) {
    note(base::LogLevel::kWarning,
         "/Home names %s, which has no volume above it; the log is not kept.", home.c_str());
    return;
  }

  auto directory = home.substr(0, slash) + "/" + kDirectory;
  if ((mkdir(directory.c_str(), 0755) != 0) && (errno != EEXIST)) {
    note(base::LogLevel::kWarning, "Could not create %s (%d); the log is not kept.",
         directory.c_str(), errno);
    return;
  }

  path_ = directory + "/" + kCurrent;
  auto previous = directory + "/" + kPrevious;
  if ((rename(path_.c_str(), previous.c_str()) != 0) && (errno != ENOENT)) {
    note(base::LogLevel::kWarning, "Could not move the last kept log to %s (%d).", previous.c_str(),
         errno);
  }

  file_ = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (file_ < 0) {
    note(base::LogLevel::kWarning, "Could not open %s (%d); the log is not kept.", path_.c_str(),
         errno);
    return;
  }

  note(base::LogLevel::kInfo, "Keeping the log in %s.", path_.c_str());
}

void Keeper::drain() {
  if (failed_ || (file_ < 0)) {
    return;
  }

  std::vector<char> buffer(kChunk);
  bool wrote = false;

  for (;;) {
    uint64_t start = 0;
    size_t copied = 0;
    auto error = base::debugLogRead(base::systemHandle(), position_, buffer.data(), buffer.size(),
                                    &start, &copied);
    if (error != SystemCallError::kSuccess) {
      // The manifest grants the right, so this means a broken install. Said once.
      note(base::LogLevel::kError,
           "Reading the kernel's log failed with %ld; nothing more is kept.",
           static_cast<long>(error));
      failed_ = true;
      break;
    }

    if (start > position_) {
      char gap[96];
      auto size = snprintf(gap, sizeof(gap),
                           "\n[Logger: %llu bytes were overwritten before they were kept.]\n",
                           static_cast<unsigned long long>(start - position_));
      wrote |= append(gap, static_cast<size_t>(size));
    }

    position_ = start + copied;
    if (!copied) {
      break;
    }

    wrote |= append(buffer.data(), copied);
  }

  if (wrote && (file_ >= 0) && (fsync(file_) != 0)) {
    note(base::LogLevel::kWarning, "Storing %s failed (%d).", path_.c_str(), errno);
  }
}

bool Keeper::append(const char *text, size_t length) {
  if ((file_ < 0) || full_) {
    return false;
  }

  if (written_ + length > kFileLimit) {
    static constexpr char kFull[] =
        "\n[Logger: the kept log reached its limit; nothing more is kept this boot.]\n";
    full_ = true;
    text = kFull;
    length = sizeof(kFull) - 1;
  }

  size_t done = 0;
  while (done < length) {
    auto count = write(file_, text + done, length - done);
    if (count <= 0) {
      note(base::LogLevel::kWarning, "Writing %s failed (%d); nothing more is kept.", path_.c_str(),
           errno);
      ::close(file_);
      file_ = -1;
      return done != 0;
    }
    done += static_cast<size_t>(count);
  }

  written_ += done;
  return true;
}
} // namespace desktop::logger
