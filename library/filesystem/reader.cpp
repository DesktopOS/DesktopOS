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
#include <base/trace.h>
#include <base/vmar.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <coroutine>
#include <cstring>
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

// Reads already made, kept because a format asks for the same blocks over and over. Both of them
// walk from a root for every operation -- desktopfs down its object table, fat along its allocation
// table -- so the blocks near that root are read once per path component of every call. A test run
// read 2,217 distinct blocks 180,817 times, and each of those was a round trip to the block driver
// and a transfer from the device.
//
// Thirty-two entries take 98% of the repeats and four thousand take 98.8%, because the repeats sit
// at the top of a tree rather than spread over the volume. So the size below buys a hit rate; it is
// not an attempt to hold a working set, and growing it is not what would make it hit more.
constexpr size_t kCacheEntries = 32;

// What may go in one. Metadata is read a filesystem block at a time, and a stream read is as much
// as a whole buffer holds -- so this is above the first and well below the second, because caching
// stream bytes would evict the metadata with bytes nothing asks for twice.
constexpr size_t kCacheableBytes = 8192;

struct CacheEntry {
  uint64_t block = 0;

  // Zero for an entry holding nothing, which is what a write that overlapped it leaves behind.
  uint32_t count = 0;
  uint64_t stamp = 0;
  std::vector<uint8_t> bytes;
};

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
  base::Channel channel;
  base::rpc::Client transport;
  rpc::Block::Client block;
  Pool pools[kPools];
  bool active = true;

  CacheEntry cache[kCacheEntries];
  uint64_t stamp = 0;

  // Bumped by every write. A read that was in flight across one cannot be cached, because what the
  // device answered it with and what the volume now holds are not decidably the same thing.
  uint64_t writes = 0;

  CacheEntry *cached(uint64_t block, uint32_t count);
  void cacheStore(uint64_t block, uint32_t count, const uint8_t *from, size_t length);
  void cacheDrop(uint64_t block, uint32_t count);

  State(base::Executor &running, ChannelHandle volume)
      : executor(running), channel(base::ChannelRef(volume)),
        transport(running, channel.handle(), rpc::Block::kInterfaceId), block(transport) {
    transport.start();
  }

  static constexpr size_t kNone = ~size_t{0};

  size_t take(unsigned pool) {
    auto &taken = pools[pool];
    return taken.freeCount ? taken.free[--taken.freeCount] : kNone;
  }

  void release(unsigned pool, size_t index) noexcept;
};

// Exactly the read that was made, rather than any read covering it. A format asks for a block the
// same way every time -- one call site, one length -- so matching the length as well costs nothing
// and saves this from having to know what a subrange of a transfer means.
CacheEntry *Reader::State::cached(uint64_t block, uint32_t count) {
  for (auto &entry : cache) {
    if (entry.count && (entry.block == block) && (entry.count == count)) {
      entry.stamp = ++stamp;
      return &entry;
    }
  }

  return nullptr;
}

// Least recently used, and an empty entry before any of them. Nothing is evicted for being old:
// thirty-two entries against a volume is small enough that a linear pass is cheaper than a
// structure that would have to be kept ordered.
void Reader::State::cacheStore(uint64_t block, uint32_t count, const uint8_t *from, size_t length) {
  auto *victim = &cache[0];
  for (auto &entry : cache) {
    if (!entry.count) {
      victim = &entry;
      break;
    }

    if (entry.stamp < victim->stamp) {
      victim = &entry;
    }
  }

  // A cache is what a volume can do without. Under memory pressure the allocation this needs is one
  // the pager wants more, and dropping the entry is the whole of the recovery.
  try {
    victim->bytes.assign(from, from + length);
  } catch (const std::bad_alloc &) {
    victim->count = 0;
    return;
  }

  victim->block = block;
  victim->count = count;
  victim->stamp = ++stamp;
}

// Everything a write touches, whether or not the write is an overwrite. desktopfs writes new blocks
// rather than changing old ones, so this mostly fires on a block that has been freed and handed out
// again -- which is the case that would otherwise serve the previous owner's bytes.
//
// The capacity is kept. An entry that has just been invalidated is one the next store is likely to
// want, and giving the memory back only to ask for it again is two allocations for nothing.
void Reader::State::cacheDrop(uint64_t block, uint32_t count) {
  ++writes;

  for (auto &entry : cache) {
    if (entry.count && (entry.block < block + count) && (block < entry.block + entry.count)) {
      entry.count = 0;
    }
  }
}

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
  if (!state_->active) {
    co_return false;
  }

  auto described = co_await state_->block.infoRequest().send();
  if (!described.ok()) {
    co_return false;
  }

  blockSize_ = described.results().getBlockSize();
  blockCount_ = described.results().getBlockCount();

  // What the device says about itself, which is the innermost of the reasons a volume may not be
  // written to. A mount can refuse for reasons of its own above this; nothing can allow it against
  // this.
  readOnly_ = described.results().getReadOnly();
  co_return blockSize_ != 0;
}

// What one transfer asks for, whichever direction it goes in. A read and a write are two generated
// types rather than one with a field in it, so the loop below cannot be written once by holding a
// request -- but everything a request has to say can be, and this is it.
//
// The buffer is duplicated per transfer, because sending a handle gives it away and this pageset is
// wanted again. The shape that avoids it is a buffer registered once and named by later calls,
// which drivers/block.capnp names as the thing to add when something does enough of this.
template <typename Request>
static void describeTransfer(Request &request, uint64_t block, uint32_t count, uint64_t offset,
                             const base::PagesetRef &buffer) {
  auto lent = buffer.duplicate(PagesetRights::kAll);
  request.setBlock(block);
  request.setCount(count);
  request.setOffset(offset);
  request.handles.buffer = lent.handle();
  lent.release();
}

