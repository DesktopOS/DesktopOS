/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pipes in the descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#include "pipes.h"

#include <abi-bits/errno.h>
#include <algorithm>
#include <base/ring.h>
#include <base/system/event.h>
#include <base/system/futex.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <limits.h>
#include <new>
#include <optional>
#include <time.h>

namespace desktop::files {
namespace {

int errnoOf(SystemCallError error) {
  return (error == SystemCallError::kNoMemory) ? ENOMEM : EMFILE;
}

uint64_t idOf(Handle handle) {
  ObjectInfo info{};
  return (base::objectInfo(handle, &info) == SystemCallError::kSuccess) ? info.id : 0;
}

// What a pipe end's holder may do with the pages, which the creator allocated whole: map them to
// read and write, and pass them on. Not execute or grow them.
constexpr auto kPageRights = PagesetRights::kDuplicate | PagesetRights::kTransfer |
                             PagesetRights::kObserve | PagesetRights::kRead | PagesetRights::kWrite;
} // namespace

PipeEnd::PipeEnd(base::Pageset pages, base::Event event)
    : pages_(std::move(pages)), event_(std::move(event)) {}

bool PipeEnd::attach() {
  if (!pages_.valid() || !event_.valid()) {
    return false;
  }

  ObjectInfo about{};
  if ((base::objectInfo(pages_.handle(), &about) != SystemCallError::kSuccess) ||
      (about.type != ObjectType::kPageset)) {
    return false;
  }
  auto size = static_cast<size_t>(about.pageset.size);
  if (size < base::kPipeHeaderSize) {
    return false;
  }

  try {
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
    auto *base = reinterpret_cast<uint8_t *>(mapping_.map(
        pages_, size, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0, mapping_.start()));
    header_ = reinterpret_cast<base::PipeHeader *>(base);
  } catch (...) {
    return false;
  }

  auto offset = header_->ring.offset;
  auto ring = header_->ring.size;
  if ((header_->kind != base::SharedStreamKind::kPipe) || (offset < sizeof(base::PipeHeader)) ||
      !ring || (ring & (ring - 1)) || (uint64_t{offset} + ring > size)) {
    return false;
  }
  ring_ = reinterpret_cast<uint8_t *>(header_) + offset;

  auto id = idOf(event_.handle());
  writer_ = id && (id == header_->writerEvent);
  return id && (writer_ || (id == header_->readerEvent));
}

int PipeEnd::create(std::shared_ptr<PipeEnd> &reader, std::shared_ptr<PipeEnd> &writer) {
  EventHandle readEnd;
  EventHandle writeEnd;
  if (auto error = base::eventCreate(&readEnd, &writeEnd); error != SystemCallError::kSuccess) {
    return errnoOf(error);
  }
  base::Event readEvent(readEnd);
  base::Event writeEvent(writeEnd);

  // Allocated whole, which costs nothing until a side touches a page.
  constexpr size_t kSize = base::kPipeHeaderSize + base::kPipeRingSize;
  PagesetHandle created;
  if (auto error = base::pagesetCreate(kSize, 0, &created); error != SystemCallError::kSuccess) {
    return errnoOf(error);
  }
  base::Pageset pages(created);
  if (auto error = base::pagesetAlloc(pages.handle(), 0, kSize);
      error != SystemCallError::kSuccess) {
    return errnoOf(error);
  }

  PagesetHandle second;
  if (auto error = base::handleDuplicate(pages.handle(), kPageRights, &second);
      error != SystemCallError::kSuccess) {
    return errnoOf(error);
  }
  base::Pageset others(second);

  // The header is written through the first end's mapping before the second end looks at it.
  try {
    reader = std::shared_ptr<PipeEnd>(new PipeEnd(std::move(pages), std::move(readEvent)));
    writer = std::shared_ptr<PipeEnd>(new PipeEnd(std::move(others), std::move(writeEvent)));
  } catch (const std::bad_alloc &) {
    return ENOMEM;
  }

  try {
    reader->mapping_ = base::Vmar::reserve(kCurrentAddressSpace, kSize);
    auto *base = reinterpret_cast<uint8_t *>(
        reader->mapping_.map(reader->pages_, kSize, MemoryPermissions::kReadWrite,
                             MemoryCache::kWriteBack, 0, reader->mapping_.start()));
    auto *header = new (base) base::PipeHeader();
    header->ring.offset = base::kPipeHeaderSize;
    header->ring.size = base::kPipeRingSize;
    header->readerEvent = idOf(reader->event_.handle());
    header->writerEvent = idOf(writer->event_.handle());
    reader->header_ = header;
    reader->ring_ = base + header->ring.offset;
  } catch (...) {
    return ENOMEM;
  }

  if (!reader->header_->readerEvent || !reader->header_->writerEvent) {
    return ENOMEM;
  }
  reader->writer_ = false;
  if (!writer->attach()) {
    return ENOMEM;
  }

  // An empty ring has room, so the write end starts writable and the read end with nothing set.
  (void)base::eventSignal(writer->event_.handle(), 0, base::kReadinessWritable);
  return 0;
}

std::shared_ptr<PipeEnd> PipeEnd::adopt(base::Pageset pages, base::Event event) {
  std::shared_ptr<PipeEnd> end;
  try {
    end = std::shared_ptr<PipeEnd>(new PipeEnd(std::move(pages), std::move(event)));
  } catch (const std::bad_alloc &) {
    return nullptr;
  }
  return end->attach() ? end : nullptr;
}

RingAccess PipeEnd::access() const { return {&header_->ring, ring_, event_}; }

int PipeEnd::read(void *into, size_t count, long *transferred) {
  if (writer_) {
    return EBADF;
  }
  return readRing(access(), into, count, transferred, nonblocking);
}

int PipeEnd::write(const void *from, size_t count, long *transferred) {
  if (!writer_) {
    return EBADF;
  }
  return writeRing(access(), from, count, transferred, nonblocking, EPIPE);
}

int PipeEnd::pending(int *bytes) const {
  *bytes = writer_ ? 0 : static_cast<int>(access().buffered());
  return 0;
}

int PipeEnd::duplicate(PagesetHandle *pages, EventHandle *event) const {
  if (auto error = base::handleDuplicate(pages_.handle(), kPageRights, pages);
      error != SystemCallError::kSuccess) {
    return errnoOf(error);
  }
  if (auto error = base::handleDuplicate(event_.handle(), EventRights::kAll, event);
      error != SystemCallError::kSuccess) {
    (void)base::handleClose(*pages);
    *pages = PagesetHandle();
    return errnoOf(error);
  }
  return 0;
}
} // namespace desktop::files
