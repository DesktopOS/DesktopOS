/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pseudoterminal ends in the descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#include "terminals.h"

#include "discipline.h"

#include <abi-bits/errno.h>
#include <algorithm>
#include <base/readiness.h>
#include <base/ring.h>
#include <base/signal.h>
#include <base/system/attention.h>
#include <base/system/event.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <new>
#include <optional>
#include <signal.h>
#include <string>

namespace desktop::files {
namespace {

int errnoOf(SystemCallError error) {
  return (error == SystemCallError::kNoMemory) ? ENOMEM : EMFILE;
}

uint64_t idOf(Handle handle) {
  ObjectInfo info{};
  return (base::objectInfo(handle, &info) == SystemCallError::kSuccess) ? info.id : 0;
}

// What a holder may do with the pages, as for a pipe: map them to read and write, and pass them on.
constexpr auto kPageRights = PagesetRights::kDuplicate | PagesetRights::kTransfer |
                             PagesetRights::kObserve | PagesetRights::kRead | PagesetRights::kWrite;

constexpr size_t kPagesSize = base::kPseudoterminalHeaderSize + 2 * base::kTerminalRingSize;

// The input ring as the line discipline sees it. Used holding the discipline lock, which makes this
// the only writer; `readerLocked` says whether the input ring's reader lock is held too, which
// dropping or taking back what is queued needs.
class InputRing : public terminal::InputQueue {
public:
  InputRing(base::PseudoterminalHeader &header, uint8_t *bytes, bool readerLocked)
      : header_(header), bytes_(bytes), readerLocked_(readerLocked) {}

  size_t room() const override {
    auto &ring = header_.input;
    return ring.size -
           (ring.head.load(std::memory_order_relaxed) - ring.tail.load(std::memory_order_acquire));
  }

  void add(std::string_view bytes) override {
    auto &ring = header_.input;
    auto head = ring.head.load(std::memory_order_relaxed);
    base::ringWrite(bytes_, ring.size, head, bytes.data(), static_cast<uint32_t>(bytes.size()));
    ring.head.store(head + static_cast<uint32_t>(bytes.size()), std::memory_order_release);
    added_ = true;
  }

  bool endLine() override {
    if (!canEndLine()) {
      return false;
    }
    auto end = header_.endHead.load(std::memory_order_relaxed);
    header_.ends[end % base::kTerminalLineEnds] =
        header_.input.head.load(std::memory_order_relaxed);
    header_.endHead.store(end + 1, std::memory_order_release);
    added_ = true;
    return true;
  }

  bool canEndLine() const override {
    return header_.endHead.load(std::memory_order_relaxed) -
               header_.endTail.load(std::memory_order_acquire) <
           base::kTerminalLineEnds;
  }

  void discard() override {
    std::optional<SharedLock> held;
    if (!readerLocked_) {
      held.emplace(header_.input.readerLock);
    }
    header_.input.tail.store(header_.input.head.load(std::memory_order_relaxed),
                             std::memory_order_release);
    header_.endTail.store(header_.endHead.load(std::memory_order_relaxed),
                          std::memory_order_release);
  }

  std::string drain() override {
    std::optional<SharedLock> held;
    if (!readerLocked_) {
      held.emplace(header_.input.readerLock);
    }
    auto &ring = header_.input;
    auto tail = ring.tail.load(std::memory_order_relaxed);
    auto head = ring.head.load(std::memory_order_relaxed);
    std::string bytes(head - tail, '\0');
    base::ringRead(bytes_, ring.size, tail, bytes.data(), head - tail);
    ring.tail.store(head, std::memory_order_release);
    header_.endTail.store(header_.endHead.load(std::memory_order_relaxed),
                          std::memory_order_release);
    return bytes;
  }

