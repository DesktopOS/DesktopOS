#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <map>
#include <media/media.h>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

// A source read ahead of where it is read, on a thread of its own. See
// library/media/README.md#reading-ahead.
namespace desktop::media {
namespace {

// The blocks a source is read ahead in, each one read of it; and how many places in a source
// reading is followed at once, as a film's pictures and its sound are read from two, which a file
// that keeps them apart has far apart.
constexpr uint64_t kBlock = 256 * 1024;
constexpr size_t kPlaces = 4;

class Ahead : public ReadAhead {
public:
  explicit Ahead(std::shared_ptr<Source> source)
      : source_(std::move(source)), length_(source_->length()), thread_([this] { serve(); }) {}

  ~Ahead() override {
    {
      std::lock_guard guard(lock_);
      stopping_ = true;
    }
    wanted_.notify_all();
    thread_.join();
  }

  Ahead(const Ahead &) = delete;
  Ahead &operator=(const Ahead &) = delete;

  uint64_t length() const override { return length_; }

  void window(uint64_t bytes) override {
    {
      std::lock_guard guard(lock_);
      window_ = bytes;
      forget();
    }
    wanted_.notify_all();
  }

  bool read(uint64_t offset, void *into, size_t size) const override {
    if (offset > length_ || size > length_ - offset) {
      return false;
    }
    auto *bytes = static_cast<uint8_t *>(into);
    std::unique_lock held(lock_);
    if (!window_) {
      held.unlock();
      return source_->read(offset, into, size);
    }
    follow(offset, offset + size);
    wanted_.notify_all();

    // What was read ahead is copied, what is being read is waited for, and the rest, as far as the
    // next block, is read from the source itself without holding the lock.
    uint64_t done = 0;
    while (done < size) {
      auto at = offset + done;
      auto index = at / kBlock;
      if (auto found = blocks_.find(index); found != blocks_.end()) {
        auto block = found->second;
        if (!block->ready) {
          arrived_.wait(held, [&] { return block->ready || block->failed; });
        }
        if (block->ready) {
          auto from = at - index * kBlock;
          auto taken = std::min<uint64_t>(size - done, block->bytes.size() - from);
          std::memcpy(bytes + done, block->bytes.data() + from, taken);
          done += taken;
          continue;
        }
      }
      auto until = std::min<uint64_t>(size - done, (index + 1) * kBlock - at);
      held.unlock();
      if (!source_->read(at, bytes + done, until)) {
        return false;
      }
      held.lock();
      done += until;
    }
    return true;
  }

private:
  struct Block {
    std::vector<uint8_t> bytes;
    bool ready = false;
    bool failed = false;
  };

  // A place reading goes on: where the last read there ended, and when that was.
  struct Place {
    uint64_t at = 0;
    uint64_t used = 0;
  };

  // Moves the place whose window holds a read at [from, to), or follows a new place, in place of
  // the one read least recently; then lets go of the blocks no place reaches. Under lock_.
  void follow(uint64_t from, uint64_t to) const {
    auto near = std::find_if(places_.begin(), places_.end(), [&](const Place &place) {
      return (from + kBlock >= place.at) && (from <= place.at + window_);
    });
    if (near == places_.end()) {
      if (places_.size() >= kPlaces) {
        places_.erase(std::min_element(
            places_.begin(), places_.end(),
            [](const Place &one, const Place &other) { return one.used < other.used; }));
      }
      places_.push_back({});
      near = places_.end() - 1;
    }
    near->at = to;
    near->used = ++uses_;
    moved_ = true;
    forget();
  }

  // Lets go of the blocks read that no place's window reaches, keeping the block before each
  // place, which reading may go back into. Under lock_.
  void forget() const {
    std::erase_if(blocks_, [&](const auto &entry) {
      if (!entry.second->ready) {
        return false;
      }
      auto start = entry.first * kBlock;
      return std::none_of(places_.begin(), places_.end(), [&](const Place &place) {
        return (start + kBlock + kBlock > place.at) && (start < place.at + window_);
      });
    });
  }

  // The next block to read: the first missing one in a place's window, from the place nearest to
  // running out of what was read ahead of it. Under lock_.
  std::optional<uint64_t> wanted() const {
    std::optional<uint64_t> best;
    uint64_t nearest = 0;
    for (const auto &place : places_) {
      auto end = std::min(length_, place.at + window_);
      for (auto index = place.at / kBlock; index * kBlock < end; ++index) {
        if (blocks_.count(index)) {
          continue;
        }
        auto ahead = std::max(index * kBlock, place.at) - place.at;
        if (!best || (ahead < nearest)) {
          best = index;
          nearest = ahead;
        }
        break;
      }
    }
    return best;
  }

  // The thread: reads the block wanted next, and waits while none is. A block that cannot be read
  // is left to the reads that reach it, and nothing more is read ahead until reading moves.
  void serve() {
    std::unique_lock held(lock_);
    for (;;) {
      wanted_.wait(held, [&] { return stopping_ || (window_ && moved_ && wanted()); });
      if (stopping_) {
        return;
      }
      auto index = *wanted();
      auto block = std::make_shared<Block>();
      blocks_[index] = block;
      auto start = index * kBlock;
      auto size = static_cast<size_t>(std::min(kBlock, length_ - start));
      held.unlock();
      std::vector<uint8_t> bytes(size);
      auto ok = source_->read(start, bytes.data(), size);
      held.lock();
      if (ok) {
        block->bytes = std::move(bytes);
        block->ready = true;
      } else {
        block->failed = true;
        blocks_.erase(index);
        moved_ = false;
      }
      arrived_.notify_all();
    }
  }

  std::shared_ptr<Source> source_;
  uint64_t length_;

  // Everything below is shared between the thread and readers, under lock_: the blocks read or
  // being read, by index; the places followed; how many reads there have been; whether reading
  // moved since a block could not be read; how far ahead of each place to read; and whether the
  // thread is to stop.
  mutable std::mutex lock_;
  mutable std::condition_variable wanted_;
  mutable std::condition_variable arrived_;
  mutable std::map<uint64_t, std::shared_ptr<Block>> blocks_;
  mutable std::vector<Place> places_;
  mutable uint64_t uses_ = 0;
  mutable bool moved_ = true;
  uint64_t window_ = 0;
  bool stopping_ = false;

  // Declared last, so it starts once everything it uses is made.
  std::thread thread_;
};
} // namespace

std::shared_ptr<ReadAhead> readAhead(std::shared_ptr<Source> source) {
  if (!source) {
    return nullptr;
  }
  try {
    return std::make_shared<Ahead>(std::move(source));
  } catch (const std::exception &) {
    return nullptr;
  }
}
} // namespace desktop::media
