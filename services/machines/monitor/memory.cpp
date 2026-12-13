/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A guest's memory
 *   Desktop Machines Service
 **********************************************************/
#include "memory.h"
#include <algorithm>
#include <base/system/handle.h>
#include <base/system/pageset.h>
#include <base/system/vmar.h>

namespace desktop::machines::monitor {

Memory::~Memory() {
  (void)base::handleClose(window_);
  (void)base::handleClose(pages_);
}

SystemCallError Memory::create(VmarHandle guest, uint64_t bytes, uint64_t pluggable) {
  guest_ = guest;
  bytes_ = bytes;
  pluggable_ = pluggable;
  auto whole = bytes + pluggable;
  // Its pages are made as the guest first touches each.
  auto error = base::pagesetCreate(whole, 0, &pages_);
  if ((error != SystemCallError::kSuccess) ||
      ((error = base::pagesetAlloc(pages_, 0, whole)) != SystemCallError::kSuccess)) {
    return error;
  }

  uintptr_t start = 0;
  error = base::vmarReserve(kCurrentAddressSpace, whole, 0, &start, &window_);
  if (error != SystemCallError::kSuccess) {
    return error;
  }
  VmarMapRequest request = {};
  request.vmar = window_;
  request.requestedStart = start;
  request.size = whole;
  request.protection = request.maximumProtection = MemoryPermissions::kReadWrite;
  request.cache = MemoryCache::kWriteBack;
  request.pageset = pages_;
  error = base::vmarMap(&request, &start);
  if (error != SystemCallError::kSuccess) {
    return error;
  }
  base_ = reinterpret_cast<uint8_t *>(start);

  auto low = std::min(bytes, kLowEnd);
#if defined(__x86_64__)
  if ((error = map(0, 0, kDisplayStart)) != SystemCallError::kSuccess ||
      (error = map(kDisplayEnd, kDisplayEnd, low - kDisplayEnd)) != SystemCallError::kSuccess) {
    return error;
  }
#else
  if ((error = map(0, 0, low)) != SystemCallError::kSuccess) {
    return error;
  }
#endif
  if (bytes > kLowEnd) {
    return map(kHighStart, kLowEnd, bytes - kLowEnd);
  }
  return SystemCallError::kSuccess;
}

SystemCallError Memory::mapPluggable(uint64_t address) {
  if (!pluggable_) {
    return SystemCallError::kSuccess;
  }
  auto error = map(address, bytes_, pluggable_);
  if (error == SystemCallError::kSuccess) {
    pluggableAddress_ = address;
  }
  return error;
}

SystemCallError Memory::map(uint64_t address, uint64_t offset, uint64_t size) {
  VmarMapRequest request = {};
  request.vmar = guest_;
  request.requestedStart = address;
  request.size = size;
  request.protection = request.maximumProtection = MemoryPermissions::kReadWriteExecute;
  request.cache = MemoryCache::kWriteBack;
  request.pageset = pages_;
  request.pagesetOffset = offset;
  uintptr_t start = 0;
  auto error = base::vmarMap(&request, &start);
  if ((error == SystemCallError::kSuccess) && (start != address)) {
    return SystemCallError::kUnexpected;
  }
  return error;
}

SystemCallError Memory::mapImage(PagesetHandle pages, uint64_t address, uint64_t size) {
  VmarMapRequest request = {};
  request.vmar = guest_;
  request.requestedStart = address;
  request.size = size;
  request.protection = request.maximumProtection = MemoryPermissions::kReadExecute;
  request.cache = MemoryCache::kWriteBack;
  request.pageset = pages;
  uintptr_t start = 0;
  auto error = base::vmarMap(&request, &start);
  if ((error == SystemCallError::kSuccess) && (start != address)) {
    return SystemCallError::kUnexpected;
  }
  return error;
}

SystemCallError Memory::discard(const uint8_t *at, uint64_t size) {
  constexpr uint64_t kPage = 4096;
  auto whole = bytes_ + pluggable_;
  if ((at < base_) || (static_cast<uint64_t>(at - base_) > whole) ||
      (size > whole - static_cast<uint64_t>(at - base_))) {
    return SystemCallError::kOutOfBounds;
  }
  auto offset = static_cast<uint64_t>(at - base_);
  auto start = (offset + kPage - 1) & ~(kPage - 1);
  auto end = (offset + size) & ~(kPage - 1);
  return (end > start) ? base::pagesetDiscard(pages_, start, end - start)
                       : SystemCallError::kSuccess;
}

uint8_t *Memory::at(uint64_t address, uint64_t size) const {
  if (pluggableAddress_ && (address >= pluggableAddress_) &&
      (address - pluggableAddress_ < pluggable_) &&
      (size <= pluggable_ - (address - pluggableAddress_))) {
    return base_ + bytes_ + (address - pluggableAddress_);
  }
  if (size > bytes_) {
    return nullptr;
  }
  auto low = std::min(bytes_, kLowEnd);
  if (address < low) {
    if (size > low - address) {
      return nullptr;
    }
#if defined(__x86_64__)
    if ((address < kDisplayEnd) && (address + size > kDisplayStart)) {
      return nullptr;
    }
#endif
    return base_ + address;
  }
  if ((address >= kHighStart) && (address - kHighStart < bytes_ - low) &&
      (size <= bytes_ - low - (address - kHighStart))) {
    return base_ + low + (address - kHighStart);
  }
  return nullptr;
}
} // namespace desktop::machines::monitor