  // Whether anything was added, which may have made a read possible.
  bool added() const { return added_; }

private:
  base::PseudoterminalHeader &header_;
  uint8_t *bytes_;
  bool readerLocked_;
  bool added_ = false;
};
} // namespace

TerminalEnd::TerminalEnd(base::Pageset pages, base::Event event)
    : pages_(std::move(pages)), event_(std::move(event)) {}

bool TerminalEnd::attach() {
  if (!pages_.valid() || !event_.valid()) {
    return false;
  }

  ObjectInfo about{};
  if ((base::objectInfo(pages_.handle(), &about) != SystemCallError::kSuccess) ||
      (about.type != ObjectType::kPageset)) {
    return false;
  }
  identity_ = about.id;
  auto size = static_cast<size_t>(about.pageset.size);
  if (size < base::kPseudoterminalHeaderSize) {
    return false;
  }

  try {
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
    header_ = reinterpret_cast<base::PseudoterminalHeader *>(mapping_.map(
        pages_, size, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0, mapping_.start()));
  } catch (...) {
    return false;
  }

  auto fits = [size](const base::RingHeader &ring) {
    return (ring.offset >= sizeof(base::PseudoterminalHeader)) && ring.size &&
           !(ring.size & (ring.size - 1)) && (uint64_t{ring.offset} + ring.size <= size);
  };
  if ((header_->kind != base::SharedStreamKind::kTerminal) || !fits(header_->input) ||
      !fits(header_->output)) {
    return false;
  }
  auto *base = reinterpret_cast<uint8_t *>(header_);
  input_ = base + header_->input.offset;
  output_ = base + header_->output.offset;

  // Interrupts and window changes from before this process held the end are not its to hear of.
  seenInterrupts_ = header_->interrupts.load(std::memory_order_acquire);
  seenWindowChanges_ = header_->windowChanges.load(std::memory_order_acquire);

  auto id = idOf(event_.handle());
  master_ = id && (id == header_->masterEvent);
  return id && (master_ || (id == header_->slaveEvent));
}

int TerminalEnd::create(std::shared_ptr<TerminalEnd> &master, std::shared_ptr<TerminalEnd> &slave) {
  EventHandle masterEnd;
  EventHandle slaveEnd;
  if (auto error = base::eventCreate(&masterEnd, &slaveEnd); error != SystemCallError::kSuccess) {
    return errnoOf(error);
  }
  base::Event masterEvent(masterEnd);
  base::Event slaveEvent(slaveEnd);

  // Allocated whole, which costs nothing until a side touches a page.
  PagesetHandle created;
  if (auto error = base::pagesetCreate(kPagesSize, 0, &created);
      error != SystemCallError::kSuccess) {
    return errnoOf(error);
  }
  base::Pageset pages(created);
  if (auto error = base::pagesetAlloc(pages.handle(), 0, kPagesSize);
      error != SystemCallError::kSuccess) {
    return errnoOf(error);
  }

  PagesetHandle second;
  if (auto error = base::handleDuplicate(pages.handle(), kPageRights, &second);
      error != SystemCallError::kSuccess) {
    return errnoOf(error);
  }
  base::Pageset others(second);

  // The header is written through a mapping of its own before either end attaches.
  try {
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, kPagesSize);
    auto *header =
        new (reinterpret_cast<void *>(mapping.map(pages, kPagesSize, MemoryPermissions::kReadWrite,
                                                  MemoryCache::kWriteBack, 0, mapping.start())))
            base::PseudoterminalHeader();
    header->input.offset = base::kPseudoterminalHeaderSize;
    header->input.size = base::kTerminalRingSize;
    header->output.offset = base::kPseudoterminalHeaderSize + base::kTerminalRingSize;
    header->output.size = base::kTerminalRingSize;
    header->masterEvent = idOf(masterEvent.handle());
    header->slaveEvent = idOf(slaveEvent.handle());
    if (!header->masterEvent || !header->slaveEvent) {
      return ENOMEM;
    }
  } catch (...) {
    return ENOMEM;
  }

  try {
    master =
        std::shared_ptr<TerminalEnd>(new TerminalEnd(std::move(pages), std::move(masterEvent)));
    slave = std::shared_ptr<TerminalEnd>(new TerminalEnd(std::move(others), std::move(slaveEvent)));
  } catch (const std::bad_alloc &) {
    return ENOMEM;
  }
  if (!master->attach() || !slave->attach()) {
    return ENOMEM;
  }

  // Both rings start empty, so both ends start writable and neither readable.
  (void)base::eventSignal(master->event_.handle(), 0, base::kReadinessWritable);
  (void)base::eventSignal(slave->event_.handle(), 0, base::kReadinessWritable);
  return 0;
}

std::shared_ptr<TerminalEnd> TerminalEnd::adopt(base::Pageset pages, base::Event event) {
  std::shared_ptr<TerminalEnd> end;
  try {
    end = std::shared_ptr<TerminalEnd>(new TerminalEnd(std::move(pages), std::move(event)));
  } catch (const std::bad_alloc &) {
    return nullptr;
  }
  return end->attach() ? end : nullptr;
}

