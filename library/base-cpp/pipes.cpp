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

// Holds one of the header's futex locks. Every holder of the end takes the same word, in this
// process and others.
//
// A process ended while holding it leaves it held: another holder of the same end then waits for
// it forever. Only the copy into or out of the ring is done holding it, never a wait.
class SharedLock {
public:
  explicit SharedLock(std::atomic<int> &word) : word_(word) {
    int expected = 0;
    if (word_.compare_exchange_strong(expected, 1, std::memory_order_acquire)) {
      return;
    }

    // Marked contended before waiting, so whoever holds it wakes a waiter on release.
    if (expected != 2) {
      expected = word_.exchange(2, std::memory_order_acquire);
    }
    while (expected) {
      (void)base::futexWait(reinterpret_cast<int *>(&word_), 2, kDeadlineNever);
      expected = word_.exchange(2, std::memory_order_acquire);
    }
  }

  ~SharedLock() {
    if (word_.exchange(0, std::memory_order_release) == 2) {
      (void)base::futexWake(reinterpret_cast<int *>(&word_), 1);
    }
  }

  SharedLock(const SharedLock &) = delete;
  SharedLock &operator=(const SharedLock &) = delete;

private:
  std::atomic<int> &word_;
};

// Counted in a PipeSetting's word for the length of one set. Constructed before the index is
// stored or the ring looked at, and destroyed once the signal has returned.
class Setting {
public:
  explicit Setting(base::PipeSetting &setting) : setting_(setting) {
    // Sequentially consistent, as is the waiting holder's read of the word after its own store: a
    // holder that has seen what this set describes sees it counted.
    setting_.word.fetch_add(kBegun, std::memory_order_seq_cst);
  }

  ~Setting() {
    setting_.word.fetch_add(kFinished - kBegun, std::memory_order_seq_cst);
    if (setting_.waiters.load(std::memory_order_seq_cst)) {
      (void)base::futexWake(reinterpret_cast<int *>(&setting_.word), INT_MAX);
    }
  }

  Setting(const Setting &) = delete;
  Setting &operator=(const Setting &) = delete;

  static constexpr uint32_t kBegun = 1;
  static constexpr uint32_t kFinished = 1u << 16;
  static constexpr uint32_t kInProgress = kFinished - 1;

private:
  base::PipeSetting &setting_;
};

// How long a holder waits for a set before checking that the other side is still there.
constexpr uint64_t kSetterCheckNanoseconds = 10'000'000;

// Readable while anything is buffered, writable while a PIPE_BUF write would fit.
bool writable(uint32_t room) { return room >= base::kPipeAtomicWrite; }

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
    ring_ = base + header_->ringOffset;
  } catch (...) {
    return false;
  }

  auto offset = header_->ringOffset;
  auto ring = header_->ringSize;
  if ((offset < sizeof(base::PipeHeader)) || !ring || (ring & (ring - 1)) ||
      (uint64_t{offset} + ring > size)) {
    return false;
  }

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
    header->ringOffset = base::kPipeHeaderSize;
    header->ringSize = base::kPipeRingSize;
    header->readerEvent = idOf(reader->event_.handle());
    header->writerEvent = idOf(writer->event_.handle());
    reader->header_ = header;
    reader->ring_ = base + header->ringOffset;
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

uint32_t PipeEnd::buffered() const {
  return header_->head.load(std::memory_order_acquire) -
         header_->tail.load(std::memory_order_acquire);
}

uint32_t PipeEnd::room() const { return header_->ringSize - buffered(); }

bool PipeEnd::ready() const { return writer_ ? writable(room()) : (buffered() != 0); }

base::PipeSetting &PipeEnd::ownSetting() const {
  return writer_ ? header_->writable : header_->readable;
}

base::PipeSetting &PipeEnd::peerSetting() const {
  return writer_ ? header_->readable : header_->writable;
}

