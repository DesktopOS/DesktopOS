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
#include <base/process.h>
#include <base/readiness.h>
#include <base/ring.h>
#include <base/system/attention.h>
#include <base/system/event.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <new>
#include <optional>
#include <signal.h>
#include <string.h>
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
constexpr uint32_t kRingSize = base::kTerminalRingSize;

// The line being edited, copied out of the pages for a run of the discipline, where no other holder
// can change it, and back once it has finished. The length is bounded as it is copied, to what the
// discipline makes one, which leaves room for its newline.
terminal::EditedLine takeLine(const base::TerminalLine &shared) {
  terminal::EditedLine line;
  line.length = std::min(shared.length.load(std::memory_order_relaxed), terminal::kMaximumLine - 1);
  memcpy(line.bytes, shared.bytes, line.length);
  return line;
}

void putLine(base::TerminalLine &shared, const terminal::EditedLine &line) {
  memcpy(shared.bytes, line.bytes, line.length);
  shared.length.store(line.length, std::memory_order_relaxed);
}

// The input ring as the line discipline sees it. Used holding the discipline lock, which makes this
// the only writer; `readerLocked` says whether the input ring's reader lock is held too, which
// dropping or taking back what is queued needs.
class InputRing : public terminal::InputQueue {
public:
  InputRing(base::PseudoterminalHeader &header, uint8_t *bytes, bool readerLocked)
      : header_(header), bytes_(bytes), readerLocked_(readerLocked) {}

  size_t room() const override {
    auto &ring = header_.input;
    return kRingSize - base::ringUsed(ring.head.load(std::memory_order_relaxed),
                                      ring.tail.load(std::memory_order_acquire), kRingSize);
  }