base::Async<bool> Reader::transfer(uint64_t block, uint32_t count, const base::PagesetRef &buffer,
                                   uint64_t offset, bool writing) {
  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kBlock, "transfer");
  base::traceCounter(desktop::TraceCategory::kBlock, "transferBlocks", count);
  if (!state_->active) {
    co_return false;
  }

  // Before the write goes rather than after it lands. What is on the volume is in doubt from the
  // moment the request is sent, and an entry answering from the old bytes in between is the one
  // thing this cache must never do.
  if (writing) {
    state_->cacheDrop(block, count);
  }

  // One loop for both directions. Written twice it would be two places for the bounds arithmetic to
  // be wrong in, and a test that reads would exercise only one of them -- which is the reasoning
  // the block driver's own transfer() gives for the same shape.
  for (uint32_t done = 0; done < count;) {
    auto at = block + done;
    auto left = count - done;
    auto into = offset + uint64_t{done} * blockSize_;

    uint32_t moved = 0;
    if (writing) {
      auto request = state_->block.writeRequest();
      describeTransfer(request, at, left, into, buffer);

      auto answer = co_await request.send();
      if (!answer.ok()) {
        co_return false;
      }

      moved = answer.results().getTransferred();
    } else {
      auto request = state_->block.readRequest();
      describeTransfer(request, at, left, into, buffer);

      auto answer = co_await request.send();
      if (!answer.ok()) {
        co_return false;
      }

      moved = answer.results().getTransferred();
    }

    if (!state_->active) {
      co_return false;
    }

    if (!moved || (moved > left)) {
      co_return false;
    }

    done += moved;
  }

  co_return true;
}

base::Async<bool> Reader::readInto(uint64_t block, uint32_t count, const base::PagesetRef &into,
                                   uint64_t offset) {
  return transfer(block, count, into, offset, false);
}

base::Async<bool> Reader::writeFrom(uint64_t block, uint32_t count, const base::PagesetRef &from,
                                    uint64_t offset) {
  if (readOnly_) {
    co_return false;
  }

  co_return co_await transfer(block, count, from, offset, true);
}

base::Async<bool> Reader::write(uint64_t block, uint32_t count, const Held &held) {
  if (!count || (size_t{count} * blockSize_ > kBufferSize)) {
    co_return false;
  }

  co_return co_await writeFrom(block, count, held.pages(), 0);
}

// The one path that goes through the cache. readInto below fills a page of the file cache, which is
// as much as a buffer holds of bytes read once and held by the pager afterwards -- so it has both
// nothing to gain here and everything already in it to lose.
base::Async<Held> Reader::read(uint64_t block, uint32_t count) {
  if (!count || (size_t{count} * blockSize_ > kBufferSize)) {
    co_return Held();
  }

  auto length = size_t{count} * blockSize_;
  auto cacheable = length <= kCacheableBytes;

  // A buffer even for a hit, because what a caller is given is a Held and the bytes have to be
  // somewhere it can keep. The copy is what a round trip to another process cost instead.
  Held held(*this, kReadPool, co_await BufferAwaiter(*state_, kReadPool));

  if (cacheable) {
    if (const auto *entry = state_->cached(block, count)) {
      memcpy(held.data(), entry->bytes.data(), length);
      co_return held;
    }
  }

  auto writes = state_->writes;
  if (!co_await readInto(block, count, held.pages(), 0)) {
    co_return Held();
  }

  if (cacheable && (state_->writes == writes)) {
    state_->cacheStore(block, count, held.data(), length);
  }

  co_return held;
}

base::Async<bool> Reader::flush() {
  if (!state_->active) {
    co_return false;
  }

  // A read-only volume has nothing outstanding to make durable, and answering true saves every
  // caller a special case for the mount it is least likely to be testing.
  if (readOnly_) {
    co_return true;
  }

  auto answer = co_await state_->block.flushRequest().send();
  co_return answer.ok() || (answer.status() == SystemCallError::kNoCall);
}

base::Async<bool> Reader::zero(uint64_t block, uint32_t count) {
  if (!state_->active) {
    co_return false;
  }

  if (!count) {
    co_return true;
  }

  // The read pool rather than the fill pool, because filling a page of the cache holds one of those
  // for its whole life and this is called from underneath one.
  Held held(*this, kReadPool, co_await BufferAwaiter(*state_, kReadPool));
  memset(held.data(), 0, kBufferSize);

  auto most = static_cast<uint32_t>(kBufferSize / blockSize_);
  for (uint32_t done = 0; done < count;) {
    auto want = count - done;
    if (want > most) {
      want = most;
    }

    if (!co_await writeFrom(block + done, want, held.pages(), 0)) {
      co_return false;
    }

    done += want;
  }

  co_return true;
}

base::Async<Held> Reader::claim() {
  if (!state_->active) {
    co_return Held();
  }
  co_return Held(*this, kFillPool, co_await BufferAwaiter(*state_, kFillPool));
}

void Reader::cancel() {
  state_->active = false;
  state_->channel = {};
}
} // namespace desktop::filesystem