void PipeEnd::refresh(uint32_t bit) {
  auto &setting = ownSetting();

  // Orders the index store that made the bit false before the reads of the word, as a set orders
  // its count before its store. A set that is not yet counted below so sees the ring as this
  // thread left it.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  for (;;) {
    auto seen = setting.word.load(std::memory_order_seq_cst);
    if (seen & Setting::kInProgress) {
      if (!waitForSetters(setting, seen)) {
        return;
      }
      continue;
    }

    (void)base::eventSignal(event_.handle(), bit, 0);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (ready()) {
      // Set again as any set is, so a holder emptying or filling the ring meanwhile waits for it.
      Setting counted(setting);
      if (ready()) {
        (void)base::eventSignal(event_.handle(), 0, bit);
      }
      return;
    }

    // Nobody began a set since before the clear, so none lands after it.
    if (setting.word.load(std::memory_order_seq_cst) == seen) {
      return;
    }
  }
}

bool PipeEnd::waitForSetters(base::PipeSetting &setting, uint32_t seen) const {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  auto deadline = static_cast<uint64_t>(now.tv_sec) * 1'000'000'000 +
                  static_cast<uint64_t>(now.tv_nsec) + kSetterCheckNanoseconds;

  setting.waiters.fetch_add(1, std::memory_order_seq_cst);
  auto waited =
      base::futexWait(reinterpret_cast<int *>(&setting.word), static_cast<int>(seen), deadline);
  setting.waiters.fetch_sub(1, std::memory_order_relaxed);

  // A set takes one system call, so one this long is a holder that has stopped or ended. Only
  // once the other side has gone may the bit be left as it is: a read then finds the end of file
  // and a write EPIPE, so the bit is no longer stale.
  return (waited != SystemCallError::kTimedOut) || !peerClosed();
}

bool PipeEnd::peerClosed() const {
  uint32_t bits = 0;
  return (base::objectSignals(event_.handle(), &bits) != SystemCallError::kSuccess) ||
         (bits & kSignalPeerClosed);
}

void PipeEnd::pass(uint32_t bit, const std::atomic<uint32_t> &waiting) {
  // Ordered after the index stored, against the waiter's count and clear before it looks.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (waiting.load(std::memory_order_relaxed)) {
    (void)base::eventSignal(event_.handle(), 0, bit);
  }
}

template <typename Ready>
int PipeEnd::wait(uint32_t bit, std::atomic<uint32_t> &waiting, Ready ready) {
  struct Counted {
    explicit Counted(std::atomic<uint32_t> &count) : count(count) {
      count.fetch_add(1, std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_seq_cst);
    }
    ~Counted() { count.fetch_sub(1, std::memory_order_relaxed); }
    std::atomic<uint32_t> &count;
  } counted(waiting);

  (void)base::eventSignal(event_.handle(), bit, 0);
  if (ready()) {
    return 0;
  }

  // A port of this wait's own, as poll() uses: the binding is cancelled and its packets drained
  // before the port closes. The other side having gone ends the wait too, at once if it already
  // has.
  PortHandle port;
  if (base::portCreate(&port) != SystemCallError::kSuccess) {
    return ENOMEM;
  }
  if (base::objectWaitAsync(event_.handle(), port, 0, bit | kSignalPeerClosed, kWaitOnce) !=
      SystemCallError::kSuccess) {
    (void)base::handleClose(port);
    return ENOMEM;
  }

  PortPacket packets[4];
  size_t taken = 1;
  auto waited = base::portWait(port, packets, &taken, kDeadlineNever);

  (void)base::objectWaitCancel(event_.handle(), port, 0);
  for (;;) {
    taken = 4;
    if ((base::portWait(port, packets, &taken, 0) != SystemCallError::kSuccess) || !taken) {
      break;
    }
  }
  (void)base::handleClose(port);
  return (waited == SystemCallError::kSuccess) ? 0 : EIO;
}

