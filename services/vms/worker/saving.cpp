/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Saving and resuming a guest
 *   Desktop VM Manager
 **********************************************************/
#include "disk.h"
#include "gpu.h"
#include "machine.h"
#include <algorithm>
#include <base/log.h>
#include <base/system/pageset.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace desktop::vms::worker {
namespace {
constexpr uint64_t kPage = 4096;

// What one read or write of the file moves at most.
constexpr size_t kPiece = size_t{4} << 20;

// The longest record a worker reads.
constexpr uint64_t kMostRecord = uint64_t{64} << 20;

uint64_t pageAligned(uint64_t value) { return (value + kPage - 1) & ~(kPage - 1); }

bool readAll(int file, void *to, size_t size, uint64_t at) {
  auto *bytes = static_cast<uint8_t *>(to);
  while (size) {
    auto count = pread(file, bytes, std::min(size, kPiece), static_cast<off_t>(at));
    if ((count < 0) && (errno == EINTR)) {
      continue;
    }
    if (count <= 0) {
      return false;
    }
    bytes += count;
    size -= static_cast<size_t>(count);
    at += static_cast<uint64_t>(count);
  }
  return true;
}

bool writeAll(int file, const void *from, size_t size, uint64_t at) {
  auto *bytes = static_cast<const uint8_t *>(from);
  while (size) {
    auto count = pwrite(file, bytes, std::min(size, kPiece), static_cast<off_t>(at));
    if ((count < 0) && (errno == EINTR)) {
      continue;
    }
    if (count <= 0) {
      return false;
    }
    bytes += count;
    size -= static_cast<size_t>(count);
    at += static_cast<uint64_t>(count);
  }
  return true;
}

bool zeroes(const uint8_t *page) {
  const auto *words = reinterpret_cast<const uint64_t *>(page);
  for (size_t index = 0; index < kPage / sizeof(uint64_t); ++index) {
    if (words[index]) {
      return false;
    }
  }
  return true;
}
// Which file Linux's disk is and when it last changed, which a guest saved with the disk mounted
// needs to find as it left it.
void diskIdentity(int file, StateHeader &header) {
  struct stat status = {};
  if ((file >= 0) && (fstat(file, &status) == 0)) {
    header.diskInode = static_cast<uint64_t>(status.st_ino);
    header.diskSize = static_cast<uint64_t>(status.st_size);
    header.diskModified = static_cast<uint64_t>(status.st_mtim.tv_sec) * 1000000000 +
                          static_cast<uint64_t>(status.st_mtim.tv_nsec);
  }
}
} // namespace

bool Machine::openSaved(const char *path, const Configuration &configuration, uint64_t component,
                        bool disk, SavedGuest &saved) {
  auto file = open(path, O_RDONLY | O_CLOEXEC);
  if (file < 0) {
    return false;
  }
  auto &header = saved.header;
  StateHeader expected = {};
  diskIdentity(configuration.disk, expected);
  auto fits = readAll(file, &header, sizeof(header), 0) &&
              !memcmp(header.magic, StateHeader::kMagic, sizeof(header.magic)) &&
              (header.version == StateHeader::kVersion) &&
              (header.architecture == StateHeader::kArchitecture) &&
              (header.component == component) && (header.bytes == configuration.bytes) &&
              (header.most == configuration.most) &&
              (header.processors == configuration.processors) &&
              (header.features == hostFeatures(configuration)) &&
              (header.gpu == (configuration.gpu ? configuration.gpu->identity() : 0)) &&
              (!disk || ((header.diskInode == expected.diskInode) &&
                         (header.diskSize == expected.diskSize) &&
                         (header.diskModified == expected.diskModified))) &&
              (header.recordSize <= kMostRecord);
  if (fits) {
    saved.record.resize(header.recordSize);
    fits = readAll(file, saved.record.data(), saved.record.size(), sizeof(header));
  }
  if (!fits) {
    base::logInfo("%s was saved by another worker, on another computer, or from other files or "
                  "memory.",
                  path);
    close(file);
    return false;
  }
  saved.file = file;
  return true;
}

