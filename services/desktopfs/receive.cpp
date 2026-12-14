/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs receive
 *   Desktop Core Program
 **********************************************************/
#include "desktopformat.h"
#include "stream.h"

#include <algorithm>
#include <base/log.h>
#include <string.h>

// Receiving a stream another volume sent, into a replica. See
// services/storage.md#sending-and-receiving.
//
// Each record says what an object is to be in the snapshot sent, whatever the replica holds, so a
// stream applied again from its start, as after a stop part way, ends the same. The replica records
// which stream it is receiving before it changes anything, and takes no other until that one ends
// whole, in the snapshot it was sent from.
namespace desktop::filesystem {
namespace {

// How many of a file's blocks are written at once, at most.
constexpr size_t kReceiveRun = 64;

// How many blocks are received between commits, which publish what came so far and let go of the
// block lists of the objects done with.
constexpr uint64_t kReceiveCommit = 8192;

bool sameUuid(const uint8_t *one, const uint8_t *other) {
  return !memcmp(one, other, desktopfs::kUuidSize);
}
} // namespace

// The stream as records, each whole, from what Incoming gives, with the count and digest of those
// read so far that its end is checked against.
class DesktopFormat::Receiver {
public:
  explicit Receiver(Incoming &from) : from_(from) {}

  // The next record: its kind and its bytes, valid until the next call. False at the end of the
  // stream, or if it could not be read or holds what no writer makes (failed()).
  base::Async<bool> next(uint32_t &kind, const uint8_t *&record, size_t &length) {
    for (;;) {
      auto held = buffer_.size() - at_;
      if (held >= desktopfs::kStreamRecordHeader) {
        if (!desktopfs::readStreamRecord(buffer_.data() + at_, held, kind, length)) {
          failed_ = true;
          co_return false;
        }
        if (held >= length) {
          record = buffer_.data() + at_;
          at_ += length;

          // The end's digest covers every record before it.
          if (kind != desktopfs::kStreamEnd) {
            digest_.add(record, length);
            ++records_;
          }
          co_return true;
        }
      }

      // More, after what is left of the buffer moved to its start.
      if (at_) {
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<long>(at_));
        at_ = 0;
      }
      auto before = buffer_.size();
      if (!co_await from_.read(kWanted, buffer_)) {
        failed_ = true;
        co_return false;
      }
      if (buffer_.size() == before) {
        failed_ = !buffer_.empty();
        co_return false;
      }
    }
  }

  bool failed() const { return failed_; }
  uint64_t records() const { return records_; }
  void finish(uint8_t into[desktopfs::kDigestSize]) { digest_.finish(into); }

private:
  static constexpr size_t kWanted = 256 * 1024;

  Incoming &from_;
  std::vector<uint8_t> buffer_;
  size_t at_ = 0;
  bool failed_ = false;
  uint64_t records_ = 0;
  desktopfs::Digest digest_;
};

namespace {

// A block received for the object being received, waiting to be written with the rest of its run.
struct Arrived {
  uint64_t index = 0;
  uint16_t flags = 0;
  desktopfs::Check check;
  std::vector<uint8_t> bytes;
};
} // namespace

