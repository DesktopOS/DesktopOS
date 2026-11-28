/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs send
 *   Desktop Core Program
 **********************************************************/
#include "desktopformat.h"
#include "stream.h"

#include <algorithm>
#include <base/log.h>
#include <string.h>

// Streams of snapshots: everything a snapshot holds, or what changed in it since an older one. See
// services/storage.md#sending-and-receiving.
//
// A node is never born earlier than what it names, since a change rewrites every node above it. So
// what a snapshot holds that was born after an older one is found by walking only the nodes born
// after it, and an object table block born no later is in the older snapshot too, at the same
// place: a stream costs what changed between the two, not the volume.
namespace desktop::filesystem {
namespace {

// About how much of a stream one Sending::next makes.
constexpr size_t kSendPiece = 256 * 1024;

// How many data blocks are read at once, at most.
constexpr size_t kSendRun = 64;

constexpr uint32_t kSlots = desktopfs::kBlockSize / desktopfs::kObjectHeaderSize;

// How many data blocks a pointer `levels` levels above them covers.
uint64_t spanOf(uint32_t levels) { return uint64_t{1} << (desktopfs::kFanoutShift * levels); }
} // namespace

class DesktopFormat::Sender : public Sending {
public:
  Sender(DesktopFormat &format, Reader &reader, desktopfs::Snapshot to,
         std::optional<desktopfs::Snapshot> from)
      : format_(format), reader_(reader), to_(std::move(to)), from_(std::move(from)) {
    hold(to_.generation);
    if (from_) {
      hold(from_->generation);
    }
  }

  ~Sender() override {
    let(to_.generation);
    if (from_) {
      let(from_->generation);
    }
  }

  Sender(const Sender &) = delete;
  Sender &operator=(const Sender &) = delete;

  // The snapshots' tables, which every object is found through.
  base::Async<bool> open() {
    DesktopFormat::Tree tree;
    if (!co_await format_.readTree(reader_, to_.table, to_.table.blocks(), tree, toTable_)) {
      co_return false;
    }
    if (from_ && !co_await format_.readTree(reader_, from_->table, from_->table.blocks(), tree,
                                            fromTable_)) {
      co_return false;
    }
    co_return true;
  }

  base::Async<bool> next(std::vector<uint8_t> &into) override {
    if (ended_) {
      co_return true;
    }

    auto start = into.size();
    auto digested = start;
    if (!begun_) {
      desktopfs::StreamBegin begin;
      memcpy(begin.volume, format_.superblock_.uuid, sizeof(begin.volume));
      memcpy(begin.snapshot, to_.uuid, sizeof(begin.snapshot));
      if (from_) {
        memcpy(begin.from, from_->uuid, sizeof(begin.from));
      }
      begin.generation = to_.generation;
      begin.time = to_.time;
      begin.name = to_.name;
      desktopfs::writeStreamBegin(into, begin);
      ++records_;
      begun_ = true;
    }

    while (!ended_ && (into.size() - start < kSendPiece)) {
      auto ok = object_ ? co_await sendSome(into) : co_await advance(into);
      if (!ok) {
        co_return false;
      }

      // The end's digest covers everything before it.
      if (finishing_) {
        digest_.add(into.data() + digested, into.size() - digested);
        desktopfs::StreamEnd end;
        end.records = records_;
        digest_.finish(end.digest);
        desktopfs::writeStreamEnd(into, end);
        digested = into.size();
        ended_ = true;
      }
    }

    digest_.add(into.data() + digested, into.size() - digested);
    co_return true;
  }

private:
  void hold(uint64_t generation) { ++format_.sending_[generation]; }
  void let(uint64_t generation) {
    auto known = format_.sending_.find(generation);
    if ((known != format_.sending_.end()) && !--known->second) {
      format_.sending_.erase(known);
    }
  }

  // The bound below which nothing changed: the older snapshot's generation, or zero for a full
  // stream, under which every block was born.
  uint64_t bound() const { return from_ ? from_->generation : uint64_t{0}; }

  // An object table's block, read from its pointer, or zeros for a hole or one past its end.
  base::Async<bool> tableBlock(const std::vector<desktopfs::Pointer> &table, uint64_t index,
                               std::vector<uint8_t> &into) {
    into.assign(desktopfs::kBlockSize, 0);
    if ((index >= table.size()) || !table[static_cast<size_t>(index)].block) {
      co_return true;
    }
    co_return co_await format_.readBlock(reader_, table[static_cast<size_t>(index)], into.data());
  }

  // The header at a slot of a table block read by tableBlock(), if the table that many objects long
  // has one there.
  static bool headerAt(const std::vector<uint8_t> &block, uint64_t count, uint64_t number,
                       desktopfs::ObjectHeader &into) {
    into = {};
    if (number >= count) {
      return false;
    }
    auto at = static_cast<size_t>((number % kSlots) * desktopfs::kObjectHeaderSize);
    return desktopfs::readObjectHeader(block.data() + at, into) &&
           (into.type != desktopfs::kTypeNone);
  }