bool Machine::save(const char *path, uint64_t component) {
  if (!paused()) {
    return false;
  }
  Saved saved;
  StateHeader header = {};
  // Held until the memory is written: a device's thread that took or gave a buffer in between, as
  // the file server's does to send the agent the host's changes, would leave the memory ahead of
  // the queues saved.
  std::unique_lock guard(lock_);
  for (auto &device : devices_) {
    if (!device->settle(guard)) {
      return false;
    }
  }
  saved.put(static_cast<uint32_t>(devices_.size()));
  for (auto &device : devices_) {
    if (!device->save(saved)) {
      return false;
    }
  }
  saveController(saved);
  if (disk_) {
    diskIdentity(disk_->file(), header);
  }

  // The guest's time when it paused, which processors started, and the state of each that runs.
  {
    std::lock_guard guard(pauseLock_);
    saved.put(pausedAt_ - zero_.load());
    uint64_t started = 0;
    static_assert(kGuestMostVcpus <= 64);
    for (uint32_t number = 0; number < kGuestMostVcpus; ++number) {
      started |= started_[number].load() ? (uint64_t{1} << number) : 0;
    }
    saved.put(started);
    std::vector<SavedProcessor> states;
    for (uint32_t number = 0; number < kGuestMostVcpus; ++number) {
      if (!live_[number].load()) {
        continue;
      }
      SavedProcessor state;
      state.number = number;
      auto vcpu = VcpuHandle(processors_[number].load());
      auto read = [&](VcpuStateKind kind, auto &value) {
        return base::vcpuReadState(vcpu, kind, &value, sizeof(value)) == SystemCallError::kSuccess;
      };
      if (!read(VcpuStateKind::kGeneral, state.general) ||
          !read(VcpuStateKind::kSystem, state.system) ||
          !read(VcpuStateKind::kVector, state.vector) ||
          !read(VcpuStateKind::kInterrupts, state.interrupts)) {
        base::logError("Could not read the state of Linux's processor %u.", number);
        return false;
      }
      saveShared(number, state);
      states.push_back(state);
    }
    saved.put(static_cast<uint32_t>(states.size()));
    for (const auto &state : states) {
      saved.put(state);
    }
  }

  memcpy(header.magic, StateHeader::kMagic, sizeof(header.magic));
  header.version = StateHeader::kVersion;
  header.architecture = StateHeader::kArchitecture;
  header.component = component;
  header.bytes = configuration_.bytes;
  header.most = configuration_.most;
  header.processors = configuration_.processors;
  header.features = hostFeatures(configuration_);
  header.gpu = gpuIdentity_;
  header.recordSize = saved.record().size();
  header.runsAt = pageAligned(sizeof(header) + header.recordSize);

  auto temporary = std::string(path) + ".new";
  auto file = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  auto written = (file >= 0) && writeMemory(file, header) &&
                 writeAll(file, &header, sizeof(header), 0) &&
                 writeAll(file, saved.record().data(), saved.record().size(), sizeof(header)) &&
                 (fsync(file) == 0);
  auto error = errno;
  if (file >= 0) {
    close(file);
  }
  if (!written || (rename(temporary.c_str(), path) != 0)) {
    base::logError("Could not save Linux to %s (%s).", path, strerror(written ? errno : error));
    (void)unlink(temporary.c_str());
    return false;
  }
  return true;
}

