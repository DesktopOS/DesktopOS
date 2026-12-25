/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Reading mapped files
 *   Desktop Loader
 **********************************************************/
#include "reading.h"

#include <algorithm>
#include <base/log.h>
#include <base/system/vmar.h>
#include <errno.h>
#include <exception>
#include <signal.h>
#include <utility>
#include <vector>

namespace desktop::loader {
namespace {

// Every file mapped. The Loader reads files on one thread, which is also the one that maps them, so
// a fault finds this list whole.
std::vector<FileMapping *> &mappings() {
  static std::vector<FileMapping *> all;
  return all;
}

// Whether a mapping went while its file was lost, as a launch that fails releases its program's
// before anything asks.
bool ReleasedLost = false;
} // namespace

FileMapping::~FileMapping() {
  std::erase(mappings(), this);
  ReleasedLost = ReleasedLost || lost_;
}

void FileMapping::map(desktop::base::PagesetRef pages, size_t size) {
  auto reservation = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, size);
  reservation.map(pages, size, desktop::MemoryPermissions::kRead, desktop::MemoryCache::kWriteBack,
                  0, reservation.start());
  mappings().push_back(this);
  pages_ = pages;
  reservation_ = std::move(reservation);
  size_ = size;
}

bool FileMapping::lose(uintptr_t address) {
  if (address - reservation_.start() >= size_) {
    return false;
  }

  VmarAllocRequest request{};
  request.vmar = reservation_.handle();
  request.requestedStart = reservation_.start();
  request.size = size_;
  request.protection = MemoryPermissions::kRead;
  request.maximumProtection = MemoryPermissions::kRead;
  request.options = kVmarReplace;
  uintptr_t start = 0;
  lost_ = desktop::base::vmarAlloc(&request, &start) == SystemCallError::kSuccess;
  return lost_;
}

void FileMapping::restore() {
  try {
    reservation_.free(reservation_.start(), size_);
    reservation_.map(pages_, size_, MemoryPermissions::kRead, MemoryCache::kWriteBack, 0,
                     reservation_.start());
    lost_ = false;
  } catch (const std::exception &thrown) {
    // Zeroes again and still lost, so whoever reads anything next is refused, and this is tried
    // again.
    desktop::base::logError("A file could not be mapped again: %s.", thrown.what());
    lose(reservation_.start());
  }
}

void watchFiles() {
  // The handler's frame cannot go on this thread's own stack, which the kernel placed for the first
  // process outside any reservation, where processWriteMemory writes nothing.
  constexpr size_t kStackSize = 64 * 1024;
  static std::vector<uint8_t> stack(kStackSize);
  stack_t alternate = {};
  alternate.ss_sp = stack.data();
  alternate.ss_size = stack.size();

  struct sigaction action = {};
  action.sa_flags = SA_SIGINFO | SA_ONSTACK;
  action.sa_sigaction = [](int, siginfo_t *information, void *) {
    auto address = reinterpret_cast<uintptr_t>(information->si_addr);
    for (auto *mapping : mappings()) {
      if (mapping->lose(address)) {
        return;
      }
    }

    // Not a file's page. Without a handler the access faults again, and is reported as any
    // program's is.
    signal(SIGBUS, SIG_DFL);
  };
  if (sigaltstack(&alternate, nullptr) || sigaction(SIGBUS, &action, nullptr)) {
    desktop::base::logError("A program that cannot be read will end the Loader: errno %d.", errno);
  }
}

bool fileLost() {
  return ReleasedLost ||
         std::ranges::any_of(mappings(), [](const auto *mapping) { return mapping->lost_; });
}

bool restoreLostFiles() {
  auto lost = std::exchange(ReleasedLost, false);
  for (auto *mapping : mappings()) {
    if (mapping->lost_) {
      mapping->restore();
      lost = true;
    }
  }
  return lost;
}
} // namespace desktop::loader
