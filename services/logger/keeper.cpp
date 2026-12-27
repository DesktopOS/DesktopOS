/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kept log
 *   Desktop Core Program
 **********************************************************/
#include "keeper.h"

#include <algorithm>
#include <base/clock.h>
#include <base/log.h>
#include <base/process.h>
#include <base/system/debug.h>
#include <base/system/futex.h>
#include <cerrno>
#include <cstdarg>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

namespace desktop::logger {
namespace {

// How often new text is stored when nobody asks. A hang loses at most this much, less whatever a
// program stored with logSync before the step that hung.
constexpr auto kInterval = std::chrono::seconds(1);

// Read from the kernel this much at a time.
constexpr size_t kChunk = 64 * 1024;

// The most kept per boot. Enough for a boot at log=debug; a program logging in a loop would
// otherwise fill the volume.
constexpr uint64_t kFileLimit = 16ull << 20;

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

void Keeper::submit(base::Delivery<int>::Sender done, std::string path, bool open) {
  pthread_mutex_lock(&lock_);
  waiting_.push_back({std::move(done), std::move(path), open});
  pthread_mutex_unlock(&lock_);

  // Only keep starts the thread, and only the executor's thread submits, so this needs no lock.
  if (open && !started_.load(std::memory_order_relaxed)) {
    if (pthread_create(&thread_, nullptr, run, this) != 0) {
      note(base::LogLevel::kError, "Could not start the thread that keeps the log.");

      // Dropping the request's sender resumes its caller with nothing done.
      pthread_mutex_lock(&lock_);
      waiting_.clear();
      pthread_mutex_unlock(&lock_);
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
    std::vector<int> results(answering.size(), 0);
    try {
      for (size_t index = 0; index < answering.size(); ++index) {
        if (answering[index].open && (file_ < 0) && !kept_) {
          results[index] = open(answering[index].path);
        }
      }

      drain();
    } catch (const std::exception &thrown) {
      note(base::LogLevel::kError, "Keeping the log failed: %s.", thrown.what());
    }

    for (size_t index = 0; index < answering.size(); ++index) {
      answering[index].done(results[index]);
    }

    if (answering.empty()) {
      base::futexWait(&requests_, seen, base::systemDeadline(base::deadlineAfter(kInterval)),
                      kNoFutexOwner);
    }
  }
}

int Keeper::open(const std::string &path) {
  // Said by the caller, which knows whether it will ask again.
  if (path.empty() || path[0] != '/') {
    return EINVAL;
  }

  // Moved aside first, since opening truncates, but reported only once the file opens: where the
  // path cannot be reached yet, such as on a locked volume, neither can the last file.
  auto previous = path + ".previous";
  auto moved = (rename(path.c_str(), previous.c_str()) == 0) ? 0 : errno;

  file_ = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (file_ < 0) {
    return errno;
  }

  path_ = path;
  kept_ = true;
  if (moved && (moved != ENOENT)) {
    note(base::LogLevel::kWarning, "Could not move the last kept log to %s (%d).", previous.c_str(),
         moved);
  }

  note(base::LogLevel::kInfo, "Keeping the log in %s.", path_.c_str());
  return 0;
}

void Keeper::drain() {
  if (failed_ || (file_ < 0)) {
    return;
  }

  std::vector<char> buffer(kChunk);
  bool wrote = false;

  for (;;) {
    uint64_t start = 0;
    size_t copied = buffer.size();
    auto error =
        base::debugLogRead(base::systemHandle(), position_, buffer.data(), &copied, &start);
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