  // Goes on to the next object that changed, writing its record, or a removal, or once every table
  // block is gone over, ends the stream.
  base::Async<bool> advance(std::vector<uint8_t> &into) {
    auto toCount = to_.table.size / desktopfs::kObjectHeaderSize;
    auto fromCount = from_ ? from_->table.size / desktopfs::kObjectHeaderSize : uint64_t{0};
    auto blocks = std::max(toTable_.size(), fromTable_.size());
    for (;;) {
      if (table_ >= blocks) {
        finishing_ = true;
        co_return true;
      }

      if (!loaded_) {
        // A table block born no later than the older snapshot is the same block there, and so are
        // the objects it holds.
        auto index = static_cast<size_t>(table_);
        auto now = (index < toTable_.size()) ? toTable_[index] : desktopfs::Pointer{};
        auto was = (index < fromTable_.size()) ? fromTable_[index] : desktopfs::Pointer{};
        if (from_ && (now.block == was.block) && (now.birth == was.birth)) {
          ++table_;
          continue;
        }
        if (!co_await tableBlock(toTable_, table_, toBlock_) ||
            !co_await tableBlock(fromTable_, table_, fromBlock_)) {
          co_return false;
        }
        loaded_ = true;
        slot_ = 0;
      }

      while (slot_ < kSlots) {
        auto number = table_ * kSlots + slot_++;
        if (number < desktopfs::kObjectRoot) {
          continue;
        }

        desktopfs::ObjectHeader now;
        desktopfs::ObjectHeader was;
        auto has = headerAt(toBlock_, toCount, number, now);
        auto had = from_ && headerAt(fromBlock_, fromCount, number, was);
        if (!has) {
          if (had) {
            desktopfs::writeStreamRemove(into, number);
            ++records_;
          }
          continue;
        }

        // Another object with the number, or one given another's tree, is sent whole; one changed
        // in any other way, what changed.
        uint16_t how = desktopfs::kStreamChanged;
        if (!had || (was.born != now.born)) {
          how = desktopfs::kStreamNew;
        } else if (now.grafted > bound()) {
          how = desktopfs::kStreamContents;
        } else if (now.changed <= bound()) {
          continue;
        }

        // The root is no volume's own to replace.
        if ((number == desktopfs::kObjectRoot) && (how == desktopfs::kStreamNew)) {
          how = desktopfs::kStreamContents;
        }

        desktopfs::StreamObject object{.number = number, .how = how, .header = now};
        desktopfs::writeStreamObject(into, object);
        ++records_;
        object_ = true;
        header_ = now;
        whole_ = how != desktopfs::kStreamChanged;
        index_ = 0;
        co_return true;
      }

      loaded_ = false;
      ++table_;
    }
  }

  // Collects what of the object's tree from index_ on the stream holds: the data blocks to send,
  // up to kSendRun, and for an object sent changed, the holes in nodes written since the older
  // snapshot, which may have held blocks there. Skips every node born no later than that one.
  base::Async<bool> collect(const desktopfs::Pointer &pointer, uint32_t levels, uint64_t first,
                            std::vector<std::pair<uint64_t, desktopfs::Pointer>> &data,
                            std::vector<desktopfs::StreamHoles> &holes) {
    auto count = header_.blocks();
    auto end = std::min(first + spanOf(levels), count);
    if ((end <= index_) || (data.size() >= kSendRun)) {
      co_return true;
    }

    if (!pointer.block) {
      if (!whole_) {
        auto from = std::max(first, index_);
        if (!holes.empty() && (holes.back().first + holes.back().count == from)) {
          holes.back().count += end - from;
        } else {
          holes.push_back({from, end - from});
        }
      }
      index_ = end;
      co_return true;
    }
    if (!whole_ && (pointer.birth <= bound())) {
      index_ = end;
      co_return true;
    }
    if (!levels) {
      data.emplace_back(first, pointer);
      index_ = first + 1;
      co_return true;
    }

    std::vector<uint8_t> node(desktopfs::kBlockSize);
    if (!co_await format_.readBlock(reader_, pointer, node.data())) {
      co_return false;
    }
    auto span = spanOf(levels - 1);
    for (auto slot = static_cast<uint32_t>((std::max(first, index_) - first) / span);
         (slot < desktopfs::kFanout) && (data.size() < kSendRun); ++slot) {
      auto below = first + slot * span;
      if (below >= count) {
        break;
      }
      if (!co_await collect(desktopfs::readPointer(node.data(), slot), levels - 1, below, data,
                            holes)) {
        co_return false;
      }
    }
    co_return true;
  }

