/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The window Linux maps the host's files into
 *   Desktop Machines Service
 **********************************************************/
#include "window.h"
#include <algorithm>
#include <base/log.h>
#include <base/system/object.h>
#include <base/system/pageset.h>
#include <base/system/vmar.h>
#include <errno.h>
#include <unistd.h>

namespace desktop::machines::monitor {
namespace {

constexpr uint64_t kPage = 4096;

// Maps `size` bytes of `pages` from `offset` at `address` in the guest. Linux runs programs from
// the files it maps, so the guest may run what it reads.
SystemCallError mapAt(VmarHandle guest, uint64_t address, PagesetHandle pages, uint64_t offset,
                      uint64_t size, bool write) {
  VmarMapRequest request = {};
  request.vmar = guest;
  request.requestedStart = address;
  request.size = size;
  request.protection = request.maximumProtection =
      write ? MemoryPermissions::kReadWriteExecute : MemoryPermissions::kReadExecute;
  request.cache = MemoryCache::kWriteBack;
  request.pageset = pages;
  request.pagesetOffset = offset;
  uintptr_t start = 0;
  auto error = base::vmarMap(&request, &start);
  if ((error == SystemCallError::kSuccess) && (start != address)) {
    return SystemCallError::kUnexpected;
  }
  return error;
}
} // namespace

Window::Window(VmarHandle guest, uint64_t address, uint64_t size)
    : guest_(guest), address_(address), size_(size), ranges_(size / kRange) {}

Window::~Window() {
  clear();
  (void)base::handleClose(scratch_);
}

bool Window::start() {
  return (base::pagesetCreate(kPage, 0, &scratch_) == SystemCallError::kSuccess) &&
         (base::pagesetAlloc(scratch_, 0, kPage) == SystemCallError::kSuccess);
}

bool Window::holds(uint64_t node, bool write) {
  std::lock_guard locked(lock_);
  auto found = held_.find(node);
  return (found != held_.end()) && (!write || found->second.source.write);
}

int Window::descriptor(uint64_t node) {
  std::lock_guard locked(lock_);
  auto found = held_.find(node);
  return (found == held_.end()) ? -1 : found->second.source.descriptor;
}

bool Window::writing(uint64_t node) {
  std::lock_guard locked(lock_);
  auto found = held_.find(node);
  return (found != held_.end()) && found->second.writing;
}

void Window::hold(uint64_t node, Source source) {
  std::lock_guard locked(lock_);
  auto &held = held_[node];
  close(held.source);
  held.source = source;
}

int Window::map(uint64_t node, uint64_t offset, uint64_t at, uint64_t size, bool write) {
  std::lock_guard locked(lock_);
  auto found = held_.find(node);
  if ((found == held_.end()) || (write && !found->second.source.write)) {
    return -EBADF;
  }
  if ((at % kRange) || (at >= size_) || !size || (size > kRange) || (size % kPage) ||
      (offset % kPage)) {
    // A file opened for this mapping alone is closed.
    if (!found->second.ranges) {
      close(found->second.source);
      held_.erase(found);
    }
    return -EINVAL;
  }
  // Counted first, so that emptying the range of an earlier mapping of the same file keeps it.
  ++found->second.ranges;
  found->second.writing += write ? 1 : 0;
  auto index = static_cast<size_t>(at / kRange);
  empty(index);
  auto &range = ranges_[index];
  range.node = node;
  range.offset = offset;
  range.size = size;
  range.write = write;

  // What the file has now is mapped at once; what it grows by later, as Linux touches it.
  auto error = show(index, 0);
  if ((error != SystemCallError::kSuccess) && (error != SystemCallError::kOutOfBounds)) {
    empty(index);
    // A program the host runs from the file keeps it from being written.
    return (error == SystemCallError::kBusy)       ? -ETXTBSY
           : (error == SystemCallError::kNoMemory) ? -ENOMEM
                                                   : -EIO;
  }
  return 0;
}

int Window::unmap(uint64_t at, uint64_t size) {
  if ((at % kRange) || (size % kRange) || (at > size_) || (size > size_ - at)) {
    return -EINVAL;
  }
  std::lock_guard locked(lock_);
  for (auto index = at / kRange; index < (at + size) / kRange; ++index) {
    empty(static_cast<size_t>(index));
  }
  return 0;
}

void Window::clear() {
  std::lock_guard locked(lock_);
  for (size_t index = 0; index < ranges_.size(); ++index) {
    empty(index);
  }
  for (auto &[node, held] : held_) {
    close(held.source);
  }
  held_.clear();
  scratched_ = false;
}

void Window::save(Saved &saved) {
  std::lock_guard locked(lock_);
  uint32_t count = 0;
  for (const auto &range : ranges_) {
    count += range.node ? 1 : 0;
  }
  saved.put(count);
  for (uint32_t index = 0; index < ranges_.size(); ++index) {
    const auto &range = ranges_[index];
    if (range.node) {
      saved.put(index).put(range.node).put(range.offset).put(range.size).put(range.write);
    }
  }
  saved.put(static_cast<uint32_t>(held_.size()));
  for (const auto &[node, held] : held_) {
    saved.put(node).put(held.source.write);
  }
}

bool Window::load(Loaded &loaded,
                  const std::function<bool(uint64_t node, bool write, Source &)> &open) {
  std::lock_guard locked(lock_);
  uint32_t count = 0;
  if (!loaded.get(count) || (count > ranges_.size())) {
    return false;
  }
  for (uint32_t loop = 0; loop < count; ++loop) {
    uint32_t index = 0;
    Range range;
    if (!loaded.get(index) || (index >= ranges_.size()) || !loaded.get(range.node) || !range.node ||
        !loaded.get(range.offset) || !loaded.get(range.size) || !loaded.get(range.write) ||
        !range.size || (range.size > kRange)) {
      return false;
    }
    ranges_[index] = range;
  }
  if (!loaded.get(count)) {
    return false;
  }
  for (uint32_t loop = 0; loop < count; ++loop) {
    uint64_t node = 0;
    bool write = false;
    if (!loaded.get(node) || !loaded.get(write)) {
      return false;
    }
    Source source;
    if (open(node, write, source)) {
      held_[node].source = source;
    }
  }
  for (const auto &range : ranges_) {
    auto found = held_.find(range.node);
    if (range.node && (found != held_.end())) {
      ++found->second.ranges;
      found->second.writing += range.write ? 1 : 0;
    }
  }
  std::erase_if(held_, [](auto &entry) {
    if (entry.second.ranges) {
      return false;
    }
    close(entry.second.source);
    return true;
  });
  return true;
}

bool Window::scratched() {
  std::lock_guard locked(lock_);
  return scratched_;
}

void Window::unscratch() {
  std::lock_guard locked(lock_);
  if (!scratched_) {
    return;
  }
  for (size_t index = 0; index < ranges_.size(); ++index) {
    auto &range = ranges_[index];
    if (range.scratch.none()) {
      continue;
    }
    for (size_t page = 0; page < kPagesPerRange; ++page) {
      if (range.scratch[page]) {
        (void)base::vmarFree(guest_, address_ + index * kRange + page * kPage, kPage);
        range.shown.reset(page);
      }
    }
    range.scratch.reset();
  }
  scratched_ = false;
}

Window::Fault Window::fault(uint64_t address, SystemCallError error) {
  std::lock_guard locked(lock_);
  if (!contains(address)) {
    return Fault::kNotMapped;
  }
  auto index = static_cast<size_t>((address - address_) / kRange);
  auto page = static_cast<size_t>((address - address_) % kRange / kPage);
  auto &range = ranges_[index];
  if (!range.node) {
    return Fault::kNotMapped;
  }

  if (error == SystemCallError::kFault) {
    // Mapped since, or mappable now that the file has grown over it.
    if (range.shown[page] || (show(index, page) == SystemCallError::kSuccess)) {
      return Fault::kAgain;
    }
  } else if (error == SystemCallError::kNoMemory) {
    return Fault::kFull;
  }

  // The file has no page there for the guest: it is shorter than Linux was last told, the page
  // could not be read, or its volume has gone. The guest is given a page of its own until Linux
  // learns the file's length, rather than an error it cannot take.
  if (!scratched_) {
    base::logWarning("Linux touched a page of a file it maps that the file does not have (%d).",
                     static_cast<int>(error));
  }
  return scratch(index, page) ? Fault::kAgain : Fault::kFull;
}

SystemCallError Window::show(size_t index, size_t first) {
  auto &range = ranges_[index];
  auto found = held_.find(range.node);
  if (found == held_.end()) {
    return SystemCallError::kUnexpected;
  }
  auto &source = found->second.source;
  ObjectInfo about = {};
  auto error = base::objectInfo(source.pages, &about);
  if (error != SystemCallError::kSuccess) {
    return error;
  }
  // The file's pages grow with it and never shrink, and the mapping cannot pass their end.
  auto start = source.base + range.offset + first * kPage;
  if (start >= about.pageset.size) {
    return SystemCallError::kOutOfBounds;
  }
  auto last = std::min<uint64_t>(range.size / kPage, first + (about.pageset.size - start) / kPage);
  auto end = first;
  while ((end < last) && !range.shown[end]) {
    ++end;
  }
  if (end == first) {
    return SystemCallError::kOutOfBounds;
  }
  error = mapAt(guest_, address_ + index * kRange + first * kPage, source.pages, start,
                (end - first) * kPage, range.write);
  if (error == SystemCallError::kSuccess) {
    for (auto page = first; page < end; ++page) {
      range.shown.set(page);
    }
  }
  return error;
}

bool Window::scratch(size_t index, size_t page) {
  auto &range = ranges_[index];
  auto at = address_ + index * kRange + page * kPage;
  (void)base::vmarFree(guest_, at, kPage);
  range.shown.reset(page);
  if (mapAt(guest_, at, scratch_, 0, kPage, true) != SystemCallError::kSuccess) {
    return false;
  }
  range.shown.set(page);
  range.scratch.set(page);
  scratched_ = true;
  return true;
}

void Window::empty(size_t index) {
  auto &range = ranges_[index];
  if (!range.node) {
    return;
  }
  (void)base::vmarFree(guest_, address_ + index * kRange, kRange);
  auto found = held_.find(range.node);
  if (found != held_.end()) {
    auto &held = found->second;
    held.writing -= (range.write && held.writing) ? 1 : 0;
    if (held.ranges && !--held.ranges) {
      close(held.source);
      held_.erase(found);
    }
  }
  range = Range();
}

void Window::close(Source &source) {
  if (source.descriptor >= 0) {
    ::close(source.descriptor);
  }
  (void)base::handleClose(source.pages);
  source = Source();
}
} // namespace desktop::machines::monitor