  // No more than room(), so no more than the ring holds.
  void add(std::string_view bytes) override {
    auto &ring = header_.input;
    auto head = ring.head.load(std::memory_order_relaxed);
    base::ringWrite(bytes_, kRingSize, head, bytes.data(), static_cast<uint32_t>(bytes.size()));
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
    auto used = base::ringUsed(head, tail, kRingSize);
    std::string bytes(used, '\0');
    base::ringRead(bytes_, kRingSize, tail, bytes.data(), used);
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

TerminalEnd::~TerminalEnd() {
  // The master going is a hang-up, as the slave's holders also see it as the end of their input.
  if (master_) {
    notify(kSignalHangUp);
  }
}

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

  // The layout is pseudoterminal.h's, never the pages', so only the pages' own size needs checking.
  auto size = static_cast<size_t>(about.pageset.size);
  if (size < kPagesSize) {
    return false;
  }

  try {
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
    header_ = reinterpret_cast<base::PseudoterminalHeader *>(mapping_.map(
        pages_, size, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0, mapping_.start()));
  } catch (...) {
    return false;
  }

  if (header_->kind != base::SharedStreamKind::kTerminal) {
    return false;
  }
  input_ = reinterpret_cast<uint8_t *>(header_) + base::kPseudoterminalHeaderSize;
  output_ = input_ + kRingSize;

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

int TerminalEnd::setSession(ProcessHandle process) {
  base::Process kept;
  if (process.isValid()) {
    ProcessHandle duplicate;
    if (auto error =
            base::handleDuplicate(process,
                                  HandleRights(ProcessRights::kAttention | ProcessRights::kObserve |
                                               ProcessRights::kDuplicate),
                                  &duplicate);
        error != SystemCallError::kSuccess) {
      return errnoOf(error);
    }
    kept = base::Process(duplicate);
  }

  std::lock_guard held(sessionLock_);
  session_ = std::move(kept);
  return 0;
}

void TerminalEnd::notify(uint32_t events) {
  std::lock_guard held(sessionLock_);
  if (session_.valid()) {
    (void)base::attentionPost(session_.handle(), events);
  }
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
  return writeOutput(static_cast<const char *>(from), count, transferred);
}

// A terminal that has gone is EIO rather than EPIPE, as a hangup is. See services/output.md.
int TerminalEnd::writeOutput(const char *from, size_t count, long *transferred) {
  auto mode = base::decodeTerminalMode(header_->mode.load(std::memory_order_acquire));
  if (!mode.endsLines() || !memchr(from, '\n', count)) {
    return writeRing(output(), from, count, transferred, nonblocking, EIO);
  }

  // A piece at a time, each written whole where the ring takes a write whole, so that lines of two
  // programs are not mixed.
  size_t done = 0;
  while (done < count) {
    char bytes[base::kPipeAtomicWrite];
    size_t length = 0;
    auto next = done;
    for (; next < count; ++next) {
      auto line = from[next] == '\n';
      if (length + (line ? 2 : 1) > sizeof(bytes)) {
        break;
      }
      if (line) {
        bytes[length++] = '\r';
      }
      bytes[length++] = from[next];
    }
    long moved = 0;
    if (auto error = writeRing(output(), bytes, length, &moved, nonblocking, EIO)) {
      if (!done) {
        return error;
      }
      break;
    }
    done = next;
  }
  *transferred = static_cast<long>(done);
  return 0;
}

int TerminalEnd::readInput(void *into, size_t count, long *transferred) {
  auto &ring = header_->input;
  for (;;) {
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
      auto buffered = base::ringUsed(ring.head.load(std::memory_order_acquire), tail, kRingSize);
      auto limit = buffered;
      auto mode = base::decodeTerminalMode(header_->mode.load(std::memory_order_relaxed));
      auto line = false;
      auto end = header_->endTail.load(std::memory_order_relaxed);
      if (mode.canonical) {
        if (end == header_->endHead.load(std::memory_order_acquire)) {
          limit = 0;
        } else {
          limit = std::min(header_->ends[end % base::kTerminalLineEnds] - tail, buffered);
          line = true;
        }
      }

      if (line && !limit) {
        header_->endTail.store(end + 1, std::memory_order_release);
        emptyLine = true;
      } else if (limit) {
        moved = static_cast<uint32_t>(std::min<size_t>(count, limit));
        base::ringRead(input_, kRingSize, tail, into, moved);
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
            event_, base::kPipeWritten, ring.readersWaiting, [this] { return inputReady(); },
            base::kTerminalReading)) {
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
    uint32_t signals = 0;
    auto added = false;
    auto ready = false;
    auto endsLines = false;
    size_t taken = 0;
    std::optional<Setting> setting;
    {
      SharedLock held(header_->disciplineLock);
      setting.emplace(header_->input.readable);
      InputRing queue(*header_, input_, false);
      auto mode = base::decodeTerminalMode(header_->mode.load(std::memory_order_relaxed));
      endsLines = mode.endsLines();
      auto line = takeLine(header_->line);
      taken = terminal::Discipline::accept(
          mode, line, queue, std::string_view(bytes + done, count - done), echoed, signals);
      putLine(header_->line, line);
      added = queue.added();
      ready = inputReady();
    }

    if (added && ready) {
      (void)base::eventSignalPeer(event_.handle(), 0,
                                  base::kPipeWritten | base::kReadinessReadable);
    }
    setting.reset();

    if (signals) {
      notify(signals);

      // What was queued is gone, so there is room again.
      (void)base::eventSignal(event_.handle(), 0, base::kPipeRead | base::kReadinessWritable);
    }
    if (!writableRoom(input().room())) {
      refresh(event_, header_->input.writable, base::kReadinessWritable,
              [this] { return writableRoom(input().room()); });
    }
    if (!echoed.empty()) {
      echo(endsLines ? terminal::Discipline::processed(echoed) : echoed);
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
    auto room =
        kRingSize - base::ringUsed(head, ring.tail.load(std::memory_order_acquire), kRingSize);
    moved = static_cast<uint32_t>(std::min<size_t>(room, bytes.size()));
    if (moved) {
      base::ringWrite(output_, kRingSize, head, bytes.data(), moved);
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
    auto line = takeLine(header_->line);
    terminal::Discipline::change(
        base::decodeTerminalMode(header_->mode.load(std::memory_order_relaxed)), mode, line, queue);
    putLine(header_->line, line);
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
  // Only the master's process has the session to tell; a change from the slave end tells nobody.
  if (master_) {
    notify(kSignalWindowChange);
  }
}

bool TerminalEnd::describes() const { return header_->describes.load(std::memory_order_relaxed); }

void TerminalEnd::setDescribes(bool describes) {
  header_->describes.store(describes, std::memory_order_relaxed);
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

void Pseudoterminal::setDescribes(bool describes) { ends_->master->setDescribes(describes); }

int Pseudoterminal::setSession(ProcessHandle process) { return ends_->master->setSession(process); }

void Pseudoterminal::hangUp() {
  ends_->master->notify(kSignalHangUp);
  (void)ends_->master->setSession({});
}

TerminalSettings Pseudoterminal::mode() const { return ends_->master->mode(); }

bool Pseudoterminal::takeReading() { return ends_->master->takeReading(); }

EventRef Pseudoterminal::event() const { return ends_->master->event(); }
} // namespace desktop::base