bool TerminalEnd::inputReady() const {
  auto mode = base::decodeTerminalMode(header_->mode.load(std::memory_order_acquire));
  if (mode.canonical) {
    return header_->endHead.load(std::memory_order_acquire) !=
           header_->endTail.load(std::memory_order_acquire);
  }
  return input().buffered() != 0;
}

bool TerminalEnd::signalWaiting() const {
  return (header_->interrupts.load(std::memory_order_acquire) != seenInterrupts_.load()) ||
         (header_->windowChanges.load(std::memory_order_acquire) != seenWindowChanges_.load());
}

int TerminalEnd::takeSignal() {
  auto seen = seenInterrupts_.load();
  auto now = header_->interrupts.load(std::memory_order_acquire);
  if ((seen != now) && seenInterrupts_.compare_exchange_strong(seen, now)) {
    return SIGINT;
  }
  seen = seenWindowChanges_.load();
  now = header_->windowChanges.load(std::memory_order_acquire);
  if ((seen != now) && seenWindowChanges_.compare_exchange_strong(seen, now)) {
    return SIGWINCH;
  }
  return 0;
}

int TerminalEnd::read(void *into, size_t count, long *transferred) {
  if (!master_) {
    return readInput(into, count, transferred);
  }
  return readRing(output(), into, count, transferred, nonblocking);
}

int TerminalEnd::write(const void *from, size_t count, long *transferred) {
  if (master_) {
    return type(from, count, transferred);
  }
  // A terminal that has gone is EIO rather than EPIPE, as a hangup is. See services/output.md.
  return writeRing(output(), from, count, transferred, nonblocking, EIO);
}

int TerminalEnd::readInput(void *into, size_t count, long *transferred) {
  auto &ring = header_->input;
  for (;;) {
    if (auto owed = takeSignal()) {
      // Others in this process or another may be waiting on the same wake.
      pass(event_, base::kPipeWritten, ring.readersWaiting);

      // The process's action decides what follows, as for any other post: the default ends it for
      // an interrupt, and a caught event waits for the dispatch the EINTR leads to.
      (void)base::attentionPost(kCurrentProcess, base::attentionEventOf(owed));
      return EINTR;
    }
    if (!count) {
      *transferred = 0;
      return 0;
    }

    uint32_t moved = 0;
    bool emptyLine = false;
    bool ready = false;
    std::optional<Setting> setting;
    {
      SharedLock held(ring.readerLock);
      auto tail = ring.tail.load(std::memory_order_relaxed);
      auto limit = ring.head.load(std::memory_order_acquire) - tail;
      auto mode = base::decodeTerminalMode(header_->mode.load(std::memory_order_relaxed));
      auto line = false;
      auto end = header_->endTail.load(std::memory_order_relaxed);
      if (mode.canonical) {
        if (end == header_->endHead.load(std::memory_order_acquire)) {
          limit = 0;
        } else {
          limit = header_->ends[end % base::kTerminalLineEnds] - tail;
          line = true;
        }
      }

      if (line && !limit) {
        header_->endTail.store(end + 1, std::memory_order_release);
        emptyLine = true;
      } else if (limit) {
        moved = static_cast<uint32_t>(std::min<size_t>(count, limit));
        base::ringRead(input_, ring.size, tail, into, moved);
        setting.emplace(ring.writable);
        ring.tail.store(tail + moved, std::memory_order_release);
        if (line && (moved == limit)) {
          header_->endTail.store(end + 1, std::memory_order_release);
        }
      }
      ready = inputReady();
    }

    if (moved || emptyLine) {
      if (moved) {
        auto bits = base::kPipeRead | (writableRoom(input().room()) ? base::kReadinessWritable : 0);
        (void)base::eventSignalPeer(event_.handle(), 0, bits);
      }
      setting.reset();
      if (ready) {
        pass(event_, base::kPipeWritten, ring.readersWaiting);
      } else {
        refresh(event_, ring.readable, base::kReadinessReadable, [this] { return inputReady(); });
      }
      *transferred = moved;
      return 0;
    }

    // The master has gone: a hangup, which reads as the end of input once nothing more is.
    if (peerClosed(event_)) {
      if (inputReady()) {
        continue;
      }
      *transferred = 0;
      return 0;
    }

    if (nonblocking) {
      refresh(event_, ring.readable, base::kReadinessReadable, [this] { return inputReady(); });
      return EAGAIN;
    }
    if (auto error = waitFor(
            event_, base::kPipeWritten, ring.readersWaiting,
            [this] { return inputReady() || signalWaiting(); }, base::kTerminalReading)) {
      return error;
    }
  }
}

