/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Where Linux maps the GPU's buffers
 *   Desktop VM Manager
 **********************************************************/
#include "aperture.h"
#include <base/log.h>
#include <base/system/object.h>
#include <base/system/pageset.h>
#include <base/system/vmar.h>

namespace desktop::vms::worker {
namespace {
constexpr uint64_t kPage = 4096;
} // namespace

Aperture::Aperture(VmarHandle guest, uint64_t address) : guest_(guest), address_(address) {}

Aperture::~Aperture() {
  (void)base::vmarFree(guest_, address_, kSize);
  (void)base::handleClose(scratch_);
}

bool Aperture::start() {
  return (base::pagesetCreate(kPage, 0, &scratch_) == SystemCallError::kSuccess) &&
         (base::pagesetAlloc(scratch_, 0, kPage) == SystemCallError::kSuccess);
}

bool Aperture::fits(uint64_t offset, uint64_t size) {
  return size && !(offset % kPage) && !(size % kPage) && (offset < kSize) &&
         (size <= kSize - offset);
}

SystemCallError Aperture::show(uint64_t offset, uint64_t size, PagesetHandle pages,
                               MemoryCache cache) {
  VmarMapRequest request = {};
  request.vmar = guest_;
  request.requestedStart = address_ + offset;
  request.size = size;
  request.protection = request.maximumProtection = MemoryPermissions::kReadWrite;
  request.cache = cache;
  request.pageset = pages;
  uintptr_t start = 0;
  return base::vmarMap(&request, &start);
}

void Aperture::changed(uint64_t offset, uint64_t size) {
  ++changes_;
  faulted_.erase(faulted_.lower_bound(offset), faulted_.lower_bound(offset + size));
}

SystemCallError Aperture::map(uint64_t turn, uint64_t offset, uint64_t size, PagesetHandle pages,
                              MemoryCache cache) {
  if (!fits(offset, size)) {
    return SystemCallError::kInvalid;
  }
  std::lock_guard locked(lock_);
  if (turn != turn_) {
    return SystemCallError::kCanceled;
  }
  changed(offset, size);
  (void)base::vmarFree(guest_, address_ + offset, size);
  return show(offset, size, pages, cache);
}

void Aperture::unmap(uint64_t turn, uint64_t offset, uint64_t size) {
  std::lock_guard locked(lock_);
  if ((turn == turn_) && fits(offset, size)) {
    changed(offset, size);
    (void)base::vmarFree(guest_, address_ + offset, size);
  }
}

void Aperture::clear(uint64_t turn) {
  std::lock_guard locked(lock_);
  turn_ = turn;
  changed(0, kSize);
  (void)base::vmarFree(guest_, address_, kSize);
}

bool Aperture::fault(uint64_t address, SystemCallError error) {
  if (error == SystemCallError::kNoMemory) {
    return false;
  }
  std::lock_guard locked(lock_);
  auto offset = (address - address_) & ~(kPage - 1);
  auto &faulted = faulted_[offset];
  if (faulted != changes_) {
    faulted = changes_;
    return true;
  }
  (void)base::vmarFree(guest_, address_ + offset, kPage);
  auto shown = show(offset, kPage, scratch_, MemoryCache::kWriteBack);
  if (shown != SystemCallError::kSuccess) {
    base::logWarning("Linux touched a GPU buffer that has gone, and could not be given a page in "
                     "its place (%d).",
                     static_cast<int>(shown));
    return false;
  }
  return true;
}
} // namespace desktop::vms::worker