int PipeEnd::read(void *into, size_t count, long *transferred) {
  if (writer_) {
    return EBADF;
  }
  if (!count) {
    *transferred = 0;
    return 0;
  }

  for (;;) {
    uint32_t moved = 0;
    bool drained = false;
    std::optional<Setting> setting;
    {
      SharedLock held(header_->readerLock);
      auto tail = header_->tail.load(std::memory_order_relaxed);
      auto available = header_->head.load(std::memory_order_acquire) - tail;
      if (available) {
        moved = static_cast<uint32_t>(std::min<size_t>(count, available));
        base::ringRead(ring_, header_->ringSize, tail, into, moved);
        setting.emplace(peerSetting());
        header_->tail.store(tail + moved, std::memory_order_release);
        drained = (moved == available);
      }
    }

    if (moved) {
      // Room for the writers, who may be gone, which is no concern of a reader's.
      auto bits = base::kPipeRead | (writable(room()) ? base::kReadinessWritable : 0);
      (void)base::eventSignalPeer(event_.handle(), 0, bits);
      setting.reset();
      if (drained) {
        refresh(base::kReadinessReadable);
      } else {
        pass(base::kPipeWritten, header_->readersWaiting);
      }
      *transferred = moved;
      return 0;
    }

    // Nothing buffered and no writer left, in this process or any other: end of file. A writer's
    // last bytes are in the ring before its end closes, so the ring is looked at once more.
    if (peerClosed()) {
      if (buffered()) {
        continue;
      }
      *transferred = 0;
      return 0;
    }

    if (nonblocking) {
      refresh(base::kReadinessReadable);
      return EAGAIN;
    }
    if (auto error =
            wait(base::kPipeWritten, header_->readersWaiting, [this] { return buffered() != 0; })) {
      return error;
    }
  }
}

// Writes everything, or as much as a reader remains for.
//
// Not just what fits: POSIX requires a blocking write to return once it has written everything, and
// writing more than the ring holds is normal (512 KB through a 64 KB pipe waits for the reader many
// times). A short return would look to callers like silent truncation.
//
// A nonblocking write takes what fits now, and fails with EAGAIN if that is nothing, or if it is
// less than a write of up to kPipeAtomicWrite bytes, which must not be split.
int PipeEnd::write(const void *from, size_t count, long *transferred) {
  if (!writer_) {
    return EBADF;
  }
  if (!count) {
    *transferred = 0;
    return 0;
  }

  const auto *bytes = static_cast<const uint8_t *>(from);
  const size_t need = (count <= base::kPipeAtomicWrite) ? count : 1;
  size_t done = 0;
  for (;;) {
    uint32_t moved = 0;
    uint32_t left = 0;
    std::optional<Setting> setting;
    {
      SharedLock held(header_->writerLock);
      auto head = header_->head.load(std::memory_order_relaxed);
      auto room = header_->ringSize - (head - header_->tail.load(std::memory_order_acquire));
      if (room >= need) {
        moved = static_cast<uint32_t>(std::min<size_t>(room, count - done));
        base::ringWrite(ring_, header_->ringSize, head, bytes + done, moved);
        setting.emplace(peerSetting());
        header_->head.store(head + moved, std::memory_order_release);
        left = room - moved;
      }
    }

    if (moved) {
      // No reader left. POSIX also raises SIGPIPE, but nothing here delivers unrequested signals,
      // so the error is all (as for a caller ignoring SIGPIPE anywhere). Bytes already written are
      // reported instead if there were any.
      auto signalled =
          base::eventSignalPeer(event_.handle(), 0, base::kReadinessReadable | base::kPipeWritten);
      setting.reset();
      if (signalled == SystemCallError::kPeerClosed) {
        *transferred = static_cast<long>(done);
        return done ? 0 : EPIPE;
      }

      done += moved;
      if (!writable(left)) {
        refresh(base::kReadinessWritable);
      }
      if (left) {
        pass(base::kPipeRead, header_->writersWaiting);
      }
      if ((done == count) || nonblocking) {
        *transferred = static_cast<long>(done);
        return 0;
      }
      continue;
    }

    if (peerClosed()) {
      *transferred = static_cast<long>(done);
      return done ? 0 : EPIPE;
    }

    if (nonblocking) {
      refresh(base::kReadinessWritable);
      return EAGAIN;
    }
    if (auto error = wait(base::kPipeRead, header_->writersWaiting,
                          [this, need] { return room() >= need; })) {
      return error;
    }
  }
}

int PipeEnd::pending(int *bytes) const {
  *bytes = writer_ ? 0 : static_cast<int>(buffered());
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