int TerminalEnd::type(const void *from, size_t count, long *transferred) {
  if (!count) {
    *transferred = 0;
    return 0;
  }

  const auto *bytes = static_cast<const char *>(from);
  size_t done = 0;
  for (;;) {
    if (peerClosed(event_)) {
      *transferred = static_cast<long>(done);
      return done ? 0 : EIO;
    }

    std::string echoed;
    auto interrupted = false;
    auto added = false;
    auto ready = false;
    size_t taken = 0;
    std::optional<Setting> setting;
    {
      SharedLock held(header_->disciplineLock);
      setting.emplace(header_->input.readable);
      InputRing queue(*header_, input_, false);
      auto mode = base::decodeTerminalMode(header_->mode.load(std::memory_order_relaxed));
      taken = terminal::Discipline::accept(mode, header_->line, queue,
                                           std::string_view(bytes + done, count - done), echoed,
                                           interrupted);
      added = queue.added();
      ready = inputReady();
    }

    uint32_t bits = 0;
    if (interrupted) {
      header_->interrupts.fetch_add(1, std::memory_order_seq_cst);
      bits |= base::kTerminalInterrupted | base::kPipeWritten | base::kReadinessReadable;
    }
    if (added && ready) {
      bits |= base::kPipeWritten | base::kReadinessReadable;
    }
    if (bits) {
      (void)base::eventSignalPeer(event_.handle(), 0, bits);
    }
    setting.reset();

    if (interrupted) {
      // What was queued is gone, so there is room again.
      (void)base::eventSignal(event_.handle(), 0, base::kPipeRead | base::kReadinessWritable);
    }
    if (!writableRoom(input().room())) {
      refresh(event_, header_->input.writable, base::kReadinessWritable,
              [this] { return writableRoom(input().room()); });
    }
    if (!echoed.empty()) {
      echo(echoed);
    }

    done += taken;
    if ((done == count) || (taken && nonblocking)) {
      *transferred = static_cast<long>(done);
      return 0;
    }
    if (nonblocking) {
      return EAGAIN;
    }
    if (auto error = waitFor(event_, base::kPipeRead, header_->input.writersWaiting,
                             [this] { return input().room() != 0; })) {
      if ((error == EINTR) && done) {
        *transferred = static_cast<long>(done);
        return 0;
      }
      return error;
    }
  }
}

void TerminalEnd::echo(std::string_view bytes) {
  auto &ring = header_->output;
  uint32_t moved = 0;
  std::optional<Setting> setting;
  {
    SharedLock held(ring.writerLock);
    auto head = ring.head.load(std::memory_order_relaxed);
    auto room = ring.size - (head - ring.tail.load(std::memory_order_acquire));
    moved = static_cast<uint32_t>(std::min<size_t>(room, bytes.size()));
    if (moved) {
      base::ringWrite(output_, ring.size, head, bytes.data(), moved);
      setting.emplace(ring.readable);
      ring.head.store(head + moved, std::memory_order_release);
    }
  }

  // This end reads the output ring, so the bits are its own.
  if (moved) {
    (void)base::eventSignal(event_.handle(), 0, base::kReadinessReadable | base::kPipeWritten);
  }
}

int TerminalEnd::pending(int *bytes) const {
  *bytes = static_cast<int>(master_ ? output().buffered() : input().buffered());
  return 0;
}