bool Machine::writeMemory(int file, StateHeader &header) {
  auto pages = memory_.size() / kPage;
  std::vector<uint64_t> present((pages + 63) / 64);
  auto error = base::pagesetPresence(memory_.pages(), 0, memory_.size(), present.data());
  if (error != SystemCallError::kSuccess) {
    base::logError("Could not find which of Linux's memory is in use (%d).",
                   static_cast<int>(error));
    errno = EIO;
    return false;
  }

  // The pages that hold anything but zeroes, in runs.
  const auto *contents = memory_.contents();
  std::vector<StateRun> runs;
  uint64_t saved = 0;
  for (uint64_t page = 0; page < pages; ++page) {
    if (!(present[page / 64] & (uint64_t{1} << (page % 64))) || zeroes(contents + page * kPage)) {
      continue;
    }
    if (!runs.empty() && (runs.back().first + runs.back().pages == page)) {
      ++runs.back().pages;
    } else {
      runs.push_back({page, 1});
    }
    ++saved;
  }

  header.runs = runs.size();
  auto at = header.runsAt;
  if (!writeAll(file, runs.data(), runs.size() * sizeof(StateRun), at)) {
    return false;
  }
  at = pageAligned(at + runs.size() * sizeof(StateRun));
  for (const auto &run : runs) {
    if (!writeAll(file, contents + run.first * kPage, run.pages * kPage, at)) {
      return false;
    }
    at += run.pages * kPage;
  }
  base::logDebug("Saved %llu MB of Linux's memory in %zu runs.",
                 static_cast<unsigned long long>((saved * kPage) >> 20), runs.size());
  return true;
}

bool Machine::readMemory(int file, const StateHeader &header) {
  auto pages = memory_.size() / kPage;
  if (header.runs > pages) {
    return false;
  }
  std::vector<StateRun> runs(header.runs);
  if (!readAll(file, runs.data(), runs.size() * sizeof(StateRun), header.runsAt)) {
    return false;
  }
  auto at = pageAligned(header.runsAt + runs.size() * sizeof(StateRun));
  auto *contents = memory_.contents();
  for (const auto &run : runs) {
    if ((run.first > pages) || (run.pages > pages - run.first) ||
        !readAll(file, contents + run.first * kPage, run.pages * kPage, at)) {
      return false;
    }
    at += run.pages * kPage;
  }
  return true;
}

bool Machine::restore(SavedGuest &saved) {
  Loaded loaded(std::move(saved.record));
  uint64_t count = 0;
  uint64_t started = 0;
  uint32_t processors = 0;
  std::vector<SavedProcessor> states;
  bool fits = false;
  {
    // Held until the memory is read: a device's thread, as the file server's is once a directory it
    // watches again changes, would otherwise read its queues before they are there.
    std::lock_guard guard(lock_);
    uint32_t devices = 0;
    fits = loaded.get(devices) && (devices == devices_.size());
    for (auto &device : devices_) {
      fits = fits && device->load(loaded);
    }
    fits = fits && loadController(loaded);
    fits = fits && loaded.get(count) && loaded.get(started) && loaded.get(processors) &&
           processors && (processors <= configuration_.processors);
    if (fits) {
      states.resize(processors);
      for (auto &state : states) {
        fits = fits && loaded.get(state) && (state.number < configuration_.processors);
      }
    }
    fits = fits && loaded.finished() && readMemory(saved.file, saved.header);
  }
  close(saved.file);
  saved.file = -1;
  if (!fits) {
    base::logError("Linux's saved state could not be read.");
    return false;
  }

  // The processors are made paused, and go on together once each is as it was, after Linux is
  // told its connections are gone.
  {
    std::lock_guard guard(pauseLock_);
    pausing_ = true;
    pausedAt_ = hostCount();
    zero_ = pausedAt_ - count;
  }
  for (uint32_t number = 0; number < kGuestMostVcpus; ++number) {
    started_[number] = started & (uint64_t{1} << number);
  }
  for (const auto &state : states) {
    std::thread([this, state] { restart(state); }).detach();
  }
  {
    std::unique_lock guard(pauseLock_);
    pauseChanged_.wait(guard, [&] { return parked_ >= states.size(); });
  }
  {
    std::lock_guard guard(lock_);
    sockets_->resumed();
  }
  resume();
  return true;
}
} // namespace desktop::vms::worker
