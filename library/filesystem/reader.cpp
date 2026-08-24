/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Reading a volume
 *   Desktop File System Library
 **********************************************************/
#include <base/channel.h>
#include <base/handle.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <coroutine>
#include <deque>
#include <filesystem/format.h>
#include <memory>
#include <utility>
#include <vector>

namespace desktop::filesystem {
namespace {

constexpr size_t kPageSize = 0x1000;

// How much one buffer holds. As much as one page fault asks the pager for, so that a request is
// filled in one buffer and supplied in one call. The block driver underneath moves less than this
// per transfer and says how much it moved, which is why every loop here is written around
// `transferred` rather than around asking for the whole thing.
constexpr size_t kBufferSize = 16 * kPageSize;

// How many of them, per pool. Several rather than one, because the driver runs several transfers at
// once and a volume with a single buffer could use none of that, and because the callers here are
// page faults. Each is a pageset, a reservation and a mapping held for as long as the volume is
// mounted, so this is also what one mounted volume costs in address space.
constexpr size_t kBuffers = 4;

// The two pools. A read the format makes draws on the first; a page of the cache being filled holds
// one of the second for as long as the reads that fill it take, and those reads are format reads --
// so one pool would be a fill waiting for a buffer it is itself holding.
constexpr unsigned kReadPool = 0;
constexpr unsigned kFillPool = 1;
constexpr unsigned kPools = 2;

// Somewhere for a read to land before it is looked at. Made at mount rather than per operation,
// because one costs a pageset, a reservation and a mapping.
struct Buffer {
  base::Pageset pages;
  base::Vmar reservation;
  uint8_t *at = nullptr;

  Buffer()
      : pages(base::PagesetRef::create(kBufferSize)),
        reservation(base::Vmar::reserve(kCurrentAddressSpace, kBufferSize)) {
    pages.alloc(0, kBufferSize);
    at = reinterpret_cast<uint8_t *>(
        reservation.map(pages, kBufferSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack,
                        0, reservation.start()));
  }
};

class BufferAwaiter;

// One pool of them: the buffers, which are free, and who is waiting for one.
struct Pool {
  std::vector<std::unique_ptr<Buffer>> buffers;

  // A fixed free list rather than a growable one, because giving a buffer back happens in ~Held, on
  // the way out of a read that may itself be failing.
  size_t free[kBuffers] = {};
  size_t freeCount = 0;

  // Reads with nowhere to land yet, in arrival order. A buffer is handed straight to the front of
  // this rather than marked free, so that a read arriving in between cannot take the one somebody
  // was woken for.
  std::deque<BufferAwaiter *> waiting;

  Pool() {
    buffers.reserve(kBuffers);
    for (size_t index = 0; index < kBuffers; ++index) {
      buffers.push_back(std::make_unique<Buffer>());
      free[freeCount++] = index;
    }
  }
};
} // namespace

// Everything one reader holds, out of line so that the header costs its includers nothing but the
// base library.
struct Reader::State {
  base::Executor &executor;
  ChannelHandle channel;
  base::rpc::Client transport;
  rpc::Block::Client block;
  Pool pools[kPools];

  State(base::Executor &running, ChannelHandle volume)
      : executor(running), channel(volume), transport(running, volume, rpc::Block::kInterfaceId),
        block(transport) {
    transport.start();
  }

  static constexpr size_t kNone = ~size_t{0};

  size_t take(unsigned pool) {
    auto &taken = pools[pool];
    return taken.freeCount ? taken.free[--taken.freeCount] : kNone;
  }

  void release(unsigned pool, size_t index) noexcept;
};

namespace {

// Waits for a buffer of one pool and answers with its index.
class BufferAwaiter {
public:
  BufferAwaiter(Reader::State &state, unsigned pool) : state_(state), pool_(pool) {}

  bool await_ready() {
    index_ = state_.take(pool_);
    return index_ != Reader::State::kNone;
  }

  void await_suspend(std::coroutine_handle<> handle) {
    handle_ = handle;
    state_.pools[pool_].waiting.push_back(this);
  }

  size_t await_resume() const { return index_; }

  void grant(size_t index) {
    index_ = index;
    state_.executor.ready(handle_);
  }

private:
  Reader::State &state_;
  unsigned pool_;
  std::coroutine_handle<> handle_;
  size_t index_ = Reader::State::kNone;
};
} // namespace

void Reader::State::release(unsigned pool, size_t index) noexcept {
  auto &given = pools[pool];
  if (given.waiting.empty()) {
    given.free[given.freeCount++] = index;
    return;
  }

  auto *next = given.waiting.front();
  given.waiting.pop_front();
  next->grant(index);
}

Held &Held::operator=(Held &&other) noexcept {
  // Swapped rather than given back and then taken over. Whatever this was holding goes back when
  // `other` is destroyed, which is the one place a buffer is ever released and is also why this
  // needs no self-assignment check.
  std::swap(reader_, other.reader_);
  std::swap(pool_, other.pool_);
  std::swap(index_, other.index_);
  return *this;
}

Held::~Held() {
  // The analyser reads a coroutine promise's `T value{}` as leaving its members untouched, so every
  // co_return of one of these looks to it like a swap against garbage and the branch below is where
  // it says so. Held has one constructor and it sets all three members; there is nothing here to
  // fix.
  //
  // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.Branch)
  if (reader_) {
    reader_->state_->release(pool_, index_);
  }
}

uint8_t *Held::data() const { return reader_->state_->pools[pool_].buffers[index_]->at; }

const base::PagesetRef &Held::pages() const {
  return reader_->state_->pools[pool_].buffers[index_]->pages;
}

Reader::Reader(base::Executor &executor, ChannelHandle volume)
    : state_(std::make_unique<State>(executor, volume)) {}

Reader::~Reader() = default;

size_t Reader::bufferSize() const { return kBufferSize; }

base::Async<bool> Reader::describe() {
  auto described = co_await state_->block.infoRequest().send();
  if (!described.ok()) {
    co_return false;
  }

  blockSize_ = described.results().getBlockSize();
  blockCount_ = described.results().getBlockCount();
  co_return blockSize_ != 0;
}

base::Async<bool> Reader::readInto(uint64_t block, uint32_t count, const base::PagesetRef &into,
                                   uint64_t offset) {
  for (uint32_t done = 0; done < count;) {
    // Duplicated per transfer, because sending a handle gives it away and this pageset is wanted
    // again. The shape that avoids it is a buffer registered once and named by later calls, which
    // drivers/block.capnp names as the thing to add when something does enough of this.
    auto lent = into.duplicate(PagesetRights::kAll);

    auto request = state_->block.readRequest();
    request.setBlock(block + done);
    request.setCount(count - done);
    request.setOffset(offset + uint64_t{done} * blockSize_);
    request.handles.buffer = lent.handle();
    lent.release();

    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return false;
    }

    auto moved = answer.results().getTransferred();
    if (!moved || (moved > count - done)) {
      co_return false;
    }

    done += moved;
  }

  co_return true;
}

base::Async<Held> Reader::read(uint64_t block, uint32_t count) {
  if (!count || (size_t{count} * blockSize_ > kBufferSize)) {
    co_return Held();
  }

  Held held(*this, kReadPool, co_await BufferAwaiter(*state_, kReadPool));
  if (!co_await readInto(block, count, held.pages(), 0)) {
    co_return Held();
  }

  co_return held;
}

base::Async<Held> Reader::claim() {
  co_return Held(*this, kFillPool, co_await BufferAwaiter(*state_, kFillPool));
}
} // namespace desktop::filesystem