  // The next blocks and holes of the object being sent, which ends it once its tree is gone over.
  base::Async<bool> sendSome(std::vector<uint8_t> &into) {
    std::vector<std::pair<uint64_t, desktopfs::Pointer>> data;
    std::vector<desktopfs::StreamHoles> holes;
    auto count = header_.blocks();
    if (!co_await collect(header_.root, header_.levels, 0, data, holes)) {
      co_return false;
    }

    // A file's data has one copy, read a run at a time; anything else is metadata, which falls back
    // to its copy.
    std::vector<uint8_t> bytes(data.size() * desktopfs::kBlockSize);
    if (header_.type == desktopfs::kTypeFile) {
      std::vector<desktopfs::Pointer> pointers;
      for (const auto &[index, pointer] : data) {
        pointers.push_back(pointer);
      }
      if (!co_await format_.readPointers(reader_, pointers, bytes.data())) {
        co_return false;
      }
    } else {
      for (size_t at = 0; at < data.size(); ++at) {
        if (!co_await format_.readBlock(reader_, data[at].second,
                                        bytes.data() + at * desktopfs::kBlockSize)) {
          co_return false;
        }
      }
    }

    // In order of index, holes and blocks alike.
    size_t hole = 0;
    for (size_t at = 0; at <= data.size(); ++at) {
      auto index = (at < data.size()) ? data[at].first : ~uint64_t{0};
      while ((hole < holes.size()) && (holes[hole].first < index)) {
        desktopfs::writeStreamHoles(into, holes[hole++]);
        ++records_;
      }
      if (at == data.size()) {
        break;
      }
      const auto &pointer = data[at].second;
      desktopfs::StreamBlock block{
          .index = index,
          .flags = pointer.flags,
          .check = desktopfs::check(bytes.data() + at * desktopfs::kBlockSize),
          .bytes = bytes.data() + at * desktopfs::kBlockSize,
      };
      desktopfs::writeStreamBlock(into, block);
      ++records_;
    }

    if (index_ >= count) {
      object_ = false;
    }
    co_return true;
  }

  DesktopFormat &format_;
  Reader &reader_;
  desktopfs::Snapshot to_;
  std::optional<desktopfs::Snapshot> from_;

  // The tables' data blocks.
  std::vector<desktopfs::Pointer> toTable_;
  std::vector<desktopfs::Pointer> fromTable_;

  // Where the stream has got to: the table block gone over, with the two snapshots' contents of it,
  // and the slot of the next object.
  uint64_t table_ = 0;
  bool loaded_ = false;
  std::vector<uint8_t> toBlock_;
  std::vector<uint8_t> fromBlock_;
  uint32_t slot_ = 0;

  // The object being sent, all of it or what changed, and its next data block.
  bool object_ = false;
  desktopfs::ObjectHeader header_;
  bool whole_ = false;
  uint64_t index_ = 0;

  bool begun_ = false;
  bool finishing_ = false;
  bool ended_ = false;
  uint64_t records_ = 0;
  desktopfs::Digest digest_;
};

base::Async<SystemCallError> DesktopFormat::send(Reader &reader, const std::string &name,
                                                 const std::string &from,
                                                 std::unique_ptr<Sending> &into) {
  if (snapshotOf_ || locked_ || superblock_.sealed()) {
    co_return SystemCallError::kNoCall;
  }

  std::vector<desktopfs::Snapshot> kept;
  if (!co_await readSnapshots(reader, kept)) {
    co_return SystemCallError::kUnexpected;
  }
  auto named = [&](const std::string &wanted) {
    return std::find_if(kept.begin(), kept.end(),
                        [&](const desktopfs::Snapshot &one) { return one.name == wanted; });
  };

  auto to = named(name);
  if (to == kept.end()) {
    co_return SystemCallError::kNotFound;
  }
  std::optional<desktopfs::Snapshot> since;
  if (!from.empty()) {
    auto older = named(from);
    if (older == kept.end()) {
      co_return SystemCallError::kNotFound;
    }
    if (older->generation >= to->generation) {
      co_return SystemCallError::kInvalid;
    }
    since = *older;
  }

  // Held from here, so neither can be forgotten while the tables are read.
  auto sender = std::make_unique<Sender>(*this, reader, *to, std::move(since));
  if (!co_await sender->open()) {
    co_return SystemCallError::kUnexpected;
  }
  desktop::base::logInfo("%s sends \"%s\"%s%s.", label_.c_str(), name.c_str(),
                         from.empty() ? "" : " since ", from.c_str());
  into = std::move(sender);
  co_return SystemCallError::kSuccess;
}

bool DesktopFormat::replica(Replica &into) const {
  if (!replica_) {
    return false;
  }
  into.of = "desktopfs:" + desktopfs::formatUuid(replicaOf_);
  into.receiving = receiving_;
  return true;
}
} // namespace desktop::filesystem