base::Async<SystemCallError> DesktopFormat::receive(Reader &reader, Incoming &from,
                                                    const std::function<void()> &starting,
                                                    std::string &snapshot) {
  if (snapshotOf_ || superblock_.sealed()) {
    co_return SystemCallError::kNoCall;
  }
  if (halted_ || locked_ || reader.readOnly()) {
    co_return SystemCallError::kAccessDenied;
  }

  Receiver stream(from);
  uint32_t kind = 0;
  const uint8_t *record = nullptr;
  size_t length = 0;
  desktopfs::StreamBegin begin;
  if (!co_await stream.next(kind, record, length) || (kind != desktopfs::kStreamBegin) ||
      !desktopfs::readStreamBegin(record, length, begin)) {
    co_return SystemCallError::kInvalid;
  }

  // Everything below rewrites directories and objects whole, which nothing else may change
  // meanwhile, and commits as it goes.
  auto naming = co_await naming_->lock();
  auto held = co_await committing_->lock();
  if (converting_ || revert_) {
    co_return SystemCallError::kBusy;
  }
  if (!co_await commitLocked(reader)) {
    co_return SystemCallError::kUnexpected;
  }

  std::vector<desktopfs::Snapshot> kept;
  if (!co_await readSnapshots(reader, kept)) {
    co_return SystemCallError::kUnexpected;
  }
  for (const auto &one : kept) {
    if ((one.name == begin.name) || sameUuid(one.uuid, begin.snapshot)) {
      co_return SystemCallError::kExists;
    }
  }

  // The stream this replica is part way through receiving goes on, from its start; no other is
  // taken until it ends. A full stream goes to a volume holding nothing but its root, which a
  // commit has trimmed its table to, and any other to a replica whose newest snapshot it starts
  // from, which nothing has changed since.
  auto again =
      receiving_ && sameUuid(receivingFrom_, begin.from) && sameUuid(receivingTo_, begin.snapshot);
  if (receiving_ && !again) {
    co_return SystemCallError::kBusy;
  }
  if (begin.full()) {
    if (!again && (!kept.empty() || (nextObject_ > desktopfs::kFirstObject))) {
      co_return SystemCallError::kExists;
    }
  } else if (!replica_ || kept.empty() || !sameUuid(kept.back().uuid, begin.from)) {
    co_return SystemCallError::kNotFound;
  }

  // From here the volume serves nothing it held before, and records the stream before anything
  // changes, so a stop part way leaves a replica that takes only it.
  starting();
  desktop::base::logInfo("%s receives \"%s\"%s.", label_.c_str(), begin.name.c_str(),
                         begin.full() ? ", all of it" : ", what changed since its newest snapshot");
  auto wasReplica = replica_;
  replica_ = true;
  memcpy(replicaOf_, begin.volume, sizeof(replicaOf_));
  receiving_ = true;
  memcpy(receivingFrom_, begin.from, sizeof(receivingFrom_));
  memcpy(receivingTo_, begin.snapshot, sizeof(receivingTo_));
  dirty_ = true;
  if (!co_await commitLocked(reader)) {
    replica_ = wasReplica;
    receiving_ = false;
    co_return SystemCallError::kUnexpected;
  }

  // The object being received, by number and identity, since one received may replace another at
  // the number; and what arrived for it that is not written yet.
  Inode number = 0;
  uint64_t identity = 0;
  std::vector<Arrived> arrived;
  std::vector<std::pair<Inode, uint64_t>> touched;
  uint64_t sinceCommit = 0;
  auto current = [&]() -> Object * {
    auto known = objects_.find(number);
    return (number && (known != objects_.end()) && (known->second->identity == identity) &&
            (known->second->header.type != desktopfs::kTypeNone))
               ? known->second.get()
               : nullptr;
  };

  // Writes what arrived into blocks of its own: a file's in runs, any other's mirrored, as
  // metadata is. Commits first for the room the blocks freed so far make, if it must.
  auto write = [&]() -> base::Async<SystemCallError> {
    if (arrived.empty()) {
      co_return SystemCallError::kSuccess;
    }
    auto *object = current();
    if (!object) {
      co_return SystemCallError::kUnexpected;
    }

    auto metadata = object->header.type != desktopfs::kTypeFile;
    std::vector<uint64_t> places;
    for (auto attempt = 0; places.size() < arrived.size(); ++attempt) {
      places.clear();
      for (size_t at = 0; at < arrived.size(); ++at) {
        uint64_t place = 0;
        if (metadata) {
          place = takeData(object, false, 0, 0, true);
        } else {
          auto index = arrived[at].index;
          auto before = (at && (arrived[at - 1].index + 1 == index)) ? blockAt(places.back())
                        : index ? object->blocks[index - 1].block
                                : uint64_t{0};
          place = takeData(object, false, before ? before + 1 : 0, arrived.size() - at);
        }
        if (!place) {
          break;
        }
        places.push_back(place);
      }
      if (places.size() == arrived.size()) {
        break;
      }
      for (auto place : places) {
        untake(place);
      }
      places.clear();
      if (attempt || pendingFree_.empty()) {
        co_return SystemCallError::kNoMemory;
      }
      if (!co_await commitLocked(reader)) {
        co_return SystemCallError::kUnexpected;
      }
      object = current();
      if (!object) {
        co_return SystemCallError::kUnexpected;
      }
    }

    // Each block under the volume's key at its own place, and its copy at its partner's; runs of
    // places in one transfer each.
    auto buffer = co_await reader.claim();
    if (!buffer || (buffer.size() < arrived.size() * desktopfs::kBlockSize)) {
      for (auto place : places) {
        untake(place);
      }
      co_return SystemCallError::kUnexpected;
    }
    auto key = key_;
    auto transfer = [&](bool copies) -> base::Async<bool> {
      for (size_t at = 0; at < arrived.size();) {
        auto block = [&](size_t which) {
          auto placed = blockAt(places[which]);
          return copies ? partner(placed) : placed;
        };
        if (copies && !(places[at] & kPlaceMirrored)) {
          ++at;
          continue;
        }
        size_t run = 1;
        while ((at + run < arrived.size()) && (block(at + run) == block(at) + run) &&
               (!copies || (places[at + run] & kPlaceMirrored))) {
          ++run;
        }
        if (!co_await reader.writeFrom(deviceBlock(block(at)),
                                       static_cast<uint32_t>(run * perBlock_), buffer,
                                       at * desktopfs::kBlockSize)) {
          co_return false;
        }
        at += run;
      }
      co_return true;
    };
    for (size_t at = 0; at < arrived.size(); ++at) {
      auto *bytes = buffer.data() + at * desktopfs::kBlockSize;
      memcpy(bytes, arrived[at].bytes.data(), desktopfs::kBlockSize);
      encipher(key, blockAt(places[at]), bytes);
    }
    if (!co_await transfer(false) || !co_await transfer(true)) {
      for (auto place : places) {
        untake(place);
      }
      co_return SystemCallError::kUnexpected;
    }

    // In place of what the object had there, with nothing awaited between once each one's run is
    // held. No commit lets go of one meanwhile, since this holds committing_.
    auto held = true;
    for (const auto &block : arrived) {
      object = current();
      held = object && co_await ensure(reader, *object, block.index, block.index + 1);
      if (!held) {
        break;
      }
    }
    object = current();
    if (!held || !object) {
      for (auto place : places) {
        untake(place);
      }
      co_return SystemCallError::kUnexpected;
    }
    for (size_t at = 0; at < arrived.size(); ++at) {
      auto index = arrived[at].index;
      auto mirrored = (places[at] & kPlaceMirrored) != 0;
      give(object->blocks[index]);
      object->blocks.set(
          index,
          {blockAt(places[at]), arrived[at].check, 0,
           static_cast<uint16_t>(arrived[at].flags | (mirrored ? desktopfs::kPointerMirrored : 0)),
           key});
      markChanged(*object, index);
    }
    object->rewritten = true;
    changed(*object);
    sinceCommit += arrived.size();
    arrived.clear();
    co_return SystemCallError::kSuccess;
  };

  // A commit now and then, which publishes what came so far, after which the block lists of the
  // objects done with are let go of, as any loaded to be read are not kept.
  auto settle = [&]() -> base::Async<SystemCallError> {
    if (sinceCommit < kReceiveCommit) {
      co_return SystemCallError::kSuccess;
    }
    sinceCommit = 0;
    if (!co_await commitLocked(reader)) {
      co_return SystemCallError::kUnexpected;
    }
    std::erase_if(touched, [&](const std::pair<Inode, uint64_t> &entry) {
      auto known = objects_.find(entry.first);
      if ((known == objects_.end()) || (known->second->identity != entry.second)) {
        return true;
      }
      auto &object = *known->second;
      if ((entry.first == number) || object.dirty || object.publishing || object.busy ||
          !object.changed.empty()) {
        return false;
      }
      object.header.occupied = object.blocks.count();
      object.header.counted = true;
      object.blocks.clear();
      object.tree = {};
      object.trimmed = kUntrimmed;
      object.listing.reset();
      object.loaded = false;
      return true;
    });
    co_return SystemCallError::kSuccess;
  };

  // An object's records begin: what it was replaced, and the header taken.
  auto start = [&](const desktopfs::StreamObject &arriving) -> base::Async<SystemCallError> {
    // No table this volume could hold reaches past every block of it.
    auto at = arriving.number;
    if (at / (desktopfs::kBlockSize / desktopfs::kObjectHeaderSize) >= superblock_.blockCount) {
      co_return SystemCallError::kBadFormat;
    }
    // Held whole if it goes, or from where what arrives ends if it is only cut short.
    auto *object = co_await objectAt(reader, at);
    auto count = arriving.header.blocks();
    auto keeping = (arriving.how == desktopfs::kStreamChanged) ? count : uint64_t{0};
    if (object && (!co_await load(reader, *object) ||
                   !co_await ensure(reader, *object, keeping,
                                    std::max(object->blocks.size(), treeOf(*object).count)))) {
      co_return SystemCallError::kUnexpected;
    }
    object = co_await objectAt(reader, at);

    if (arriving.how == desktopfs::kStreamNew) {
      // Whatever has the number goes, and the number is taken again, past the end of the table if
      // it must be, with the numbers between free.
      if (object) {
        forgetObject(at, *object);
      }
      if (at < nextObject_) {
        std::erase(freeObjects_, at);
      } else {
        for (auto free = nextObject_; free < at; ++free) {
          giveObject(free);
        }
        nextObject_ = at + 1;
      }
      auto made = std::make_unique<Object>();
      made->header = arriving.header;
      made->loaded = true;
      made->blocks.resize(count);
      made->rewritten = true;
      object = made.get();
      install(at, std::move(made));
    } else {
      // The same object, which the replica has as the snapshot the stream starts from had it.
      if (!object || (object->header.type != arriving.header.type)) {
        desktop::base::logError("%s does not hold object %llu as the stream starts from it.",
                                label_.c_str(), static_cast<unsigned long long>(at));
        co_return SystemCallError::kBadFormat;
      }
      object->blocks.each(keeping, UINT64_MAX,
                          [&](uint64_t index, const desktopfs::Pointer &pointer) {
                            give(pointer);
                            markChanged(*object, index);
                          });
      if (keeping < object->blocks.size()) {
        object->trimmed = std::min(object->trimmed, keeping);
      }
      object->blocks.resize(keeping);
      object->blocks.resize(count);
      object->grafted |= arriving.how == desktopfs::kStreamContents;
      object->rewritten |= (arriving.how == desktopfs::kStreamContents) ||
                           (arriving.header.size != object->header.size);

      auto header = arriving.header;
      header.levels = object->header.levels;
      header.root = object->header.root;
      header.born = object->header.born;
      header.contents = object->header.contents;
      header.changed = object->header.changed;
      header.grafted = object->header.grafted;
      object->header = header;
      object->listing.reset();
    }

    changed(*object);
    number = at;
    identity = object->identity;
    touched.emplace_back(number, identity);
    co_return SystemCallError::kSuccess;
  };

  // Ends the object being received, writing what is left of it.
  auto finish = [&]() -> base::Async<SystemCallError> {
    if (auto status = co_await write(); status != SystemCallError::kSuccess) {
      co_return status;
    }
    number = 0;
    identity = 0;
    co_return co_await settle();
  };

  auto status = SystemCallError::kSuccess;
  auto ended = false;
  while (status == SystemCallError::kSuccess) {
    if (!co_await stream.next(kind, record, length)) {
      status = SystemCallError::kBadFormat;
      break;
    }

    if (kind == desktopfs::kStreamObject) {
      desktopfs::StreamObject arriving;
      status = co_await finish();
      if (status == SystemCallError::kSuccess) {
        status = desktopfs::readStreamObject(record, length, arriving)
                     ? co_await start(arriving)
                     : SystemCallError::kBadFormat;
      }
    } else if (kind == desktopfs::kStreamBlock) {
      desktopfs::StreamBlock block;
      auto *object = current();
      if (!desktopfs::readStreamBlock(record, length, block) || !object ||
          (block.index >= object->blocks.size()) ||
          (desktopfs::check(block.bytes) != block.check)) {
        status = SystemCallError::kBadFormat;
        break;
      }
      arrived.push_back({block.index, block.flags, block.check,
                         std::vector<uint8_t>(block.bytes, block.bytes + desktopfs::kBlockSize)});
      if (arrived.size() >= std::min(kReceiveRun, reader.claimSize() / desktopfs::kBlockSize)) {
        status = co_await write();
        if (status == SystemCallError::kSuccess) {
          status = co_await settle();
        }
      }
    } else if (kind == desktopfs::kStreamHoles) {
      desktopfs::StreamHoles holes;
      status = co_await write();
      auto *object = current();
      if ((status != SystemCallError::kSuccess) ||
          !desktopfs::readStreamHoles(record, length, holes) || !object ||
          (holes.first + holes.count > object->blocks.size())) {
        status = (status != SystemCallError::kSuccess) ? status : SystemCallError::kBadFormat;
        break;
      }
      if (!co_await ensure(reader, *object, holes.first, holes.first + holes.count) ||
          !(object = current())) {
        status = SystemCallError::kUnexpected;
        break;
      }
      std::vector<uint64_t> punched;
      object->blocks.each(holes.first, holes.first + holes.count,
                          [&](uint64_t index, const desktopfs::Pointer &pointer) {
                            give(pointer);
                            punched.push_back(index);
                          });
      for (auto index : punched) {
        object->blocks.set(index, {});
        markChanged(*object, index);
        object->rewritten = true;
      }
      changed(*object);
    } else if (kind == desktopfs::kStreamRemove) {
      uint64_t removed = 0;
      status = co_await finish();
      if ((status == SystemCallError::kSuccess) &&
          !desktopfs::readStreamRemove(record, length, removed)) {
        status = SystemCallError::kBadFormat;
      }
      auto *object =
          (status == SystemCallError::kSuccess) ? co_await objectAt(reader, removed) : nullptr;
      if (object && (!co_await load(reader, *object) || !co_await ensureAll(reader, *object))) {
        status = SystemCallError::kUnexpected;
      }
      object = (status == SystemCallError::kSuccess) ? co_await objectAt(reader, removed) : nullptr;
      if (object) {
        forgetObject(removed, *object);
      }
    } else if (kind == desktopfs::kStreamEnd) {
      // Whole only if every record before it arrived as sent.
      desktopfs::StreamEnd end;
      uint8_t digest[desktopfs::kDigestSize];
      stream.finish(digest);
      if (!desktopfs::readStreamEnd(record, length, end) || (end.records != stream.records()) ||
          memcmp(end.digest, digest, sizeof(digest))) {
        status = SystemCallError::kBadFormat;
        break;
      }
      status = co_await finish();
      ended = true;
      break;
    } else {
      status = SystemCallError::kBadFormat;
    }
  }

  // What arrived is published either way: on a stream cut short, receiving it again goes on from
  // what came.
  arrived.clear();
  if (!co_await commitLocked(reader) && (status == SystemCallError::kSuccess)) {
    status = SystemCallError::kUnexpected;
  }
  if (auto *root = co_await objectAt(reader, desktopfs::kObjectRoot)) {
    rootMode_ = root->header.mode();
  }
  if (!ended || (status != SystemCallError::kSuccess)) {
    desktop::base::logError("%s did not receive all of \"%s\"; receiving it again finishes it.",
                            label_.c_str(), begin.name.c_str());
    co_return (status == SystemCallError::kSuccess) ? SystemCallError::kBadFormat : status;
  }

  // Ends in the snapshot sent, as it was taken there and with its identity, which a stream sent
  // from there next starts from, recorded by the commit that records the stream received.
  desktopfs::Snapshot received{
      .time = begin.time,
      .kind = desktopfs::kSnapshotReceived,
      .name = begin.name,
  };
  memcpy(received.uuid, begin.snapshot, sizeof(received.uuid));
  memcpy(received.source, begin.from, sizeof(received.source));
  receiving_ = false;
  memset(receivingFrom_, 0, sizeof(receivingFrom_));
  memset(receivingTo_, 0, sizeof(receivingTo_));
  status = co_await keep(reader, std::move(received));
  if (status != SystemCallError::kSuccess) {
    receiving_ = true;
    memcpy(receivingFrom_, begin.from, sizeof(receivingFrom_));
    memcpy(receivingTo_, begin.snapshot, sizeof(receivingTo_));
    co_return status;
  }

  desktop::base::logInfo("%s received \"%s\".", label_.c_str(), begin.name.c_str());
  snapshot = begin.name;
  co_return SystemCallError::kSuccess;
}
} // namespace desktop::filesystem