int TerminalEnd::duplicate(PagesetHandle *pages, EventHandle *event) const {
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

base::TerminalSettings TerminalEnd::mode() const {
  return base::decodeTerminalMode(header_->mode.load(std::memory_order_acquire));
}

void TerminalEnd::setMode(const base::TerminalSettings &mode) {
  auto ready = false;
  std::optional<Setting> setting;
  {
    SharedLock discipline(header_->disciplineLock);
    SharedLock readers(header_->input.readerLock);
    setting.emplace(header_->input.readable);
    InputRing queue(*header_, input_, true);
    terminal::Discipline::change(
        base::decodeTerminalMode(header_->mode.load(std::memory_order_relaxed)), mode,
        header_->line, queue);
    header_->mode.store(base::encodeTerminalMode(mode), std::memory_order_seq_cst);
    ready = inputReady();
  }

  // The slave end's readable bit, which a change of discipline can change either way: it is this
  // end's on the slave, and the peer's on the master.
  if (ready) {
    auto bits = base::kReadinessReadable | base::kPipeWritten;
    (void)(master_ ? base::eventSignalPeer(event_.handle(), 0, bits)
                   : base::eventSignal(event_.handle(), 0, bits));
  }
  setting.reset();
  if (!ready && !master_) {
    refresh(event_, header_->input.readable, base::kReadinessReadable,
            [this] { return inputReady(); });
  }
}

void TerminalEnd::windowSize(uint16_t &columns, uint16_t &rows) const {
  auto window = header_->window.load(std::memory_order_acquire);
  columns = static_cast<uint16_t>(window >> 16);
  rows = static_cast<uint16_t>(window);
}

void TerminalEnd::setWindowSize(uint16_t columns, uint16_t rows) {
  auto window = (uint32_t{columns} << 16) | rows;
  if (header_->window.exchange(window, std::memory_order_acq_rel) == window) {
    return;
  }
  header_->windowChanges.fetch_add(1, std::memory_order_seq_cst);
  if (master_) {
    (void)base::eventSignalPeer(event_.handle(), 0, base::kPipeWritten);
  } else {
    // This process has heard, having made the change.
    seenWindowChanges_ = header_->windowChanges.load(std::memory_order_acquire);
    (void)base::eventSignal(event_.handle(), 0, base::kPipeWritten);
  }
}

bool TerminalEnd::takeInterrupt() {
  if (master_) {
    return false;
  }
  (void)base::eventSignal(event_.handle(), base::kTerminalInterrupted, 0);
  auto seen = seenInterrupts_.load();
  auto now = header_->interrupts.load(std::memory_order_seq_cst);
  return (seen != now) && seenInterrupts_.compare_exchange_strong(seen, now);
}

size_t TerminalEnd::room() const { return master_ ? input().room() : output().room(); }

bool TerminalEnd::takeReading() {
  if (!master_) {
    return false;
  }
  (void)base::eventSignal(event_.handle(), base::kTerminalReading, 0);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  return header_->input.readersWaiting.load(std::memory_order_relaxed) != 0;
}

bool TerminalEnd::ended() const { return master_ && peerClosed(event_) && !output().buffered(); }
} // namespace desktop::files

namespace desktop::base {

struct Pseudoterminal::Ends {
  std::shared_ptr<files::TerminalEnd> master;
  std::shared_ptr<files::TerminalEnd> slave;
};

Pseudoterminal::Pseudoterminal(std::unique_ptr<Ends> ends) : ends_(std::move(ends)) {}

Pseudoterminal::~Pseudoterminal() = default;

std::unique_ptr<Pseudoterminal> Pseudoterminal::create() {
  try {
    auto ends = std::make_unique<Ends>();
    if (files::TerminalEnd::create(ends->master, ends->slave)) {
      return nullptr;
    }
    ends->master->nonblocking = true;
    return std::unique_ptr<Pseudoterminal>(new Pseudoterminal(std::move(ends)));
  } catch (const std::bad_alloc &) {
    return nullptr;
  }
}

int Pseudoterminal::slave(PagesetHandle *pages, EventHandle *event) const {
  *pages = PagesetHandle();
  *event = EventHandle();
  return ends_->slave ? ends_->slave->duplicate(pages, event) : EBADF;
}

void Pseudoterminal::releaseSlave() { ends_->slave.reset(); }

size_t Pseudoterminal::type(const void *bytes, size_t count) {
  long taken = 0;
  return ends_->master->write(bytes, count, &taken) ? 0 : static_cast<size_t>(taken);
}

size_t Pseudoterminal::room() const { return ends_->master->room(); }

size_t Pseudoterminal::read(void *into, size_t count) {
  long moved = 0;
  return ends_->master->read(into, count, &moved) ? 0 : static_cast<size_t>(moved);
}

bool Pseudoterminal::ended() const { return !ends_->slave && ends_->master->ended(); }

void Pseudoterminal::setWindowSize(uint16_t columns, uint16_t rows) {
  ends_->master->setWindowSize(columns, rows);
}

TerminalSettings Pseudoterminal::mode() const { return ends_->master->mode(); }

bool Pseudoterminal::takeReading() { return ends_->master->takeReading(); }

EventRef Pseudoterminal::event() const { return ends_->master->event(); }
} // namespace desktop::base
