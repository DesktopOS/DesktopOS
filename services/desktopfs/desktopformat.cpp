/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs as a file system format
 *   Desktop Core Program
 **********************************************************/
#include "desktopformat.h"
#include "cipher.h"

#include <algorithm>
#include <base/clock.h>
#include <base/log.h>
#include <base/trace.h>
#include <desktop/lz4.h>
#include <filesystem/name.h>
#include <set>
#include <string.h>
#include <text/utf8.h>
#include <unistd.h>
#include <utility>

namespace desktop::filesystem {
namespace {

// An object header's type in Entry's terms. readObjectHeader has already rejected unknown types, so
// there is no fourth case.
Kind kindOf(uint16_t type) {
  switch (type) {
  case desktopfs::kTypeDirectory:
    return Kind::kDirectory;
  case desktopfs::kTypeSymlink:
    return Kind::kSymlink;
  default:
    return Kind::kFile;
  }
}

// How many nodes a tree over `count` data blocks has at `level`, one being the level just above the
// data.
uint64_t nodesAt(uint64_t count, uint32_t level) {
  auto shift = desktopfs::kFanoutShift * level;
  return (count + (uint64_t{1} << shift) - 1) >> shift;
}

// How many blocks of the volume one block of the free map describes.
constexpr uint64_t kMapSpan = uint64_t{desktopfs::kBlockSize} * 8;

// The run file data looks for when it cannot go on from the block before it: 1 MB, as much as a
// prefetch reads in one piece. Shorter free runs are left to metadata and to small files that fit
// them.
constexpr uint64_t kDataRun = 256;

// A write this many blocks long, a page fault's worth, is taken to be a file written in order,
// which may start a run of its own (DesktopFormat::takeNear).
constexpr uint64_t kStreamingWrite = 16;

// How many leaves DesktopFormat keeps, each a block's worth of pointers covering 512 KB of a file:
// 32 MB of files in about 256 KB.
constexpr size_t kCachedLeaves = 64;
} // namespace

base::Async<bool> DesktopFormat::readBlock(Reader &reader, desktopfs::Pointer pointer,
                                           uint8_t *into) {
  if (!pointer.block || (pointer.block >= superblock_.blockCount)) {
    co_return false;
  }

  // The block, then its copy, which holds the same bytes as stored, encrypted under the block's
  // own tweak, so both decrypt and check alike.
  auto mirrored = superblock_.mirror && (pointer.flags & desktopfs::kPointerMirrored) &&
                  (partner(pointer.block) < superblock_.blockCount);
  auto mismatched = false;
  for (auto copy : {false, true}) {
    if (copy && !mirrored) {
      break;
    }

    auto at = copy ? partner(pointer.block) : pointer.block;
    auto held = co_await reader.read(deviceBlock(at), perBlock_);
    if (!held) {
      continue;
    }
    mismatched = true;

    memcpy(into, held.data(), desktopfs::kBlockSize);
    if (!decipher(pointer.key, pointer.block, into)) {
      co_return false;
    }

    if (checkOf(into) == pointer.check) {
      if (copy) {
        desktop::base::logWarning("Block %llu of %s does not match the pointer that named it; its "
                                  "copy at block %llu does, and was read instead.",
                                  static_cast<unsigned long long>(pointer.block), label_.c_str(),
                                  static_cast<unsigned long long>(at));
      }
      co_return true;
    }
  }

  if (mismatched) {
    desktop::base::logError("Block %llu of the volume does not match the pointer that named it%s.",
                            static_cast<unsigned long long>(pointer.block),
                            mirrored ? ", and no copy of it that could be read does" : "");
  }
  co_return false;
}

bool DesktopFormat::decipher(uint16_t key, uint64_t block, uint8_t *bytes) const {
  if (!key) {
    return true;
  }

  auto found = ciphers_.find(key);
  if (found == ciphers_.end()) {
    desktop::base::logError("Block %llu of the volume is under key generation %u, which this "
                            "volume was not given.",
                            static_cast<unsigned long long>(block), static_cast<unsigned>(key));
    return false;
  }

  found->second->decrypt(block, bytes);
  return true;
}

void DesktopFormat::encipher(uint16_t key, uint64_t block, uint8_t *bytes) const {
  if (key) {
    ciphers_.at(key)->encrypt(block, bytes);
  }
}

DesktopFormat::Busy::Busy(DesktopFormat &format, const Object &object)
    : format_(format), number_(object.number), identity_(object.identity) {
  auto known = format_.objects_.find(number_);
  if ((known != format_.objects_.end()) && (known->second->identity == identity_)) {
    ++known->second->busy;
  }
}

DesktopFormat::Busy::~Busy() {
  auto known = format_.objects_.find(number_);
  if ((known != format_.objects_.end()) && (known->second->identity == identity_) &&
      known->second->busy) {
    --known->second->busy;
  }
}

base::Async<bool> DesktopFormat::probe(Reader &reader) {
  // A snapshot mounted as a volume of its own has the live volume's superblock and keys already.
  if (snapshotOf_) {
    co_return co_await probeSnapshot(reader);
  }

  auto blockSize = reader.blockSize();
  if (!blockSize || (desktopfs::kBlockSize % blockSize) || (blockSize > desktopfs::kBlockSize)) {
    co_return false;
  }

  perBlock_ = desktopfs::kBlockSize / blockSize;
  locked_ = false;
  key_ = 0;
  ciphers_.clear();
  converting_ = false;
  convertFrom_ = 0;

  // The superblock at the start, or its copy at the end, which is the partition's last block: every
  // writable volume fills its partition. The copy is read only when the start looks like a damaged
  // desktopfs volume, unreadable or with the magic and a bad check, since an earlier volume's copy
  // can outlive the partition being formatted as something else.
  auto found = false;
  for (auto end : {false, true}) {
    auto at = desktopfs::kSuperblockBlock;
    if (end) {
      auto blocks = reader.blockCount() / perBlock_;
      if (!blocks) {
        break;
      }
      at = blocks - 1;
    }

    auto held = co_await reader.read(deviceBlock(at), perBlock_);
    if (!held) {
      continue;
    }

    superblock_ = {};
    if (desktopfs::readSuperblock(held.data(), superblock_)) {
      found = true;
      sealedSuperblock_.assign(held.data(), held.data() + desktopfs::kBlockSize);
      if (end) {
        desktop::base::logWarning("%s's superblock is damaged; its copy at the end of the volume "
                                  "is used.",
                                  superblock_.label.c_str());
      }
      break;
    }

    if (superblock_.version && (superblock_.version != desktopfs::kVersion)) {
      desktop::base::logError("The volume is desktopfs version %u and this system reads only "
                              "version %u; reformat it to use it.",
                              static_cast<unsigned>(superblock_.version),
                              static_cast<unsigned>(desktopfs::kVersion));
      co_return false;
    }

    if (!end && memcmp(held.data(), desktopfs::kMagic, sizeof(desktopfs::kMagic))) {
      co_return false;
    }
  }

  if (!found) {
    co_return false;
  }

  if (superblock_.blockCount > reader.blockCount() / perBlock_) {
    desktop::base::logError("The volume says it is %llu blocks and the device is smaller.",
                            static_cast<unsigned long long>(superblock_.blockCount));
    co_return false;
  }

  // The highest generation whose check matches, of the slots at both ends, which is all a mount
  // decides. A torn slot fails its check and the previous generation is used; a slot on a bad
  // sector has its copy at the other end. A volume with no valid slot is refused, not repaired.
  // Every slot that checks is kept, newest first, for a repair to fall back through.
  found = false;
  candidates_.clear();
  for (auto end : {false, true}) {
    for (uint32_t slot = 0; slot < desktopfs::kCheckpointCount; ++slot) {
      auto at =
          desktopfs::rootBlock(superblock_.blockCount, desktopfs::kCheckpointFirst + slot, end);
      auto block = co_await reader.read(deviceBlock(at), perBlock_);
      if (!block) {
        continue;
      }

      desktopfs::Checkpoint candidate;
      if (!desktopfs::readCheckpoint(block.data(), candidate)) {
        continue;
      }
      if (std::none_of(candidates_.begin(), candidates_.end(), [&](const Candidate &known) {
            return known.checkpoint.generation == candidate.generation;
          })) {
        candidates_.push_back(
            {candidate, std::vector<uint8_t>(block.data(), block.data() + desktopfs::kBlockSize),
             at});
      }

      if (!found || (candidate.generation > checkpoint_.generation)) {
        checkpoint_ = candidate;
        found = true;
        storedCheckpoint_.assign(block.data(), block.data() + desktopfs::kBlockSize);
        storedCheckpointAt_ = at;
      }
    }
  }

  if (!found) {
    desktop::base::logError("No checkpoint on this volume is readable.");
    co_return false;
  }
  std::stable_sort(candidates_.begin(), candidates_.end(), [](const auto &one, const auto &other) {
    return one.checkpoint.generation > other.checkpoint.generation;
  });

  label_ = superblock_.label;
  identifier_ = superblock_.identifier;

  // An encrypted volume is recognized, and read no further until unlock() is given its key.
  if (checkpoint_.key) {
    if (superblock_.sealed()) {
      desktop::base::logError("%s is sealed and encrypted, which no writer makes.",
                              superblock_.label.c_str());
      co_return false;
    }
    locked_ = true;
    co_return true;
  }

  co_return co_await openCheckpoint(reader);
}

base::Async<bool> DesktopFormat::unlock(Reader &reader, uint16_t generation, const uint8_t *key,
                                        size_t length) {
  if (!locked_ || !generation || (length != desktopfs::kCipherKeySize)) {
    co_return false;
  }

  auto cipher = std::make_unique<desktopfs::Cipher>();
  if (!cipher->setKey(key)) {
    desktop::base::logError("%s is encrypted, and this processor has no AES instructions to "
                            "decrypt it with.",
                            superblock_.label.c_str());
    co_return false;
  }

  // A generation the volume is partly under besides its checkpoint's, which nothing here can check.
  // The caller gives those first. See services/encryption-proposal.md#pointers-and-checkpoints.
  ciphers_[generation] = std::move(cipher);
  if (generation != checkpoint_.key) {
    co_return true;
  }

  // The checkpoint's body, decrypted, then everything a probe of a volume in the clear reads, all
  // of it checked against the pointers the checkpoint names. A wrong key gives a body that does
  // not parse, or pointers that match nothing.
  std::vector<uint8_t> block = storedCheckpoint_;
  desktopfs::decryptCheckpoint(block.data(), storedCheckpointAt_, *ciphers_[generation]);
  auto checkpoint = checkpoint_;
  key_ = generation;
  locked_ = false;
  if (desktopfs::readCheckpointBody(block.data(), checkpoint_) && co_await openCheckpoint(reader)) {
    co_return true;
  }

  desktop::base::logError("%s did not open with the key it was given.", superblock_.label.c_str());
  checkpoint_ = checkpoint;
  key_ = 0;
  locked_ = true;
  converting_ = false;
  convertFrom_ = 0;
  ciphers_.erase(generation);
  co_return false;
}

base::Async<bool> DesktopFormat::openCheckpoint(Reader &reader) {
  // Nothing from a checkpoint opened before, as a wrong key or a repair falling back leaves.
  objects_.clear();
  active_.clear();
  leaves_.clear();
  ++leafGeneration_;
  freeObjects_.clear();
  dirty_ = false;
  pendingFree_.clear();
  deadPending_.clear();
  halted_ = false;
  reverted_.reset();
  restated_.reset();

  if (checkpoint_.features & ~desktopfs::kKnownFeatures) {
    desktop::base::logError(
        "%s uses features this system does not have (%llx); a newer system "
        "wrote it.",
        superblock_.label.c_str(),
        static_cast<unsigned long long>(checkpoint_.features & ~desktopfs::kKnownFeatures));
    co_return false;
  }

  // A conversion under way goes on where the checkpoint says it got to. Everything is written under
  // the generation it converts to, and reading what the volume holds needs both. See
  // services/storage.md#converting.
  converting_ = (checkpoint_.features & desktopfs::kFeatureConverting) != 0;
  convertFrom_ = converting_ ? checkpoint_.convertFrom : 0;
  convertObject_ = checkpoint_.convertObject;
  convertIndex_ = checkpoint_.convertIndex;
  convertFinishing_ = false;
  convertRewritten_ = 0;
  convertStopped_.clear();
  convertLoaded_.clear();
  if (converting_) {
    key_ = checkpoint_.convertTo;
    if (superblock_.sealed() || (checkpoint_.key != checkpointKey())) {
      desktop::base::logError("%s's checkpoint records a conversion no writer makes.",
                              superblock_.label.c_str());
      co_return false;
    }
    for (auto needed : {convertFrom_, key_}) {
      if (needed && !ciphers_.contains(needed)) {
        desktop::base::logError("%s is being converted from key generation %u to %u, and was not "
                                "given generation %u.",
                                superblock_.label.c_str(), static_cast<unsigned>(convertFrom_),
                                static_cast<unsigned>(key_), static_cast<unsigned>(needed));
        co_return false;
      }
    }
    desktop::base::logInfo("%s is being converted from key generation %u to %u, and goes on from "
                           "object %llu.",
                           superblock_.label.c_str(), static_cast<unsigned>(convertFrom_),
                           static_cast<unsigned>(key_),
                           static_cast<unsigned long long>(convertObject_));
  }

  // A replica, which only receiving writes, and the stream it is part way through receiving.
  replica_ = (checkpoint_.features & desktopfs::kFeatureReplica) != 0;
  memcpy(replicaOf_, checkpoint_.replicaOf, sizeof(replicaOf_));
  receiving_ = (checkpoint_.flags & desktopfs::kCheckpointReceiving) != 0;
  memcpy(receivingFrom_, checkpoint_.receivingFrom, sizeof(receivingFrom_));
  memcpy(receivingTo_, checkpoint_.receivingTo, sizeof(receivingTo_));

  // The object table's tree, held from here on: every object read and every commit goes through
  // it.
  nextObject_ = checkpoint_.nextObject;
  table_ = {};
  table_.header = checkpoint_.table;
  if (!co_await readTree(reader, table_.header, table_.header.blocks(), table_.tree,
                         table_.blocks)) {
    desktop::base::logError("The volume's object table could not be read.");
    co_return false;
  }

  // The snapshots and the live volume's dead list, held as the map is, for the commits and snapshot
  // operations that change them. The newest snapshot's generation decides whether a block freed can
  // be reused at once, and the one before it which of the dead list the newest alone holds.
  snapshots_ = {};
  snapshots_.header = checkpoint_.snapshots;
  dead_ = {};
  dead_.header = checkpoint_.dead;
  std::vector<desktopfs::Snapshot> kept;
  if (!co_await readTree(reader, snapshots_.header, snapshots_.header.blocks(), snapshots_.tree,
                         snapshots_.blocks) ||
      !co_await readTree(reader, dead_.header, dead_.header.blocks(), dead_.tree, dead_.blocks) ||
      !co_await readSnapshots(reader, kept)) {
    desktop::base::logError("The volume's snapshots could not be read.");
    co_return false;
  }

  newest_ = kept.empty() ? uint64_t{0} : kept.back().generation;
  previous_ = (kept.size() >= 2) ? kept[kept.size() - 2].generation : uint64_t{0};
  held_ = checkpoint_.held;
  revert_ = checkpoint_.revert;
  if (!kept.empty() && !superblock_.sealed() &&
      !(checkpoint_.flags & desktopfs::kCheckpointCounted) && !co_await recount(reader, kept)) {
    desktop::base::logError("The volume's dead lists could not be read.");
    co_return false;
  }

  // Blocks more than one file names, which freeing a block looks up first.
  if (!co_await loadShared(reader, checkpoint_.shared)) {
    desktop::base::logError("The volume's shared-block table could not be read.");
    co_return false;
  }

  // What orphans open when the volume stopped held that a snapshot or another file may hold too.
  // Nothing is open now, so each is given back as removing the file would have, with the next
  // commit, which writes the kept list empty.
  keptEntries_.clear();
  if (!co_await readDead(reader, checkpoint_.kept, kept_, keptEntries_)) {
    desktop::base::logError("The volume's kept list could not be read.");
    co_return false;
  }

  // A revert the volume waits for, made before anything is read from it, so nothing sees the
  // files it undoes. Only to the newest snapshot, which nothing writes otherwise.
  if (revert_) {
    if (kept.empty() || (kept.back().generation != revert_) || superblock_.sealed()) {
      desktop::base::logError("%s is to revert to generation %llu, which is not its newest "
                              "snapshot.",
                              superblock_.label.c_str(), static_cast<unsigned long long>(revert_));
      co_return false;
    }
    if (!co_await revertLive(reader, kept.back())) {
      desktop::base::logError("%s could not be returned to its snapshot.",
                              superblock_.label.c_str());
      co_return false;
    }

    // What a replica had received of a stream, undone, so it takes any that starts from the
    // snapshot.
    receiving_ = false;
    memset(receivingFrom_, 0, sizeof(receivingFrom_));
    memset(receivingTo_, 0, sizeof(receivingTo_));
  }

  // The root must exist for anything to mount. Reading it is also the first end-to-end check that
  // the object table can be read and its hashes match the writer's.
  auto *root = co_await objectAt(reader, desktopfs::kObjectRoot);
  if (!root || (root->header.type != desktopfs::kTypeDirectory)) {
    desktop::base::logError("The volume's root is missing or is not a directory.");
    co_return false;
  }
  rootMode_ = root->header.mode();

  // The whole free-space map. At one bit per block it is 2 KB for a 64 MB volume, so holding it
  // costs less than reading a page of it, and an allocator that read the map on demand would put a
  // disk read inside every write fault.
  map_ = {};
  map_.header = checkpoint_.map;
  std::vector<uint8_t> bytes;
  if (!co_await readTree(reader, map_.header, map_.header.blocks(), map_.tree, map_.blocks) ||
      !co_await readData(reader, map_.blocks, bytes)) {
    desktop::base::logError("The volume's free space map could not be read.");
    co_return false;
  }

  auto wanted = (superblock_.blockCount + 7) / 8;
  if ((bytes.size() < wanted) || (map_.header.size != wanted)) {
    desktop::base::logError("The free space map is not the size of the volume it describes.");
    co_return false;
  }

  freeMap_.assign(bytes.begin(), bytes.begin() + static_cast<long>(wanted));
  cursor_ = 0;
  dataWindow_ = 0;
  noPairs_ = false;
  free_ = 0;
  for (uint64_t block = 0; block < superblock_.blockCount; ++block) {
    free_ += !used(block);
  }

  // The map on the volume is the one in memory, so no part of it needs rewriting yet.
  mapDirty_.assign(map_.blocks.size(), false);
  mapCleared_.clear();
  mapUsed_.assign(map_.blocks.size(), 0);
  for (size_t index = 0; index < bytes.size(); ++index) {
    mapUsed_[index / desktopfs::kBlockSize] +=
        static_cast<uint32_t>(__builtin_popcount(bytes[index]));
  }

  // Every free block is discarded again unless the checkpoint says they all were, which every
  // volume's flush records (settleDiscards), as before the machine stops or sleeps.
  discards_ = reader.discards() && !superblock_.sealed();
  undiscarded_.clear();
  undiscardedAll_ = discards_ && !(checkpoint_.flags & desktopfs::kCheckpointDiscarded);
  discarded_ = 0;
  passHolding_ = false;

  if (!committing_) {
    committing_.emplace(reader.executor());
  }
  if (!discardTurn_) {
    discardTurn_.emplace(reader.executor());
  }

  if (!naming_) {
    naming_.emplace(reader.executor());
  }
  if (!scrubTurn_) {
    scrubTurn_.emplace(reader.executor());
  }
  if (!convertTurn_) {
    convertTurn_.emplace(reader.executor());
  }

  // Damage a scrub found and could not repair, which every mount reports until a scrub finds none.
  mountedAt_ = static_cast<uint64_t>(base::MonotonicClock::now().time_since_epoch().count());
  scrubbedAt_ = checkpoint_.scrubbed;
  damaged_ = (checkpoint_.flags & desktopfs::kCheckpointDamaged) != 0;
  background_ = {};
  backgroundReport_ = {};
  if (damaged_) {
    desktop::base::logWarning("%s has damage a scrub found and could not repair. A scrub's report "
                              "says where.",
                              superblock_.label.c_str());
  }

  if (!superblock_.sealed() && !keptEntries_.empty()) {
    for (const auto &entry : keptEntries_) {
      if (extraOf(entry.block)) {
        share(entry.block, -1);
      } else {
        ((entry.birth && (entry.birth <= newest_)) ? deadPending_ : pendingFree_).push_back(entry);
      }
    }
    dirty_ = true;
  }

  // Object numbers freed by earlier mounts, handed out before the table grows. A volume where files
  // have been created and removed for years mounts with the resulting holes.
  if (!superblock_.sealed() && !co_await readFreeObjects(reader)) {
    desktop::base::logError("The volume's object map could not be read.");
    co_return false;
  }

  // Reverted, the numbers free are those the snapshot's table has free, which the next commit's map
  // says. Its log recorded what the revert undoes, and is not replayed: the commit frees its block.
  if (reverted_) {
    freeObjects_.clear();
    for (auto number = nextObject_; number-- > desktopfs::kFirstObject;) {
      if (!((*reverted_)[static_cast<size_t>(number / 8)] & (1u << (number % 8)))) {
        freeObjects_.push_back(number);
      }
    }
    logNext_ = 0;
    logSequence_ = 0;
    logBlocks_.clear();
    if (checkpoint_.log && (checkpoint_.log < superblock_.blockCount)) {
      logBlocks_.push_back(checkpoint_.log);
    }
    co_return true;
  }

  // What fsync made durable since the checkpoint, applied before anything else reads the volume.
  // The log's first block is marked used in the map; those after it, and the data they name, are
  // taken as they are found. Published by the next commit.
  logNext_ = 0;
  logSequence_ = 0;
  logBlocks_.clear();
  if (!superblock_.sealed() && checkpoint_.log && (checkpoint_.log < superblock_.blockCount)) {
    logNext_ = checkpoint_.log;
    logBlocks_.push_back(logNext_);
    if (!co_await replay(reader)) {
      desktop::base::logError("%s's intent log could not be read past a point; what fsync made "
                              "durable after it is lost.",
                              superblock_.label.c_str());
    }
  }

  co_return true;
}

base::Async<bool> DesktopFormat::readTree(Reader &reader, const desktopfs::ObjectHeader &header,
                                          uint64_t count, Tree &tree, desktopfs::Pointers &data,
                                          size_t runs) {
  tree.count = count;
  tree.levels.assign(header.levels, {});
  data.clear();

  if (!header.levels) {
    if (count) {
      data.set(0, header.root);
    }
    co_return true;
  }

  // A level at a time from the root, each node read once. A hole above the data stands for holes
  // all the way down, which are not read and cost nothing to hold.
  tree.levels.back().set(0, header.root);
  uint8_t node[desktopfs::kBlockSize];
  for (auto level = header.levels; level; --level) {
    auto wanted = (level > 1) ? nodesAt(count, level - 1) : count;
    desktopfs::Pointers below;
    below.resize(wanted);

    const auto &above = tree.levels[level - 1];
    if (level == 1) {
      size_t nodes = 0;
      above.each([&nodes](uint64_t, const desktopfs::Pointer &) { ++nodes; });
      if (nodes > runs) {
        data = std::move(below);
        break;
      }
    }

    for (auto index = above.next(0); index < above.size(); index = above.next(index + 1)) {
      if ((index << desktopfs::kFanoutShift) >= wanted) {
        break;
      }

      if (!co_await readBlock(reader, above[index], node)) {
        co_return false;
      }

      std::vector<desktopfs::Pointer> pointers(desktopfs::kFanout);
      for (uint32_t slot = 0; slot < desktopfs::kFanout; ++slot) {
        pointers[slot] = desktopfs::readPointer(node, slot);
      }
      below.hold(index, std::move(pointers));
    }

    if (level > 1) {
      tree.levels[level - 2] = std::move(below);
    } else {
      data = std::move(below);
    }
  }

  co_return true;
}

base::Async<bool> DesktopFormat::readData(Reader &reader, const desktopfs::Pointers &data,
                                          std::vector<uint8_t> &into) {
  into.assign(static_cast<size_t>(data.size()) * desktopfs::kBlockSize, 0);
  for (auto index = data.next(0); index < data.size(); index = data.next(index + 1)) {
    if (!co_await readBlock(reader, data[index],
                            into.data() + static_cast<size_t>(index) * desktopfs::kBlockSize)) {
      co_return false;
    }
  }

  co_return true;
}

template <typename Published>
DesktopFormat::Edit DesktopFormat::plan(const Tree &tree, uint64_t count,
                                        const std::vector<uint64_t> &changed, Published published) {
  Edit edit;
  edit.count = count;
  nodesFor(count, edit.levels);
  auto had = static_cast<uint32_t>(tree.levels.size());

  auto old = [&tree, had](uint32_t level, uint64_t index) {
    if (!level || (level > had)) {
      return desktopfs::Pointer{};
    }
    return tree.levels[level - 1][index];
  };

  if (!edit.levels) {
    edit.root = count ? published(0) : desktopfs::Pointer{};
  } else {
    // The nodes to rewrite at each level: those above a changed block; where the tree got shorter,
    // those its new end falls in, whose slots past the end are cleared; and where it got deeper,
    // the new nodes above the old root.
    std::vector<std::vector<uint64_t>> dirty(edit.levels + 1);
    for (auto index : changed) {
      if (index < count) {
        dirty[1].push_back(index >> desktopfs::kFanoutShift);
      }
    }

    for (uint32_t level = 1; level <= edit.levels; ++level) {
      if (count < tree.count) {
        dirty[level].push_back((count - 1) >> (desktopfs::kFanoutShift * level));
      }
      if (tree.count && (level > had)) {
        dirty[level].push_back(0);
      }
    }

    for (uint32_t level = 1; level <= edit.levels; ++level) {
      auto &indices = dirty[level];
      std::sort(indices.begin(), indices.end());
      indices.erase(std::unique(indices.begin(), indices.end()), indices.end());

      // What each child slot holds as planned. A child rewritten too is filled in as it is
      // written, since its new pointer is not known yet.
      auto children = (level == 1) ? count : nodesAt(count, level - 1);
      for (auto index : indices) {
        if (level < edit.levels) {
          dirty[level + 1].push_back(index >> desktopfs::kFanoutShift);
        }

        Edit::Node node;
        node.level = level;
        node.index = index;
        node.was = old(level, index);
        node.slots.resize(desktopfs::kFanout);
        for (uint32_t slot = 0; slot < desktopfs::kFanout; ++slot) {
          auto child = (index << desktopfs::kFanoutShift) + slot;
          if (child < children) {
            node.slots[slot] = (level == 1) ? published(child) : old(level - 1, child);
          }
        }

        edit.nodes.push_back(std::move(node));
      }
    }

    // Replaced by writeEdit if the root is rewritten.
    edit.root = old(edit.levels, 0);
  }

  // The nodes past each level's new end, and every level above a shallower tree's new root.
  for (uint32_t level = 1; level <= had; ++level) {
    auto keep = (level <= edit.levels) ? nodesAt(count, level) : 0;
    tree.levels[level - 1].each(
        keep, UINT64_MAX,
        [&edit](uint64_t, const desktopfs::Pointer &node) { edit.dropped.push_back(node); });
  }

  return edit;
}

base::Async<bool> DesktopFormat::writeEdit(Reader &reader, Edit &edit,
                                           const std::vector<uint64_t> &into,
                                           std::vector<uint64_t> &unused, size_t lowest) {
  unused.clear();
  edit.written.assign(edit.nodes.size(), desktopfs::Pointer{});

  // The places for the nodes just above the data are [0, lowest), and for the rest the others;
  // without `lowest`, every node takes the next place.
  lowest = std::min(lowest, into.size());
  auto split = lowest < into.size();
  size_t usedLowest = 0;
  size_t usedUpper = split ? lowest : 0;

  // The first planned node at or after a level and index. Nodes are in order of both, so a node's
  // rewritten children are a run of the level below.
  auto from = [&edit](uint32_t level, uint64_t index) {
    return static_cast<size_t>(
        std::lower_bound(edit.nodes.begin(), edit.nodes.end(), std::pair{level, index},
                         [](const Edit::Node &node, const std::pair<uint32_t, uint64_t> &key) {
                           return std::pair{node.level, node.index} < key;
                         }) -
        edit.nodes.begin());
  };

  uint8_t block[desktopfs::kBlockSize];
  for (size_t at = 0; at < edit.nodes.size(); ++at) {
    auto &node = edit.nodes[at];
    auto first = node.index << desktopfs::kFanoutShift;
    auto end = first + desktopfs::kFanout;

    if (node.level == 1) {
      auto data = std::lower_bound(edit.data.begin(), edit.data.end(), first,
                                   [](const std::pair<uint64_t, desktopfs::Pointer> &entry,
                                      uint64_t index) { return entry.first < index; });
      for (; (data != edit.data.end()) && (data->first < end); ++data) {
        node.slots[static_cast<size_t>(data->first - first)] = data->second;
      }
    } else {
      for (auto child = from(node.level - 1, first);
           (child < at) && (edit.nodes[child].level == node.level - 1) &&
           (edit.nodes[child].index < end);
           ++child) {
        node.slots[static_cast<size_t>(edit.nodes[child].index - first)] = edit.written[child];
      }
    }

    // A node of nothing but holes is a hole itself, which reads the same and costs no block.
    if (std::none_of(node.slots.begin(), node.slots.end(),
                     [](const desktopfs::Pointer &slot) { return slot.block != 0; })) {
      continue;
    }

    auto &next = (split && (node.level > 1)) ? usedUpper : usedLowest;
    if (next >= ((split && (node.level == 1)) ? lowest : into.size())) {
      co_return false;
    }

    memset(block, 0, sizeof(block));
    for (uint32_t slot = 0; slot < desktopfs::kFanout; ++slot) {
      desktopfs::writePointer(block, slot, node.slots[slot]);
    }

    if (!co_await writeBlock(reader, into[next], block, edit.written[at])) {
      co_return false;
    }
    ++next;
  }

  auto place = [&into](size_t at) { return into.begin() + static_cast<long>(at); };
  unused.assign(place(usedLowest), split ? place(lowest) : into.end());
  if (split) {
    unused.insert(unused.end(), place(usedUpper), into.end());
  }

  // The root is the one node at the top level, if that was rewritten; with no levels it is a data
  // pointer.
  if (!edit.levels) {
    if (!edit.data.empty() && !edit.data.front().first) {
      edit.root = edit.data.front().second;
    }
  } else if (!edit.nodes.empty() && (edit.nodes.back().level == edit.levels)) {
    edit.root = edit.written.back();
  }

  co_return true;
}

void DesktopFormat::apply(Tree &tree, const Edit &edit) {
  tree.levels.resize(edit.levels);
  for (uint32_t level = 1; level <= edit.levels; ++level) {
    tree.levels[level - 1].resize(nodesAt(edit.count, level));
  }

  for (size_t at = 0; at < edit.nodes.size(); ++at) {
    const auto &node = edit.nodes[at];
    tree.levels[node.level - 1].set(node.index, edit.written[at]);
  }

  tree.count = edit.count;
}

void DesktopFormat::giveTree(const Tree &tree) {
  for (const auto &level : tree.levels) {
    level.each([this](uint64_t, const desktopfs::Pointer &pointer) { give(pointer); });
  }
}

base::Async<bool> DesktopFormat::headerAt(Reader &reader, Inode number,
                                          desktopfs::ObjectHeader &into) {
  auto at = number * desktopfs::kObjectHeaderSize;
  auto index = static_cast<size_t>(at / desktopfs::kBlockSize);
  if ((at + desktopfs::kObjectHeaderSize > checkpoint_.table.size) ||
      (index >= table_.blocks.size())) {
    co_return false;
  }

  // A hole in the object table means a lost object, which is corruption rather than sparseness:
  // every table block in use is written.
  auto pointer = table_.blocks[index];
  uint8_t block[desktopfs::kBlockSize];
  if (!pointer.block || !co_await readBlock(reader, pointer, block)) {
    co_return false;
  }

  co_return desktopfs::readObjectHeader(block + (at % desktopfs::kBlockSize), into);
}

base::Async<std::shared_ptr<const DesktopFormat::Leaf>>
DesktopFormat::leafFor(Reader &reader, const desktopfs::ObjectHeader &header, Inode object,
                       uint64_t index) {
  // The block range one leaf covers. With no tree the object is one block and is its own leaf.
  auto first = header.levels ? (index & ~uint64_t{desktopfs::kFanout - 1}) : uint64_t{0};

  for (auto cached = leaves_.rbegin(); cached != leaves_.rend(); ++cached) {
    const auto &leaf = **cached;
    if ((leaf.object == object) && (index >= leaf.first) &&
        (index < leaf.first + leaf.pointers.size())) {
      // Most recently used last.
      auto found = std::move(*cached);
      leaves_.erase(std::next(cached).base());
      leaves_.push_back(found);
      co_return found;
    }
  }

  // Built separately and cached only after the last read. Fills run concurrently, and one reaching
  // the cache while this was suspended would otherwise find it half built.
  auto generation = leafGeneration_;
  auto built = std::make_shared<Leaf>();
  built->object = object;
  built->first = first;

  if (!header.levels) {
    built->pointers.push_back(header.root);
  } else {
    auto pointer = header.root;
    uint8_t node[desktopfs::kBlockSize];

    // Down to the node above the data, level one.
    for (uint32_t level = header.levels; level > 1; --level) {
      if (!pointer.block) {
        pointer = {};
        break;
      }

      if (!co_await readBlock(reader, pointer, node)) {
        co_return nullptr;
      }

      pointer = desktopfs::readPointer(node, desktopfs::slotFor(index, level));
    }

    if (!pointer.block) {
      // A hole covering the whole leaf, reported as holes rather than failure so a sparse file
      // reads as zeroes.
      built->pointers.assign(desktopfs::kFanout, desktopfs::Pointer{});
    } else {
      if (!co_await readBlock(reader, pointer, node)) {
        co_return nullptr;
      }

      built->pointers.reserve(desktopfs::kFanout);
      for (uint32_t slot = 0; slot < desktopfs::kFanout; ++slot) {
        built->pointers.push_back(desktopfs::readPointer(node, slot));
      }
    }
  }

  // A commit during the read replaced the tree read from. The caller started before that commit and
  // is still answered, but the leaf is not cached for later callers.
  if (generation == leafGeneration_) {
    if (leaves_.size() >= kCachedLeaves) {
      leaves_.erase(leaves_.begin());
    }
    leaves_.push_back(built);
  }
  co_return built;
}

base::Async<DesktopFormat::Object *> DesktopFormat::objectAt(Reader &reader, Inode object) {
  if ((object == desktopfs::kObjectNone) || (object >= nextObject_)) {
    co_return nullptr;
  }

  // A removed object keeps its table slot with a cleared header. Reported as absent, so a removal
  // in this session reads the same as one from an earlier session, whose header readObjectHeader
  // rejects.
  auto held = [this](Inode number, Object **into) {
    auto known = objects_.find(number);
    if (known == objects_.end()) {
      return false;
    }

    *into = (known->second->header.type == desktopfs::kTypeNone) ? nullptr : known->second.get();
    return true;
  };

  Object *found = nullptr;
  if (held(object, &found)) {
    co_return found;
  }

  desktopfs::ObjectHeader header;
  if (!co_await headerAt(reader, object, header)) {
    co_return nullptr;
  }

  // Another caller may have loaded the same object while this one was suspended. Its entry is what
  // later lookups find, so it is returned rather than adding a second.
  if (held(object, &found)) {
    co_return found;
  }

  auto made = std::make_unique<Object>();
  made->number = object;
  made->header = header;
  made->checkpointed = true;

  made->identity = ++identities_;
  auto *loaded = made.get();
  objects_.emplace(object, std::move(made));
  co_return loaded;
}

base::Async<bool> DesktopFormat::load(Reader &reader, Object &object) {
  if (object.loaded) {
    co_return true;
  }

  // Built separately, as in leafFor, since another load of this object may be suspended reading.
  // The first to finish installs its list, and later ones leave it alone, since it may already
  // have been changed. The tree comes with it, one pointer per 128 blocks held, so a commit
  // can rewrite the paths to what changed and a removal can free the tree without reading it.
  //
  // A tree a commit replaced while it was read, which a conversion that loaded and then let go of
  // the object can have published meanwhile, is read again from the header that replaced it.
  for (;;) {
    auto header = object.header;
    Tree tree;
    desktopfs::Pointers built;
    auto lazy = (header.type == desktopfs::kTypeFile) && !header.compressed();
    if (!co_await readTree(reader, header, header.blocks(), tree, built,
                           lazy ? kHeldRuns : SIZE_MAX)) {
      co_return false;
    }

    // The blocks it holds, which the list keeps count of from here: as the header recorded them,
    // or counted now for a header with no count.
    auto occupied = header.occupied;
    if (!header.counted && !co_await countBlocks(reader, tree, built, occupied)) {
      co_return false;
    }

    if (object.loaded) {
      co_return true;
    }
    const auto &now = object.header;
    if ((now.root.block == header.root.block) && (now.root.birth == header.root.birth) &&
        (now.levels == header.levels) && (now.size == header.size)) {
      built.setCount(occupied);
      object.header.occupied = occupied;
      object.header.counted = true;
      object.blocks = std::move(built);
      object.tree = std::move(tree);
      object.trimmed = kUntrimmed;
      object.loaded = true;
      co_return true;
    }
  }
}

base::Async<bool> DesktopFormat::countBlocks(Reader &reader, const Tree &tree,
                                             const desktopfs::Pointers &data, uint64_t &into) {
  // readTree holds every run or none.
  if (tree.levels.empty() || data.held()) {
    into = data.heldCount();
    co_return true;
  }

  // A lowest node at a time, none of them held.
  uint64_t total = 0;
  const auto &nodes = tree.levels.front();
  uint8_t node[desktopfs::kBlockSize];
  for (auto run = nodes.next(0); run < nodes.size(); run = nodes.next(run + 1)) {
    auto first = run << desktopfs::kFanoutShift;
    if (first >= tree.count) {
      break;
    }
    if (!co_await readBlock(reader, nodes[run], node)) {
      co_return false;
    }
    auto slots = std::min<uint64_t>(desktopfs::kFanout, tree.count - first);
    for (uint32_t slot = 0; slot < slots; ++slot) {
      total += desktopfs::readPointer(node, slot).block ? 1 : 0;
    }
  }
  into = total;
  co_return true;
}

bool DesktopFormat::unheld(const Object &object, uint64_t run, desktopfs::Pointer *node) {
  if (!object.loaded || object.blocks.holds(run)) {
    return false;
  }

  const auto &tree = treeOf(object);
  auto horizon = object.lentTree ? std::min(object.trimmed, object.lentTrimmed) : object.trimmed;
  auto first = run << desktopfs::kFanoutShift;
  if ((first >= horizon) || (first >= tree.count) || tree.levels.empty()) {
    return false;
  }

  auto pointer = tree.levels.front()[run];
  if (node) {
    *node = pointer;
  }
  return pointer.block != 0;
}

uint64_t DesktopFormat::heldUntil(const Object &object, uint64_t from, uint64_t end) {
  const auto &tree = treeOf(object);
  if (tree.levels.empty() || (from >= end)) {
    return end;
  }

  // Only the runs whose node is not a hole can be let go of.
  const auto &nodes = tree.levels.front();
  auto last = (end - 1) >> desktopfs::kFanoutShift;
  for (auto run = nodes.next(from >> desktopfs::kFanoutShift); run <= last;
       run = nodes.next(run + 1)) {
    if (run >= nodes.size()) {
      break;
    }
    if (unheld(object, run)) {
      return std::max(from, run << desktopfs::kFanoutShift);
    }
  }
  return end;
}

base::Async<bool> DesktopFormat::ensure(Reader &reader, Object &object, uint64_t first,
                                        uint64_t end) {
  if (!object.loaded || (first >= end)) {
    co_return object.loaded;
  }

  // Found again after each read, by number and identity, since the object may have been removed
  // or replaced meanwhile.
  auto number = object.number;
  auto identity = object.identity;
  auto *held = &object;
  auto last = (end - 1) >> desktopfs::kFanoutShift;
  uint8_t node[desktopfs::kBlockSize];
  for (auto run = first >> desktopfs::kFanoutShift; run <= last; ++run) {
    // Only the runs whose node is not a hole can be let go of.
    const auto &nodes = treeOf(*held);
    if (nodes.levels.empty()) {
      break;
    }
    run = nodes.levels.front().next(run);
    if ((run > last) || (run >= nodes.levels.front().size())) {
      break;
    }

    // Held once read only if nothing held it meanwhile and its node is the one read: a commit may
    // have published a tree since.
    desktopfs::Pointer pointer;
    while (unheld(*held, run, &pointer)) {
      if (!co_await readBlock(reader, pointer, node)) {
        co_return false;
      }
      auto known = objects_.find(number);
      if ((known == objects_.end()) || (known->second->identity != identity)) {
        co_return false;
      }
      held = known->second.get();

      desktopfs::Pointer now;
      if (!unheld(*held, run, &now) || (now.block != pointer.block) ||
          (now.birth != pointer.birth)) {
        continue;
      }
      std::vector<desktopfs::Pointer> pointers(desktopfs::kFanout);
      for (uint32_t slot = 0; slot < desktopfs::kFanout; ++slot) {
        pointers[slot] = desktopfs::readPointer(node, slot);
      }
      held->blocks.hold(run, std::move(pointers));
    }
  }

  crowd(*held);
  co_return true;
}

void DesktopFormat::markChanged(Object &object, uint64_t index) {
  // The next commit plans from every pointer of the run, which reads as holes where none is held.
  if (unheld(object, index >> desktopfs::kFanoutShift)) {
    desktop::base::logError("Block %llu of object %llu was changed with its run not held.",
                            static_cast<unsigned long long>(index),
                            static_cast<unsigned long long>(object.number));
  }
  marking(object, index);
  object.changed.insert(index);
  ++marks_;
  crowd(object);
}

void DesktopFormat::letGo() {
  for (auto at = crowded_.begin(); at != crowded_.end();) {
    auto known = objects_.find(at->first);
    if ((known == objects_.end()) || (known->second->identity != at->second) ||
        !known->second->loaded) {
      at = crowded_.erase(at);
      continue;
    }

    auto &object = *known->second;
    if (object.busy || object.publishing || object.lentTree || !object.named || object.orphaned ||
        (object.header.type != desktopfs::kTypeFile) || object.header.compressed()) {
      ++at;
      continue;
    }

    // The object a conversion is going over keeps the runs from where it has reached, whose
    // pointers its next piece compares with what it read.
    auto keepFrom = (converting_ && (object.number == convertObject_))
                        ? (convertIndex_ >> desktopfs::kFanoutShift)
                        : UINT64_MAX;

    // A run is as the tree published has it unless an index of it changed since, or is placed or
    // set aside for writeback. Below where the file was shortened, a run let go of reads as the
    // tree has it, and at or past it as holes, which a run held there with nothing changed is.
    std::unordered_set<uint64_t> changing;
    for (auto index : object.changed) {
      changing.insert(index >> desktopfs::kFanoutShift);
    }
    for (const auto &[index, pointer] : object.placed) {
      changing.insert(index >> desktopfs::kFanoutShift);
    }
    for (auto index : object.reserved) {
      changing.insert(index >> desktopfs::kFanoutShift);
    }
    object.blocks.eachRun([&](uint64_t run) {
      if ((run < keepFrom) && !changing.contains(run)) {
        object.blocks.drop(run);
      }
    });

    if (object.blocks.held() > kHeldRuns) {
      ++at;
    } else {
      at = crowded_.erase(at);
    }
  }
}

base::Async<bool> DesktopFormat::readBytes(Reader &reader, Object &object,
                                           std::vector<uint8_t> &into) {
  if (!co_await load(reader, object)) {
    co_return false;
  }

  // The pointers as they are now, since the list may be replaced while a read waits. A hole reads
  // as the zeroes readData leaves.
  auto pointers = object.blocks;
  co_return co_await readData(reader, pointers, into);
}

uint64_t DesktopFormat::nodesFor(uint64_t blocks, uint32_t &levels) {
  levels = 0;
  if (blocks <= 1) {
    return 0;
  }

  uint64_t nodes = 0;
  auto above = blocks;
  while (above > 1) {
    above = (above + desktopfs::kFanout - 1) / desktopfs::kFanout;
    nodes += above;
    ++levels;
  }

  return nodes;
}

uint64_t DesktopFormat::take(bool mirrored) {
  auto blocks = superblock_.blockCount;
  if (!free_) {
    return 0;
  }

  if (mirrored && superblock_.mirror && !noPairs_) {
    if (auto block = takePair()) {
      return block | kPlaceMirrored;
    }
    noPairs_ = true;
  }

  // Past the data window first, and into it only when nothing else is free.
  auto windowed = [this](uint64_t block) {
    return (block >= dataWindow_) && (block - dataWindow_ < kDataRun);
  };
  for (auto avoiding : {true, false}) {
    for (uint64_t tried = 0; tried < blocks; ++tried) {
      auto block = (cursor_ + tried) % blocks;
      if (used(block) || (avoiding && windowed(block))) {
        continue;
      }

      mark(block);
      cursor_ = (block + 1) % blocks;
      --free_;
      return block;
    }
  }

  return 0;
}

uint64_t DesktopFormat::takePair() {
  auto blocks = superblock_.blockCount;
  if (free_ < 2) {
    return 0;
  }

  auto windowed = [this](uint64_t block) {
    return (block >= dataWindow_) && (block - dataWindow_ < kDataRun);
  };
  for (auto avoiding : {true, false}) {
    for (uint64_t tried = 0; tried < blocks; ++tried) {
      auto block = (cursor_ + tried) % blocks;
      if (used(block) || (avoiding && windowed(block))) {
        continue;
      }

      auto other = partner(block);
      if ((other >= blocks) || used(other)) {
        continue;
      }

      mark(block);
      mark(other);
      cursor_ = (block + 1) % blocks;
      free_ -= 2;
      return block;
    }
  }

  return 0;
}

uint64_t DesktopFormat::findRun(uint64_t from, uint64_t length) const {
  auto blocks = superblock_.blockCount;
  if (!length || (length > blocks)) {
    return 0;
  }

  // Twice over the end, so a run that starts before `from` on the second pass is found, a byte of
  // the map at a time where it is full or empty.
  auto search = [&](uint64_t start, uint64_t end) -> uint64_t {
    uint64_t run = 0;
    for (auto block = start; block < end;) {
      if (!(block % 8) && (block + 8 <= end)) {
        auto byte = freeMap_[block / 8];
        if (byte == 0xff) {
          run = 0;
          block += 8;
          continue;
        }
        if (!byte && (run + 8 < length)) {
          run += 8;
          block += 8;
          continue;
        }
      }

      run = used(block) ? 0 : run + 1;
      ++block;
      if (run == length) {
        return block - length;
      }
    }
    return 0;
  };

  from %= blocks;
  if (auto found = search(from, blocks)) {
    return found;
  }
  return search(0, std::min(blocks, from + length));
}

uint64_t DesktopFormat::takeNear(uint64_t goal, uint64_t wanted) {
  auto blocks = superblock_.blockCount;
  if (!free_) {
    return 0;
  }

  // The window follows the data, so commits keep out of the megabyte a file is growing into.
  if (goal && (goal < blocks) && !used(goal)) {
    mark(goal);
    --free_;
    dataWindow_ = goal;
    return goal;
  }

  // A new run: for a file going on, the next one after where it stopped, and for a new file, past
  // the window, so two files written at once each have room; never one starting in the window,
  // which is the run ahead of whichever file data last went to.
  uint64_t start = 0;
  if (wanted) {
    auto past = (dataWindow_ + kDataRun) % blocks;
    auto windowed = [this](uint64_t block) {
      return (block >= dataWindow_) && (block - dataWindow_ < kDataRun);
    };
    for (auto length : {std::max(wanted, kDataRun), kDataRun}) {
      start = findRun(goal ? goal : past, length);
      if (start && windowed(start)) {
        start = findRun(past, length);
      }
      if (start) {
        break;
      }
    }
  }
  if (!start) {
    auto block = take();
    if (block && wanted) {
      dataWindow_ = block;
    }
    return block;
  }

  dataWindow_ = start;
  mark(start);
  --free_;
  return start;
}

void DesktopFormat::mark(uint64_t block) {
  freeMap_[block / 8] |= static_cast<uint8_t>(1u << (block % 8));
  mapDirty_[block / kMapSpan] = true;
}

void DesktopFormat::unmark(uint64_t block) {
  freeMap_[block / 8] &= static_cast<uint8_t>(~(1u << (block % 8)));
  mapDirty_[block / kMapSpan] = true;
}

void DesktopFormat::untake(uint64_t place, bool committed) {
  if (blockAt(place)) {
    eachBlock(place, [&](uint64_t block) { untakeBlock(block, committed); });
  }
}

void DesktopFormat::untakeBlock(uint64_t block, bool committed) {
  if (!block || (block >= superblock_.blockCount) || !used(block)) {
    return;
  }
  noPairs_ = false;

  if (committed) {
    freeMap_[block / 8] &= static_cast<uint8_t>(~(1u << (block % 8)));
  } else {
    unmark(block);
  }
  ++free_;

  // A list rather than a bit per block, since most passes find a few runs. Past this many, the
  // next pass looks at the whole map instead.
  constexpr size_t kMostUndiscarded = 65536;
  if (discards_ && !undiscardedAll_) {
    undiscarded_.push_back(block);
    if (undiscarded_.size() > kMostUndiscarded) {
      undiscarded_ = {};
      undiscardedAll_ = true;
    }
  }
}

uint64_t DesktopFormat::commitBase(bool freeing) const {
  // The object table, with room for a few objects this transaction has yet to create, and the free
  // map, whose size never changes.
  constexpr uint64_t kNewObjects = 64;
  auto tableBlocks =
      ((nextObject_ + kNewObjects) * desktopfs::kObjectHeaderSize + desktopfs::kBlockSize - 1) /
      desktopfs::kBlockSize;
  auto mapBlocks =
      ((superblock_.blockCount + 7) / 8 + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize;
  auto objectBlocks =
      ((nextObject_ + kNewObjects + 7) / 8 + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize;

  // And the shared-block table, which a commit after a clone or a free of a shared block writes
  // whole, with room for a few runs more, as a block let go of from the middle of a run splits it.
  constexpr uint64_t kNewRuns = 64;
  auto sharedBlocks =
      (shared_.empty()
           ? 0
           : ((shared_.size() + kNewRuns) * desktopfs::kSharedSize + desktopfs::kBlockSize - 1) /
                 desktopfs::kBlockSize);

  uint32_t levels = 0;
  auto needs = tableBlocks + nodesFor(tableBlocks, levels) + mapBlocks +
               nodesFor(mapBlocks, levels) + objectBlocks + nodesFor(objectBlocks, levels) +
               sharedBlocks + nodesFor(sharedBlocks, levels);

  // What a removal may use: rewriting a directory or two, and their trees.
  constexpr uint64_t kRemovalMargin = 16;
  if (!freeing) {
    needs += kRemovalMargin;
  }

  // All of it metadata, and the next checkpoint's first log block, which is not.
  return needs * copies() + 1;
}

uint64_t DesktopFormat::treeNeeds(const Object &object, bool changing) {
  // A planned edit rewrites the node above each index changed and every node above that, so a path
  // for each lowest node the indices are under, which share the nodes above as well; one more
  // where the end moved, and where the tree got deeper the new nodes over the old root, no more
  // than another path.
  uint32_t levels = 0;
  auto span = std::max<uint64_t>(object.blocks.size(), object.header.blocks()) + changing;
  auto whole = nodesFor(span, levels);
  auto indices =
      object.changed.size() + object.lent + object.placed.size() + object.reserved.size();
  auto paths = std::min(indices, object.lowestNodes) + changing + 2;
  return std::min<uint64_t>(whole, paths * levels);
}

void DesktopFormat::marking(Object &object, uint64_t index) {
  if (object.changed.empty() && object.placed.empty() && object.reserved.empty() && !object.lent) {
    object.lowestNodes = 0;
    object.lastLowest = UINT64_MAX;
  } else if (object.changed.contains(index) || object.placed.contains(index) ||
             object.reserved.contains(index)) {
    return;
  }
  auto lowest = index >> desktopfs::kFanoutShift;
  if (lowest != object.lastLowest) {
    ++object.lowestNodes;
    object.lastLowest = lowest;
  }
}

uint64_t DesktopFormat::commitNeeds(const Object *changing, bool freeing) const {
  auto needs = commitBase(freeing);
  auto counted = false;
  auto count = [&](const Object &object) {
    needs += treeNeeds(object, &object == changing) * copies();
    counted |= (&object == changing);
  };

  // Including those a commit left with blocks set aside or placed, whose paths the commit after
  // their writeback writes.
  for (const auto &[number, object] : active_) {
    if (object->dirty || object->publishing || (object == changing) || !object->reserved.empty() ||
        !object->placed.empty()) {
      count(*object);
    }
  }
  if (changing && !counted) {
    count(*changing);
  }

  // With a snapshot held, data also leaves what the dead lists may need. A removal may use it,
  // since that is what makes them grow, and so may forgetting a snapshot.
  auto dead = deadNeeds(needs);
  if (newest_ && !freeing) {
    dead = std::max(dead, deadSpace());
  }

  return needs + dead;
}

uint64_t DesktopFormat::deadNeeds(uint64_t replaced) const {
  if (!newest_) {
    return 0;
  }

  // The dead list grows by what waits to be added and by what the commit replaces itself, which
  // is no more than the rest of what it writes, plus the block it ends part way into. A run of new
  // blocks needs a node per 127 of them, and two more per level where the run starts and ends.
  constexpr uint64_t kPerBlock = desktopfs::kBlockSize / desktopfs::kFreedSize;
  auto blocks = (deadPending_.size() + replaced) / kPerBlock + 2;
  return (blocks + blocks / (desktopfs::kFanout - 1) + 2 * desktopfs::kMaximumLevels) * copies();
}

uint64_t DesktopFormat::deadSpace() const {
  // Every entry of every dead list is a block in use, so together the lists hold no more than one
  // block of entries for every 256 in use. Twice that leaves room both for what commits add to the
  // live volume's list and for forgetting a snapshot, which writes the list it merges before
  // freeing the two that list replaces. Blocks set aside count as in use, so that taking one asks
  // for no more room than setting it aside did.
  constexpr uint64_t kPerBlock = desktopfs::kBlockSize / desktopfs::kFreedSize;
  auto lists = (superblock_.blockCount - free_ + reserved_) / kPerBlock + 1;
  return 2 * (lists + lists / (desktopfs::kFanout - 1) + desktopfs::kMaximumLevels) * copies();
}

bool DesktopFormat::roomFor(const Object *changing, bool freeing) const {
  // Counting every changed object's tree is linear in the objects changed, so it is skipped while
  // the volume is far from full. treeNeeds gives each a path of at most five levels for each mark
  // and three more, and marks_ counts no fewer marks than they hold between them.
  auto bound = commitBase(freeing) +
               desktopfs::kMaximumLevels * (marks_ + 3 * (active_.size() + 1)) * copies();
  bound += (newest_ && !freeing) ? std::max(deadNeeds(bound), deadSpace()) : deadNeeds(bound);
  return (available() > bound) || (available() > commitNeeds(changing, freeing));
}

uint64_t DesktopFormat::takeData(const Object *changing, bool freeing, uint64_t goal,
                                 uint64_t wanted, bool mirrored) {
  if (!roomFor(changing, freeing)) {
    return 0;
  }
  return (goal || wanted) ? takeNear(goal, wanted) : take(mirrored);
}

base::Async<bool> DesktopFormat::setAside(Reader &reader, const Object *changing) {
  // As obtain() takes a block: a commit first when there is no room, since a commit is what makes
  // the blocks this transaction freed free.
  if (!roomFor(changing, false)) {
    if (pendingFree_.empty() && !discarding_) {
      co_return false;
    }
    auto held = co_await committing_->lock();
    if (!roomFor(changing, false) &&
        (!co_await commitLocked(reader) || !roomFor(changing, false))) {
      co_return false;
    }
  }
  ++reserved_;
  co_return true;
}

base::Async<uint64_t> DesktopFormat::obtain(Reader &reader, const Object *changing, bool freeing,
                                            uint64_t goal, uint64_t wanted, bool mirrored) {
  if (auto block = takeData(changing, freeing, goal, wanted, mirrored)) {
    co_return block;
  }

  // With nothing pending, no commit would find more, unless a discard is holding free blocks,
  // which it gives back before letting go of committing_. What a snapshot holds stays held until
  // the snapshot is forgotten. Nor does a mount replaying the log commit, which would end the log
  // part way.
  if (replaying_ || (pendingFree_.empty() && !discarding_)) {
    co_return 0;
  }

  auto held = co_await committing_->lock();

  // Another commit may have run while this waited.
  if (auto block = takeData(changing, freeing, goal, wanted, mirrored)) {
    co_return block;
  }

  if (!co_await commitLocked(reader)) {
    co_return 0;
  }

  co_return takeData(changing, freeing, goal, wanted, mirrored);
}

Inode DesktopFormat::takeObject() {
  if (!freeObjects_.empty()) {
    // Sorted largest first, so the back is the lowest free number. Taking the lowest keeps the
    // table dense, which lets the trim at commit shorten it.
    auto number = freeObjects_.back();
    freeObjects_.pop_back();
    return number;
  }

  return nextObject_++;
}

void DesktopFormat::install(Inode number, std::unique_ptr<Object> made) {
  made->identity = ++identities_;
  made->number = number;
  if (made->dirty || !made->named || active_.contains(number)) {
    activate(*made);
  }
  objects_.insert_or_assign(number, std::move(made));
}

void DesktopFormat::giveObject(Inode number) {
  if (number < desktopfs::kFirstObject) {
    return;
  }

  auto at = std::lower_bound(freeObjects_.begin(), freeObjects_.end(), number, std::greater<>());
  if ((at != freeObjects_.end()) && (*at == number)) {
    return;
  }

  freeObjects_.insert(at, number);
}

base::Async<bool> DesktopFormat::readFreeObjects(Reader &reader) {
  freeObjects_.clear();
  objectMap_ = {};
  objectMap_.header = checkpoint_.objects;
  objectBits_.clear();
  if (!co_await readTree(reader, objectMap_.header, objectMap_.header.blocks(), objectMap_.tree,
                         objectMap_.blocks) ||
      !co_await readData(reader, objectMap_.blocks, objectBits_)) {
    co_return false;
  }
  objectBits_.resize(static_cast<size_t>(objectMap_.header.size));

  // Largest first, as takeObject and the trim at commit both expect. A number past the map is in
  // no table either.
  for (auto number = nextObject_; number-- > desktopfs::kFirstObject;) {
    auto byte = static_cast<size_t>(number / 8);
    if ((byte >= objectBits_.size()) || !(objectBits_[byte] & (1u << (number % 8)))) {
      freeObjects_.push_back(number);
    }
  }
  co_return true;
}

void DesktopFormat::give(const desktopfs::Pointer &pointer) {
  if (!pointer.block || (pointer.block >= superblock_.blockCount)) {
    return;
  }

  // A block another file names too loses one of its names, and stays. Only file data is shared,
  // which is never mirrored. See services/storage.md#clones.
  if (!(pointer.flags & desktopfs::kPointerMirrored) && extraOf(pointer.block)) {
    share(pointer.block, -1);
    return;
  }

  // A snapshot is a checkpoint, and no checkpoint older than a block's birth names it, so a block
  // born after the newest snapshot is in none. One born no later may be in some, and goes on the
  // dead list to wait for them to be forgotten. That is the full cost of a snapshot.
  //
  // Either way the bit stays set until the commit that stops the previous checkpoint referring to
  // this block. The map written in that commit has a reusable block clear, since the new checkpoint
  // does not reference it; the allocator cannot use it yet, since the previous checkpoint still
  // does.
  auto &list = (pointer.birth && (pointer.birth <= newest_)) ? deadPending_ : pendingFree_;
  eachBlock(pointer, [&](uint64_t block) { list.push_back({block, pointer.birth}); });
}

bool DesktopFormat::reserve(uint64_t count, std::vector<uint64_t> &into, bool mirrored) {
  into.clear();
  into.reserve(static_cast<size_t>(count));

  for (uint64_t index = 0; index < count; ++index) {
    auto block = take(mirrored);
    if (!block) {
      for (auto taken : into) {
        untake(taken);
      }
      into.clear();
      return false;
    }

    into.push_back(block);
  }

  return true;
}

void DesktopFormat::release(const desktopfs::Pointers &blocks) {
  blocks.each([this](uint64_t, const desktopfs::Pointer &pointer) { give(pointer); });
}

void DesktopFormat::unplace(Object &object, uint64_t from, uint64_t to) {
  // A placed block no checkpoint and no record of the intent log names, so it is free at once.
  std::erase_if(object.placed, [&](const auto &entry) {
    if ((entry.first < from) || (entry.first >= to)) {
      return false;
    }
    untake(placeOf(entry.second));
    return true;
  });
  std::erase_if(object.reserved, [&](uint64_t index) {
    if ((index < from) || (index >= to)) {
      return false;
    }
    --reserved_;
    return true;
  });
}

base::Async<bool> DesktopFormat::writeBlock(Reader &reader, uint64_t place, const uint8_t *bytes,
                                            desktopfs::Pointer &into, uint64_t birth) {
  auto held = co_await reader.claim();
  if (!held) {
    co_return false;
  }

  // The copy holds the same bytes, encrypted under the block's tweak rather than its own, so it
  // checks against the same pointer.
  auto block = blockAt(place);
  auto key = key_;
  memcpy(held.data(), bytes, desktopfs::kBlockSize);
  encipher(key, block, held.data());
  auto mirrored = (place & kPlaceMirrored) != 0;
  if (!co_await reader.write(deviceBlock(block), perBlock_, held) ||
      (mirrored && !co_await reader.write(deviceBlock(partner(block)), perBlock_, held))) {
    co_return false;
  }

  into = {block, checkOf(bytes), (birth == kBorn) ? born() : birth,
          static_cast<uint16_t>(mirrored ? desktopfs::kPointerMirrored : 0), key};
  co_return true;
}

base::Async<bool> DesktopFormat::records(Reader &reader, Inode directory,
                                         std::vector<desktopfs::Record> &into) {
  auto *object = co_await objectAt(reader, directory);
  if (!object || (object->header.type != desktopfs::kTypeDirectory)) {
    co_return false;
  }

  // Read once and kept: every change to the directory's names comes through setRecords, which
  // keeps it as it writes.
  if (!object->listing) {
    std::vector<uint8_t> bytes;
    if (!co_await readBytes(reader, *object, bytes)) {
      co_return false;
    }

    // The object again, since reading awaited: a removal meanwhile replaces it.
    object = co_await objectAt(reader, directory);
    if (!object || (object->header.type != desktopfs::kTypeDirectory)) {
      co_return false;
    }

    auto listing = std::make_unique<Listing>();
    for (size_t start = 0; start + desktopfs::kBlockSize <= bytes.size();
         start += desktopfs::kBlockSize) {
      listing->blocks.emplace_back(bytes.begin() + static_cast<long>(start),
                                   bytes.begin() +
                                       static_cast<long>(start + desktopfs::kBlockSize));
      const auto *block = listing->blocks.back().data();
      size_t offset = 0;
      desktopfs::Record record;
      for (auto at = offset; desktopfs::readRecord(block, offset, record); at = offset) {
        // A removed record is a hole in the block, not its end. One naming an object the table
        // lacks outlived its object, and is a hole too: a name that cannot be looked up must not
        // block creating that name, and the next packing drops it.
        if (!record.object || !co_await objectAt(reader, record.object)) {
          if (record.object) {
            desktop::base::logWarning(
                "A directory names object %llu, which is not in the object table.",
                static_cast<unsigned long long>(record.object));
          }
          listing->dead += record.length;
          continue;
        }

        listing->spellings[folded(record.name)] = record.name;
        listing->slots[record.name] = {listing->blocks.size() - 1, at, record.length};
      }
      listing->ends.push_back(offset);
    }

    // Kept only if nothing changed the directory while it was read.
    if (!object->listing) {
      object->listing = std::move(listing);
    }
  }

  // In the order the blocks hold them, which is the order they were made in.
  const auto &listing = *object->listing;
  for (size_t index = 0; index < listing.blocks.size(); ++index) {
    const auto *block = listing.blocks[index].data();
    size_t offset = 0;
    desktopfs::Record record;
    for (auto at = offset; desktopfs::readRecord(block, offset, record); at = offset) {
      // The record its name's slot names, not a hole spelled the same.
      auto slot = listing.slots.find(record.name);
      if (record.object && (slot != listing.slots.end()) && (slot->second.block == index) &&
          (slot->second.offset == at)) {
        into.push_back(std::move(record));
      }
    }
  }

  co_return true;
}

base::Async<bool> DesktopFormat::setRecords(Reader &reader, Inode directory,
                                            const std::vector<desktopfs::Record> &from,
                                            bool freeing) {
  auto *object = co_await objectAt(reader, directory);
  if (!object) {
    co_return false;
  }

  if (!co_await load(reader, *object)) {
    co_return false;
  }

  // Edited where the directory is held, as changeRecords edits it, a name at a time: what `from`
  // lacks removed, what differs replaced, and what is new added. Packed afresh when it has no
  // blocks yet, and when changeRecords finds holes half of it.
  if (!object->blocks.empty()) {
    auto *listing = co_await listingOf(reader, directory);
    if (!listing) {
      co_return false;
    }

    std::unordered_map<std::string_view, const desktopfs::Record *> wanted;
    for (const auto &record : from) {
      wanted.emplace(record.name, &record);
    }

    std::vector<std::string> gone;
    std::vector<const desktopfs::Record *> changing;
    for (const auto &[name, slot] : listing->slots) {
      auto found = wanted.find(name);
      if (found == wanted.end()) {
        gone.push_back(name);
        continue;
      }

      desktopfs::Record was;
      auto offset = slot.offset;
      (void)desktopfs::readRecord(listing->blocks[slot.block].data(), offset, was);
      const auto &record = *found->second;
      if ((was.object != record.object) || (was.type != record.type) ||
          (was.flags != record.flags)) {
        gone.push_back(name);
        changing.push_back(&record);
      }
    }
    for (const auto &record : from) {
      if (!listing->slots.contains(record.name)) {
        changing.push_back(&record);
      }
    }

    for (const auto &name : gone) {
      if (!co_await changeRecords(reader, directory, &name, nullptr, freeing)) {
        co_return false;
      }
    }
    for (const auto *record : changing) {
      if (!co_await changeRecords(reader, directory, nullptr, record, freeing)) {
        co_return false;
      }
    }
    co_return true;
  }

  std::vector<std::vector<uint8_t>> blocks;
  if (!packRecords(from, blocks)) {
    co_return false;
  }

  co_return co_await setContents(reader, *object, blocks, blocks.size() * desktopfs::kBlockSize,
                                 freeing);
}

std::string DesktopFormat::folded(std::string_view name) {
  std::string key;
  key.reserve(name.size());
  for (size_t at = 0; at < name.size();) {
    auto character = filesystem::nextFolded(name, at);
    for (unsigned byte = 0; byte < 4; ++byte) {
      key.push_back(static_cast<char>(character >> (8 * byte)));
    }
  }
  return key;
}

base::Async<DesktopFormat::Listing *> DesktopFormat::listingOf(Reader &reader, Inode directory) {
  auto *object = co_await objectAt(reader, directory);
  if (!object || (object->header.type != desktopfs::kTypeDirectory)) {
    co_return nullptr;
  }

  // Read unless it has no blocks: one being made, or one whose list is not loaded yet, as a
  // directory nothing has listed since the mount, which a replay of the intent log changes.
  if (!object->listing && (!object->blocks.empty() || (!object->loaded && object->header.size))) {
    std::vector<desktopfs::Record> ignored;
    if (!co_await records(reader, directory, ignored)) {
      co_return nullptr;
    }
    object = co_await objectAt(reader, directory);
  }

  // A directory with no blocks yet has no names.
  if (object && !object->listing && object->header.size == 0) {
    object->listing = std::make_unique<Listing>();
  }
  co_return object ? object->listing.get() : nullptr;
}

base::Async<bool> DesktopFormat::findRecord(Reader &reader, Inode directory,
                                            const std::string &name, desktopfs::Record &into) {
  auto *listing = co_await listingOf(reader, directory);
  if (!listing) {
    co_return false;
  }

  auto spelled = listing->spellings.find(folded(name));
  if (spelled == listing->spellings.end()) {
    co_return false;
  }

  const auto &slot = listing->slots.at(spelled->second);
  auto offset = slot.offset;
  co_return desktopfs::readRecord(listing->blocks[slot.block].data(), offset, into);
}

base::Async<bool> DesktopFormat::changeRecords(Reader &reader, Inode directory,
                                               const std::string *removed,
                                               const desktopfs::Record *added, bool freeing) {
  auto *object = co_await objectAt(reader, directory);
  if (!object || !co_await load(reader, *object)) {
    co_return false;
  }
  auto *listing = co_await listingOf(reader, directory);
  object = co_await objectAt(reader, directory);
  if (!listing || !object) {
    co_return false;
  }

  // Edited in place, under naming_, so no reader sees it part way. A removed name's record becomes
  // a hole; an added one goes after the last record, in a new block if it does not fit there. A
  // failure drops the listing, since the blocks it describes were not installed, and the next
  // reader reads the directory as it is.
  auto &edited = *listing;
  auto abandon = [this, directory]() {
    auto known = objects_.find(directory);
    if (known != objects_.end()) {
      known->second->listing.reset();
    }
  };
  std::set<size_t> touched;
  if (removed) {
    auto slot = edited.slots.find(*removed);
    if (slot == edited.slots.end()) {
      abandon();
      co_return false;
    }
    memset(edited.blocks[slot->second.block].data() + slot->second.offset, 0, 8);
    edited.dead += slot->second.length;
    touched.insert(slot->second.block);
    edited.spellings.erase(folded(*removed));
    edited.slots.erase(slot);
  }

  if (added) {
    auto length = (desktopfs::kDirectoryRecordSize + added->name.size() + 7) & ~size_t{7};
    if ((length > desktopfs::kBlockSize) || edited.slots.contains(added->name)) {
      abandon();
      co_return false;
    }
    if (edited.blocks.empty() || (edited.ends.back() + length > desktopfs::kBlockSize)) {
      edited.blocks.emplace_back(desktopfs::kBlockSize, 0);
      edited.ends.push_back(0);
    }

    auto block = edited.blocks.size() - 1;
    auto *to = edited.blocks[block].data() + edited.ends[block];
    for (unsigned byte = 0; byte < 8; ++byte) {
      to[byte] = static_cast<uint8_t>(added->object >> (8 * byte));
    }
    for (unsigned byte = 0; byte < 4; ++byte) {
      to[8 + byte] = static_cast<uint8_t>(length >> (8 * byte));
    }
    to[12] = static_cast<uint8_t>(added->name.size());
    to[13] = static_cast<uint8_t>(added->name.size() >> 8);
    to[14] = static_cast<uint8_t>(added->type);
    to[15] = static_cast<uint8_t>(added->flags);
    memcpy(to + desktopfs::kDirectoryRecordSize, added->name.data(), added->name.size());
    edited.slots[added->name] = {block, edited.ends[block], length};
    edited.spellings[folded(added->name)] = added->name;
    edited.ends[block] += length;
    touched.insert(block);
  }

  // Half holes: packed afresh from what it names, in the order the blocks hold them.
  auto bytes = edited.blocks.size() * desktopfs::kBlockSize;
  if ((edited.dead * 2 > bytes) && (edited.blocks.size() > 1)) {
    std::vector<desktopfs::Record> kept;
    for (size_t index = 0; index < edited.blocks.size(); ++index) {
      size_t offset = 0;
      desktopfs::Record record;
      for (auto at = offset; desktopfs::readRecord(edited.blocks[index].data(), offset, record);
           at = offset) {
        auto slot = edited.slots.find(record.name);
        if (record.object && (slot != edited.slots.end()) && (slot->second.block == index) &&
            (slot->second.offset == at)) {
          kept.push_back(std::move(record));
        }
      }
    }

    std::vector<std::vector<uint8_t>> packed;
    if (!packRecords(kept, packed)) {
      abandon();
      co_return false;
    }
    co_return co_await setContents(reader, *object, packed, packed.size() * desktopfs::kBlockSize,
                                   freeing);
  }

  // Each changed block into a new one, and the one it replaces freed when installed, as a file's
  // are: nothing is written twice.
  std::vector<std::pair<size_t, desktopfs::Pointer>> written;
  for (auto index : touched) {
    auto where = co_await obtain(reader, object, freeing, 0, 0, true);
    desktopfs::Pointer pointer;
    if (!where || !co_await writeBlock(reader, where, edited.blocks[index].data(), pointer, 0)) {
      if (where) {
        untake(where);
      }
      for (const auto &[_, made] : written) {
        untake(placeOf(made));
      }
      abandon();
      co_return false;
    }
    written.emplace_back(index, pointer);
  }

  object = co_await objectAt(reader, directory);
  if (!object) {
    co_return false;
  }
  object->blocks.resize(edited.blocks.size());
  for (const auto &[index, pointer] : written) {
    give(object->blocks[index]);
    object->blocks.set(index, pointer);
    markChanged(*object, index);
  }
  object->header.size = bytes;
  object->loaded = true;
  object->rewritten = true;
  changed(*object);
  co_return true;
}

bool DesktopFormat::packRecords(const std::vector<desktopfs::Record> &from,
                                std::vector<std::vector<uint8_t>> &blocks) {
  // Packed afresh, for a directory with no blocks yet and one setRecords finds half holes.
  blocks.clear();
  blocks.emplace_back(desktopfs::kBlockSize, 0);
  size_t at = 0;

  for (const auto &record : from) {
    auto length = (desktopfs::kDirectoryRecordSize + record.name.size() + 7) & ~size_t{7};
    if (length > desktopfs::kBlockSize) {
      return false;
    }

    if (at + length > desktopfs::kBlockSize) {
      blocks.emplace_back(desktopfs::kBlockSize, 0);
      at = 0;
    }

    auto *to = blocks.back().data() + at;
    for (unsigned byte = 0; byte < 8; ++byte) {
      to[byte] = static_cast<uint8_t>(record.object >> (8 * byte));
    }
    for (unsigned byte = 0; byte < 4; ++byte) {
      to[8 + byte] = static_cast<uint8_t>(length >> (8 * byte));
    }
    to[12] = static_cast<uint8_t>(record.name.size());
    to[13] = static_cast<uint8_t>(record.name.size() >> 8);
    to[14] = static_cast<uint8_t>(record.type);
    to[15] = static_cast<uint8_t>(record.flags);
    memcpy(to + desktopfs::kDirectoryRecordSize, record.name.data(), record.name.size());
    at += length;
  }

  return true;
}

base::Async<bool> DesktopFormat::setContents(Reader &reader, Object &object,
                                             const std::vector<std::vector<uint8_t>> &blocks,
                                             uint64_t size, bool freeing) {
  // Installed only once the whole packing is written, so a failure leaves the object describing its
  // existing blocks rather than part of a new set.
  std::vector<desktopfs::Pointer> written;
  if (!co_await writeContents(reader, object, blocks, freeing, written)) {
    co_return false;
  }

  installContents(object, std::move(written), size);
  co_return true;
}

base::Async<bool> DesktopFormat::writeContents(Reader &reader, const Object &object,
                                               const std::vector<std::vector<uint8_t>> &blocks,
                                               bool freeing,
                                               std::vector<desktopfs::Pointer> &written) {
  // New blocks for all of it, and the old ones freed when installed: nothing is written twice.
  written.clear();
  written.reserve(blocks.size());

  auto abandon = [&]() {
    for (const auto &pointer : written) {
      untake(placeOf(pointer));
    }
    written.clear();
  };

  // A directory's records or a link's target, which are metadata, so mirrored.
  for (const auto &block : blocks) {
    auto where = co_await obtain(reader, &object, freeing, 0, 0, true);
    if (!where) {
      abandon();
      co_return false;
    }

    desktopfs::Pointer pointer;
    if (!co_await writeBlock(reader, where, block.data(), pointer, 0)) {
      untake(where);
      abandon();
      co_return false;
    }

    written.push_back(pointer);
  }

  co_return true;
}

void DesktopFormat::installContents(Object &object, std::vector<desktopfs::Pointer> written,
                                    uint64_t size) {
  object.listing.reset();
  release(object.blocks);
  object.blocks.clear();
  for (uint64_t index = 0; index < written.size(); ++index) {
    object.blocks.set(index, written[static_cast<size_t>(index)]);
    markChanged(object, index);
  }

  object.header.size = size;
  object.loaded = true;
  object.rewritten = true;
  changed(object);
}

base::Async<bool> DesktopFormat::describe(Reader &reader, Inode object, const std::string &name,
                                          Entry &into) {
  auto *found = co_await objectAt(reader, object);
  if (!found) {
    co_return false;
  }

  into = Entry{
      .name = name,
      .inode = object,
      .size = found->header.size,
      .kind = kindOf(found->header.type),
      .allocated = occupiedOf(*found) * desktopfs::kBlockSize,
      .mode = found->header.mode(),
      .compressed = found->header.compressed(),
      .modified = found->header.modified / desktopfs::kNanoseconds,

      // The tree of a compressed file covers its stream, which writes do not make.
      .readOnly = found->header.compressed(),
  };
  co_return true;
}

base::Async<bool> DesktopFormat::readPointers(Reader &reader,
                                              std::vector<desktopfs::Pointer> pointers,
                                              uint8_t *into) {
  auto perRead = reader.bufferSize() / desktopfs::kBlockSize;
  for (size_t at = 0; at < pointers.size();) {
    auto first = pointers[at].block;
    if (!first) {
      memset(into + at * desktopfs::kBlockSize, 0, desktopfs::kBlockSize);
      ++at;
      continue;
    }

    // As many consecutive blocks as fit in the buffer, in one transfer: the writer lays a chunk
    // down contiguously, so this is usually all of it.
    size_t run = 1;
    while ((run < perRead) && (at + run < pointers.size()) &&
           (pointers[at + run].block == first + run)) {
      ++run;
    }

    auto held = co_await reader.read(deviceBlock(first), static_cast<uint32_t>(run * perBlock_));
    if (!held) {
      co_return false;
    }

    memcpy(into + at * desktopfs::kBlockSize, held.data(), run * desktopfs::kBlockSize);
    for (size_t which = 0; which < run; ++which) {
      auto *bytes = into + (at + which) * desktopfs::kBlockSize;
      const auto &pointer = pointers[at + which];
      if (!decipher(pointer.key, first + which, bytes)) {
        co_return false;
      }
      if (checkOf(bytes) != pointer.check) {
        desktop::base::logError(
            "Block %llu of the volume does not match the pointer that named it.",
            static_cast<unsigned long long>(first + which));
        co_return false;
      }
    }
    at += run;
  }

  co_return true;
}

base::Async<bool> DesktopFormat::fetch(Reader &reader, Inode file, uint64_t offset, uint64_t length,
                                       uint8_t *into) {
  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kFs, "fetch");
  auto *object = co_await objectAt(reader, file);
  if (!object || !object->header.compressed()) {
    co_return false;
  }
  Busy busy(*this, *object);
  if (!co_await load(reader, *object)) {
    co_return false;
  }

  auto size = object->header.size;
  auto end = std::min(offset + length, size);

  // Past the end of the file, which is not a failure: the rest of the buffer already holds the
  // zeroes map() promises.
  if (offset >= end) {
    co_return true;
  }

  std::vector<uint8_t> packed(desktopfs::kChunkSize);
  std::vector<uint8_t> plain(desktopfs::kChunkSize);
  for (auto index = offset / desktopfs::kChunkSize; index * desktopfs::kChunkSize < end; ++index) {
    // The chunk's pointers, copied before anything awaits, since a change to the object would
    // replace them.
    object = co_await objectAt(reader, file);
    if (!object || !co_await load(reader, *object)) {
      co_return false;
    }
    auto firstBlock = index * desktopfs::kChunkBlocks;
    auto logical = std::min<uint64_t>(desktopfs::kChunkBlocks, object->blocks.size() - firstBlock);
    std::vector<desktopfs::Pointer> pointers;
    for (uint64_t at = 0; at < logical; ++at) {
      pointers.push_back(blockOf(*object, firstBlock + at));
    }

    auto chunkStart = index * desktopfs::kChunkSize;
    auto covers = std::min<uint64_t>(desktopfs::kChunkSize, size - chunkStart);
    auto flags = pointers.front().flags;
    auto algorithm =
        (flags & desktopfs::kPointerAlgorithmMask) >> desktopfs::kPointerAlgorithmShift;
    auto stored = static_cast<size_t>((flags & desktopfs::kPointerStoredMask) >>
                                      desktopfs::kPointerStoredShift);

    if (!algorithm) {
      if (!co_await readPointers(reader, pointers, plain.data())) {
        co_return false;
      }
    } else {
      // How it is compressed and in how many blocks, read from the volume, so checked: an algorithm
      // this does not know, or a count the chunk cannot hold, is damage.
      if ((algorithm != desktopfs::kAlgorithmLz4) || !stored || (stored >= logical)) {
        desktop::base::logError("A chunk of object %llu is stored in a way this does not read.",
                                static_cast<unsigned long long>(file));
        co_return false;
      }
      pointers.resize(stored);
      if (!co_await readPointers(reader, pointers, packed.data())) {
        co_return false;
      }

      auto bytes = static_cast<size_t>(packed[0]) | (static_cast<size_t>(packed[1]) << 8) |
                   (static_cast<size_t>(packed[2]) << 16) | (static_cast<size_t>(packed[3]) << 24);
      if ((bytes > stored * desktopfs::kBlockSize - 4) ||
          !desktop::lz4Expand(packed.data() + 4, bytes, plain.data(),
                              static_cast<size_t>(covers))) {
        desktop::base::logError("A compressed chunk of object %llu failed to decompress.",
                                static_cast<unsigned long long>(file));
        co_return false;
      }
    }

    // The part of this chunk the caller requested, which is all of it except at the two ends.
    auto from = offset > chunkStart ? offset - chunkStart : 0;
    auto to = std::min(end - chunkStart, covers);
    if (to > from) {
      memcpy(into + (chunkStart + from - offset), plain.data() + from,
             static_cast<size_t>(to - from));
    }
  }

  co_return true;
}

base::Async<SystemCallError> DesktopFormat::list(Reader &reader, Inode directory,
                                                 std::vector<Entry> &into) {
  // Through records() rather than rereading blocks, so a listing and create()'s conflict check
  // agree. Under naming_, so the directory is not changed part way through the read.
  std::vector<desktopfs::Record> held;
  {
    auto naming = co_await naming_->lock();
    if (!co_await records(reader, directory, held)) {
      co_return SystemCallError::kUnexpected;
    }
  }

  for (const auto &record : held) {
    Entry entry;
    if (!co_await describe(reader, record.object, record.name, entry)) {
      co_return SystemCallError::kUnexpected;
    }

    into.push_back(std::move(entry));
  }

  co_return SystemCallError::kSuccess;
}

base::Async<bool> DesktopFormat::readLink(Reader &reader, Inode link, std::string &into) {
  auto *object = co_await objectAt(reader, link);
  if (!object || (object->header.type != desktopfs::kTypeSymlink)) {
    co_return false;
  }

  // A link's target is its entire contents, so it is read like any small object. A target longer
  // than a path can be is rejected here, since nothing could have written it.
  if (object->header.size > desktopfs::kBlockSize) {
    co_return false;
  }

  std::vector<uint8_t> bytes;
  if (!co_await readBytes(reader, *object, bytes)) {
    co_return false;
  }

  into.assign(reinterpret_cast<const char *>(bytes.data()),
              static_cast<size_t>(object->header.size));
  co_return !into.empty();
}

namespace {

// The position of a name in a directory's records, or the end.
size_t indexOf(const std::vector<desktopfs::Record> &records, const std::string &name) {
  for (size_t index = 0; index < records.size(); ++index) {
    if (filesystem::sameName(records[index].name, name)) {
      return index;
    }
  }

  return records.size();
}
} // namespace

base::Async<DesktopFormat::Object *> DesktopFormat::objectOf(Reader &reader, const Place &place,
                                                             Inode &number) {
  if (place.orphan()) {
    auto *object = co_await objectAt(reader, place.inode);
    number = place.inode;
    co_return (object && object->orphaned) ? object : nullptr;
  }

  // An object number names one file for as long as it exists, which a place the library holds
  // with one does, so the file is found by it rather than by reading its directory's records, which
  // cost every write in a directory of thousands what the directory holds. Until the library
  // hears of a removal, its place names the orphan, which is still the same file.
  if (place.inode) {
    auto *object = co_await objectAt(reader, place.inode);
    number = place.inode;
    co_return (object && (object->header.type != desktopfs::kTypeNone)) ? object : nullptr;
  }

  // Under naming_, as list() reads, so the directory is not changed part way through the read.
  std::vector<desktopfs::Record> held;
  {
    auto naming = co_await naming_->lock();
    if (!co_await records(reader, place.directory, held)) {
      co_return nullptr;
    }
  }

  auto at = indexOf(held, place.name);
  if (at == held.size()) {
    co_return nullptr;
  }

  number = held[at].object;
  co_return co_await objectAt(reader, number);
}

base::Async<bool> DesktopFormat::allocate(Reader &reader, const Place &file, uint64_t offset,
                                          uint64_t length, uint64_t modified, Entry &into) {
  if (halted_) {
    co_return false;
  }

  Inode number = 0;
  auto *object = co_await objectOf(reader, file, number);
  if (!object || (object->header.type != desktopfs::kTypeFile)) {
    co_return false;
  }

  // Only what the file covers. A run extends to the end of its last byte's page, and the volume has
  // nowhere to store writes into that slack: the length is what setSize was given, not a page
  // boundary.
  auto end = offset + length;
  if (end > object->header.size) {
    end = object->header.size;
  }

  if (offset >= end) {
    co_return co_await describe(reader, number, file.name, into);
  }

  // A block set aside for each page granted that has none yet, which writeback takes its block
  // against: a full volume is ENOSPC here, at write(), and never at writeback, which has nowhere
  // to report it. A page granted again before writeback wrote it keeps what it had.
  auto first = offset / desktopfs::kBlockSize;
  auto last = (end + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize;
  for (auto index = first; index < last; ++index) {
    if (object->reserved.contains(index)) {
      continue;
    }
    if (!co_await setAside(reader, object)) {
      co_return false;
    }
    marking(*object, index);
    object->reserved.insert(index);
    ++marks_;
  }

  object->header.modified = modified * desktopfs::kNanoseconds;
  changed(*object);
  co_return co_await describe(reader, number, file.name, into);
}

base::Async<Extent> DesktopFormat::place(Reader &reader, Inode file, uint64_t offset,
                                         uint64_t length) {
  Extent answer;
  if (halted_ || (offset % desktopfs::kBlockSize)) {
    co_return answer;
  }

  auto *object = co_await objectAt(reader, file);
  if (!object || (object->header.type != desktopfs::kTypeFile)) {
    co_return answer;
  }
  Busy busy(*this, *object);
  auto first = offset / desktopfs::kBlockSize;
  if (!co_await load(reader, *object) ||
      !co_await ensure(reader, *object, first ? first - 1 : 0,
                       first + std::max<uint64_t>(1, length / desktopfs::kBlockSize))) {
    co_return answer;
  }

  // A run of new blocks, as long as the range when the blocks after the first are free. Next to
  // the block before it in the file, so a file written in order lies in order and reads in few
  // requests; a write of a fault's worth or more, or one growing the file, may start a run of its
  // own (takeNear). A block placed before and never written, as by a transfer that failed, is
  // placed again.
  //
  // The whole run under the key in use when it started, which sending() encrypts it under and
  // wrote() records, even if a conversion starts while this awaits; a block placed before goes
  // under it too, since it is written again.
  auto key = key_;
  auto index = offset / desktopfs::kBlockSize;
  auto count = std::max<uint64_t>(1, length / desktopfs::kBlockSize);
  uint64_t start = 0;
  uint64_t taken = 0;
  for (; taken < count; ++taken) {
    object = co_await objectAt(reader, file);
    if (!object) {
      co_return answer;
    }

    auto at = index + taken;
    auto block = uint64_t{0};
    if (auto known = object->placed.find(at); known != object->placed.end()) {
      block = known->second.block;
    } else {
      auto goal = taken ? start + taken : uint64_t{0};
      if (!taken && at && (blockOf(*object, at - 1).block)) {
        goal = blockOf(*object, at - 1).block + 1;
      }
      auto streaming = (at >= object->blocks.size()) || (count >= kStreamingWrite);

      // What allocate() set aside for the page is taken without asking whether there is room, which
      // it asked, unless a discard holds every free block.
      auto wanted = streaming ? count - taken : 0;
      marking(*object, at);
      auto reservation = object->reserved.erase(at) != 0;
      if (reservation) {
        --reserved_;
        block = (goal || wanted) ? takeNear(goal, wanted) : take();
      }
      if (!block) {
        block = co_await obtain(reader, object, false, goal, wanted);
        object = co_await objectAt(reader, file);
      }
      if (!block || !object) {
        if (block) {
          untake(block);
        } else if (object && reservation) {
          marking(*object, at);
          object->reserved.insert(at);
          ++reserved_;
          ++marks_;
        }
        break;
      }
      marking(*object, at);
      object->placed[at] = {block, {}, 0, 0, key};
      ++marks_;
      activate(*object);
    }

    // A block that does not go on from the run waits, placed, for the next.
    if (!taken) {
      start = block;
    } else if (block != start + taken) {
      break;
    }
    object->placed[at].key = key;
  }

  if (taken) {
    answer.block = deviceBlock(start);
    answer.length = taken * desktopfs::kBlockSize;
    answer.key = key;
  }
  co_return answer;
}

base::Async<bool> DesktopFormat::wrote(Reader &reader, Inode file, uint64_t offset,
                                       const uint8_t *bytes, uint64_t length) {
  if (halted_) {
    co_return false;
  }

  if ((offset % desktopfs::kBlockSize) || (length % desktopfs::kBlockSize)) {
    co_return false;
  }

  auto *object = co_await objectAt(reader, file);
  if (!object) {
    co_return false;
  }
  Busy busy(*this, *object);
  if (!co_await load(reader, *object) ||
      !co_await ensure(reader, *object, offset / desktopfs::kBlockSize,
                       (offset + length) / desktopfs::kBlockSize)) {
    co_return false;
  }

  // Each block written goes where place() put it, with the check of what it holds, and frees the
  // one it replaces once the next commit no longer names it. The library moves the bytes; this is
  // the only place the format sees them.
  for (uint64_t done = 0; done < length; done += desktopfs::kBlockSize) {
    auto index = (offset + done) / desktopfs::kBlockSize;
    auto placed = object->placed.find(index);
    if (placed == object->placed.end()) {
      desktop::base::logError("A block of object %llu was written where nothing was placed.",
                              static_cast<unsigned long long>(file));
      co_return false;
    }

    // Writeback encrypted it with sending(), under the key place() put it under.
    auto pointer = placed->second;
    pointer.check = checkOf(bytes + done);

    give(object->blocks[index]);
    object->blocks.set(index, pointer);
    markChanged(*object, index);
    object->placed.erase(index);
  }

  object->rewritten = true;
  changed(*object);
  co_return true;
}

base::Async<SystemCallError> DesktopFormat::truncate(Reader &reader, const Place &file,
                                                     uint64_t size, uint64_t modified,
                                                     Entry &into) {
  if (halted_) {
    co_return SystemCallError::kUnexpected;
  }

  Inode number = 0;
  auto *object = co_await objectOf(reader, file, number);
  if (!object || (object->header.type == desktopfs::kTypeDirectory)) {
    co_return SystemCallError::kUnexpected;
  }

  Busy busy(*this, *object);
  if (!co_await load(reader, *object)) {
    co_return SystemCallError::kUnexpected;
  }

  // The runs of the new last block and of every block past it, whose blocks shortening frees.
  auto wanted = (size + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize;
  if (!co_await ensure(reader, *object, wanted ? wanted - 1 : 0,
                       std::max(object->blocks.size(), treeOf(*object).count))) {
    co_return SystemCallError::kUnexpected;
  }

  // A shorter file's new last block has its slack cleared, the part of this that is not arithmetic.
  //
  // The bytes past the new length are old file contents, and a block keeping them would expose them
  // again the next time the file grew: bytes past the length read as zeroes only because the fill
  // path zeroes past the current length. So the block is rewritten (to a new block, like everything
  // here) with its tail cleared. A last block that is a hole already reads as zeroes.
  //
  // A file growing, or set to the length it has, has no old contents past its length to clear, and
  // keeps its last block as it is: what the library writes back is zeros past the length.
  //
  // Done before anything changes, since obtaining a block may commit, and the commit must find the
  // object as it was.
  auto tail = static_cast<size_t>(size % desktopfs::kBlockSize);
  desktopfs::Pointer cleared;
  if (tail && (size < object->header.size) && blockOf(*object, wanted - 1).block) {
    // Before claiming a buffer, since a commit made while obtaining it claims one too.
    auto where = co_await obtain(reader, object, false);
    if (!where) {
      co_return SystemCallError::kNoMemory;
    }

    auto scratch = co_await reader.claim();
    if (!scratch) {
      untake(where);
      co_return SystemCallError::kUnexpected;
    }

    auto from = blockOf(*object, wanted - 1);
    auto source = co_await reader.read(deviceBlock(from.block), perBlock_);
    if (!source) {
      untake(where);
      co_return SystemCallError::kUnexpected;
    }

    memcpy(scratch.data(), source.data(), desktopfs::kBlockSize);
    if (!decipher(from.key, from.block, scratch.data())) {
      untake(where);
      co_return SystemCallError::kUnexpected;
    }
    memset(scratch.data() + tail, 0, desktopfs::kBlockSize - tail);
    auto check = checkOf(scratch.data());
    auto key = key_;
    encipher(key, where, scratch.data());

    if (!co_await reader.write(deviceBlock(where), perBlock_, scratch)) {
      untake(where);
      co_return SystemCallError::kUnexpected;
    }

    cleared = {where, check, 0, 0, key};
  }

  // Shrinking frees the blocks past the new end, and what was placed or set aside for them, since
  // no writeback is under way: the library's write lock keeps them apart. Each is marked changed,
  // so the next commit publishes a hole there even if the file grows back first. Growing leaves
  // holes, which read as zeroes and cost nothing until written.
  object->blocks.each(wanted, UINT64_MAX, [&](uint64_t index, const desktopfs::Pointer &pointer) {
    give(pointer);
    markChanged(*object, index);
  });
  if (size < object->header.size) {
    unplace(*object, wanted);
  }
  if (wanted < object->blocks.size()) {
    object->trimmed = std::min(object->trimmed, wanted);
  }
  object->blocks.resize(wanted);

  // The cleared block, written here, in place of the last.
  if (cleared.block) {
    give(object->blocks[wanted - 1]);
    object->blocks.set(wanted - 1, cleared);
    markChanged(*object, wanted - 1);
  }

  object->header.size = size;
  object->header.modified = modified * desktopfs::kNanoseconds;
  object->rewritten = true;
  changed(*object);
  co_return co_await describe(reader, number, file.name, into) ? SystemCallError::kSuccess
                                                               : SystemCallError::kUnexpected;
}

base::Async<bool> DesktopFormat::punch(Reader &reader, const Place &file, uint64_t offset,
                                       uint64_t length, uint64_t modified, Entry &into) {
  if (halted_ || (offset % desktopfs::kBlockSize) || (length % desktopfs::kBlockSize)) {
    co_return false;
  }

  Inode number = 0;
  auto *object = co_await objectOf(reader, file, number);
  if (!object || (object->header.type != desktopfs::kTypeFile)) {
    co_return false;
  }

  Busy busy(*this, *object);
  if (!co_await load(reader, *object) ||
      !co_await ensure(reader, *object, offset / desktopfs::kBlockSize,
                       (offset + length) / desktopfs::kBlockSize)) {
    co_return false;
  }

  // Each block in the range is given up and its pointer becomes a hole, which reads as zeroes, as
  // truncation gives up the blocks past a new end; what was placed or set aside for the range goes
  // with it, since no writeback is under way: the library's write lock keeps them apart. A hole is
  // a pointer like any other, so the intent log records one put where data was, and replay puts it
  // back (services/storage.md#the-intent-log).
  auto first = offset / desktopfs::kBlockSize;
  auto last = (offset + length) / desktopfs::kBlockSize;
  std::vector<uint64_t> punched;
  object->blocks.each(first, last, [&](uint64_t index, const desktopfs::Pointer &pointer) {
    give(pointer);
    punched.push_back(index);
  });
  for (auto index : punched) {
    object->blocks.set(index, {});
    markChanged(*object, index);
  }
  unplace(*object, first, last);

  object->header.modified = modified * desktopfs::kNanoseconds;
  object->rewritten = true;
  changed(*object);
  co_return co_await describe(reader, number, file.name, into);
}

base::Async<SystemCallError> DesktopFormat::setModified(Reader &reader, const Place &target,
                                                        uint64_t modified, Entry &into) {
  if (halted_) {
    co_return SystemCallError::kUnexpected;
  }

  Inode number = 0;
  auto *object = co_await objectOf(reader, target, number);
  if (!object) {
    co_return SystemCallError::kUnexpected;
  }

  // A file's time goes in the record of its data; another's in no record.
  object->header.modified = modified * desktopfs::kNanoseconds;
  changed(*object);
  if (object->header.type != desktopfs::kTypeFile) {
    breakJournal();
  }
  co_return co_await describe(reader, number, target.name, into) ? SystemCallError::kSuccess
                                                                 : SystemCallError::kUnexpected;
}

base::Async<SystemCallError> DesktopFormat::setMode(Reader &reader, const Place &target,
                                                    uint16_t mode, Entry &into) {
  if (halted_) {
    co_return SystemCallError::kUnexpected;
  }

  Inode number = 0;
  auto *object = co_await objectOf(reader, target, number);
  if (!object || (object->header.type == desktopfs::kTypeSymlink)) {
    co_return SystemCallError::kUnexpected;
  }

  object->header.setMode(mode);
  changed(*object);
  if (object->header.type != desktopfs::kTypeFile) {
    breakJournal();
  }
  co_return co_await describe(reader, number, target.name, into) ? SystemCallError::kSuccess
                                                                 : SystemCallError::kUnexpected;
}

base::Async<SystemCallError> DesktopFormat::create(Reader &reader, Inode directory,
                                                   const std::string &name, bool isDirectory,
                                                   uint16_t mode, uint64_t modified, Entry &into) {
  co_return co_await make(reader, directory, name,
                          isDirectory ? desktopfs::kTypeDirectory : desktopfs::kTypeFile, mode, {},
                          modified, into);
}

base::Async<SystemCallError> DesktopFormat::createLink(Reader &reader, Inode directory,
                                                       const std::string &name,
                                                       const std::string &target, uint64_t modified,
                                                       Entry &into) {
  // One block, which readLink() relies on. The library's limit is below it.
  if (target.empty() || (target.size() > desktopfs::kBlockSize)) {
    co_return SystemCallError::kInvalid;
  }

  co_return co_await make(reader, directory, name, desktopfs::kTypeSymlink, kLinkMode, target,
                          modified, into);
}

base::Async<SystemCallError> DesktopFormat::make(Reader &reader, Inode directory,
                                                 const std::string &name, uint16_t type,
                                                 uint16_t mode, const std::string &target,
                                                 uint64_t modified, Entry &into) {
  if (halted_) {
    co_return SystemCallError::kUnexpected;
  }

  if (name.empty() || (name.size() > desktopfs::kMaximumNameLength)) {
    co_return SystemCallError::kBadFormat;
  }

  // A directory's records are read, changed and written back with awaits between; see naming_.
  auto naming = co_await naming_->lock();

  desktopfs::Record existing;
  if (!co_await listingOf(reader, directory)) {
    co_return SystemCallError::kUnexpected;
  }
  if (co_await findRecord(reader, directory, name, existing)) {
    co_return SystemCallError::kExists;
  }

  auto number = takeObject();
  auto made = std::make_unique<Object>();
  made->header.type = type;
  made->header.setMode(mode);
  made->header.modified = modified * desktopfs::kNanoseconds;
  made->header.created = made->header.modified;
  made->header.parent = directory;
  made->loaded = true;
  made->dirty = true;
  made->named = false;

  // Stays at this address: nothing else can take the number while naming_ is held.
  auto *object = made.get();
  install(number, std::move(made));
  dirty_ = true;

  // An empty directory is one block with no records rather than nothing, so reading it uses the
  // same code as any other directory.
  //
  // A step failing here, as one can on a full volume, leaves an object nothing names. It is
  // removed again, with whatever it took, so its number and blocks are not lost for good.
  if ((type == desktopfs::kTypeDirectory) && !co_await setRecords(reader, number, {})) {
    forgetObject(number, *object);
    co_return SystemCallError::kNoMemory;
  }

  // A link's target is its contents, written now, since no File channel will ever write them.
  if (type == desktopfs::kTypeSymlink) {
    std::vector<std::vector<uint8_t>> contents(1, std::vector<uint8_t>(desktopfs::kBlockSize, 0));
    memcpy(contents.front().data(), target.data(), target.size());
    if (!co_await setContents(reader, *object, contents, target.size(), false)) {
      forgetObject(number, *object);
      co_return SystemCallError::kNoMemory;
    }
  }

  desktopfs::Record record{
      .object = number,
      .length = 0,
      .type = type,
      .flags = 0,
      .name = name,
  };

  if (!co_await changeRecords(reader, directory, nullptr, &record, false)) {
    forgetObject(number, *object);
    co_return SystemCallError::kNoMemory;
  }

  // Set with the directory's change, which nothing awaits between, so the commit that publishes
  // the name publishes the object.
  object->named = true;

  // A file made is a record the intent log can hold, so fsync of it need not commit; a directory
  // or a link, with blocks of its own, is not.
  if (type == desktopfs::kTypeFile) {
    journal({.kind = desktopfs::kLogMake,
             .object = number,
             .modified = object->header.modified,
             .flags = type,
             .mode = object->header.mode(),
             .directory = directory,
             .name = name});
    remember(*object);
  } else {
    breakJournal();
  }

  co_return co_await describe(reader, number, name, into) ? SystemCallError::kSuccess
                                                          : SystemCallError::kUnexpected;
}

base::Async<SystemCallError> DesktopFormat::remove(Reader &reader, Inode directory,
                                                   const std::string &name) {
  if (halted_) {
    co_return SystemCallError::kUnexpected;
  }

  // A directory's records are read, changed and written back with awaits between; see naming_.
  auto naming = co_await naming_->lock();

  desktopfs::Record found;
  if (!co_await findRecord(reader, directory, name, found)) {
    co_return SystemCallError::kNotFound;
  }

  auto number = found.object;
  auto *object = co_await objectAt(reader, number);
  if (!object) {
    co_return SystemCallError::kUnexpected;
  }

  // A non-empty directory is refused rather than emptied, since its contents are for their owners
  // to remove.
  if (object->header.type == desktopfs::kTypeDirectory) {
    auto *inside = co_await listingOf(reader, number);
    if (!inside) {
      co_return SystemCallError::kUnexpected;
    }
    if (!inside->slots.empty()) {
      co_return SystemCallError::kNotReady;
    }
    object = co_await objectAt(reader, number);
    if (!object) {
      co_return SystemCallError::kUnexpected;
    }
  }

  // Frees everything it occupied, data and tree alike, which loading puts in memory, and holds
  // until then.
  Busy busy(*this, *object);
  if (!co_await load(reader, *object) || !co_await ensureAll(reader, *object)) {
    co_return SystemCallError::kUnexpected;
  }

  // The directory record is removed first, since it is the last step that can fail. Clearing the
  // object first would, on failure, leave a record naming nothing: a name that could be neither
  // looked up nor created again.
  // Nothing awaited between the two: the object keeps its number while a name holds it, so the
  // pointer is still its.
  if (!co_await changeRecords(reader, directory, &found.name, nullptr, true)) {
    co_return SystemCallError::kNoMemory;
  }
  forgetObject(number, *object);

  // Only a file's name goes in a record: the library removes files with orphan().
  breakJournal();
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> DesktopFormat::orphan(Reader &reader, Inode directory,
                                                   const std::string &name, Inode &into) {
  if (halted_) {
    co_return SystemCallError::kUnexpected;
  }

  // A directory's records are read, changed and written back with awaits between; see naming_.
  auto naming = co_await naming_->lock();

  desktopfs::Record found;
  if (!co_await findRecord(reader, directory, name, found)) {
    co_return SystemCallError::kNotFound;
  }

  auto number = found.object;
  auto *object = co_await objectAt(reader, number);
  if (!object || (object->header.type != desktopfs::kTypeFile)) {
    co_return SystemCallError::kUnexpected;
  }

  // Loaded now, and all of it held, since no tree will be published for it again: from here on its
  // block list is the only description of its data.
  Busy busy(*this, *object);
  if (!co_await load(reader, *object) || !co_await ensureAll(reader, *object)) {
    co_return SystemCallError::kUnexpected;
  }

  if (!co_await changeRecords(reader, directory, &found.name, nullptr, true)) {
    co_return SystemCallError::kNoMemory;
  }

  // Set with the directory's change, which nothing awaits between, so a commit publishes either
  // the record and the object or neither. One already writing publishes both as they were when it
  // started, and the next one neither.
  object->orphaned = true;
  changed(*object);
  journal({.kind = desktopfs::kLogRemove,
           .object = number,
           .directory = directory,
           .name = found.name});
  remember(*object);
  into = number;
  co_return SystemCallError::kSuccess;
}

base::Async<bool> DesktopFormat::release(Reader &reader, Inode orphan) {
  // Gives the object's number back, as remove does; see naming_.
  auto naming = co_await naming_->lock();

  auto *object = co_await objectAt(reader, orphan);
  if (!object || !object->orphaned) {
    co_return false;
  }

  object->orphaned = false;
  forgetObject(orphan, *object);
  co_return true;
}

base::Async<bool> DesktopFormat::draft(Reader &reader, Inode near, uint16_t mode, uint64_t modified,
                                       Entry &into) {
  if (halted_ || snapshotOf_ || superblock_.sealed()) {
    co_return false;
  }

  // Takes a number as create() does; see naming_.
  auto naming = co_await naming_->lock();
  auto *beside = co_await objectAt(reader, near);
  if (!beside || (beside->header.type != desktopfs::kTypeFile)) {
    co_return false;
  }

  // An orphan from the start: named, so no commit waits for a name, and orphaned, so every commit
  // publishes its slot cleared and its blocks free, and release() frees it. Its parent is the
  // directory of the file it is beside, as repair would put it back.
  auto number = takeObject();
  auto made = std::make_unique<Object>();
  made->header.type = desktopfs::kTypeFile;
  made->header.setMode(mode);
  made->header.modified = modified * desktopfs::kNanoseconds;
  made->header.created = made->header.modified;
  made->header.parent = beside->header.parent;
  made->loaded = true;
  made->dirty = true;
  made->orphaned = true;
  auto *object = made.get();
  install(number, std::move(made));
  dirty_ = true;

  journal({.kind = desktopfs::kLogMake,
           .object = number,
           .modified = object->header.modified,
           .flags = desktopfs::kTypeFile,
           .mode = object->header.mode(),
           .directory = object->header.parent});
  remember(*object);
  co_return co_await describe(reader, number, {}, into);
}

void DesktopFormat::swapContents(Object &one, Object &other) {
  // Nothing either had placed or set aside for writeback stays: the library wrote both back and
  // dropped the pages it had granted.
  unplace(one, 0);
  unplace(other, 0);

  // The tree each has as published goes with its blocks, and so do the indices changed since, so
  // the next commit rewrites each from the nodes it now has. A compressed file's flag is how its
  // tree is stored.
  std::swap(one.blocks, other.blocks);
  std::swap(one.tree, other.tree);
  std::swap(one.trimmed, other.trimmed);
  std::swap(one.changed, other.changed);
  for (auto *each : {&one, &other}) {
    each->lowestNodes = each->changed.size() + each->lent;
    each->lastLowest = UINT64_MAX;
  }
  std::swap(one.header.size, other.header.size);
  std::swap(one.header.levels, other.header.levels);
  std::swap(one.header.root, other.header.root);
  std::swap(one.header.modified, other.header.modified);
  std::swap(one.header.flags, other.header.flags);

  // A tree given blocks another file names since the last commit can be published only by a commit,
  // whichever file now has it.
  std::swap(one.cloned, other.cloned);

  for (auto *object : {&one, &other}) {
    object->rewritten = true;
    object->grafted = true;
    changed(*object);
    crowd(*object);
  }

  // The leaves cached describe what each had.
  leaves_.clear();
  ++leafGeneration_;
}

base::Async<bool> DesktopFormat::exchange(Reader &reader, const Place &one, const Place &other,
                                          Entry &oneInto, Entry &otherInto) {
  if (halted_ || snapshotOf_ || superblock_.sealed()) {
    co_return false;
  }

  Inode first = 0;
  Inode second = 0;
  auto *a = co_await objectOf(reader, one, first);
  auto *b = co_await objectOf(reader, other, second);
  auto file = [](const Object *object) {
    return object && (object->header.type == desktopfs::kTypeFile) && !object->header.compressed();
  };
  if (!file(a) || !file(b) || (first == second)) {
    co_return false;
  }

  // No commit may be publishing either while they swap, or it would install the tree it took from
  // one in the other.
  auto held = co_await committing_->lock();
  for (;;) {
    a = co_await objectAt(reader, first);
    b = co_await objectAt(reader, second);
    if (!file(a) || !file(b) || !co_await load(reader, *a) || !co_await load(reader, *b)) {
      co_return false;
    }
    a = co_await objectAt(reader, first);
    b = co_await objectAt(reader, second);
    if (file(a) && file(b) && a->loaded && b->loaded) {
      break;
    }
  }

  // A record says it if a replay of the log reaches both; otherwise only a commit does, as for an
  // orphan made before the checkpoint.
  if (replayable(*a) && replayable(*b)) {
    journal({.kind = desktopfs::kLogExchange, .object = first, .other = second});
  } else {
    breakJournal();
  }
  swapContents(*a, *b);

  co_return co_await describe(reader, first, one.name, oneInto) &&
      co_await describe(reader, second, other.name, otherInto);
}

void DesktopFormat::forgetObject(Inode number, Object &object) {
  // Called with no await since the caller's change to the records that named the object, so no
  // commit can come between the two: it would publish the object with no name.
  //
  // A commit still writing took the object's tree with it, and frees the tree it publishes once it
  // finds the object gone. See commitLocked.
  //
  // Every run of its block list is held, which the caller saw to (ensureAll()), since this cannot
  // read one: a run not held would be lost.
  auto end = std::max(object.blocks.size(), treeOf(object).count);
  if (heldUntil(object, 0, end) != end) {
    desktop::base::logError("Object %llu was removed without all of its blocks, which are lost.",
                            static_cast<unsigned long long>(number));
  }
  release(object.blocks);
  giveTree(object.tree);
  unplace(object, 0);

  object.blocks.clear();
  object.listing.reset();
  object.tree = {};
  object.lentTree = nullptr;
  object.trimmed = kUntrimmed;
  object.changed.clear();
  object.header = desktopfs::ObjectHeader{};
  object.loaded = true;
  object.named = true;
  changed(object);
  giveObject(number);
}

base::Async<SystemCallError> DesktopFormat::rename(Reader &reader, Inode directory,
                                                   const std::string &name, Inode into,
                                                   const std::string &to, bool replace,
                                                   Entry &renamed, Inode &displaced) {
  if (halted_) {
    co_return SystemCallError::kUnexpected;
  }

  if (to.empty() || (to.size() > desktopfs::kMaximumNameLength)) {
    co_return SystemCallError::kBadFormat;
  }

  // Directory records are read, changed and written back with awaits between; see naming_.
  auto naming = co_await naming_->lock();

  auto moving = into != directory;
  std::vector<desktopfs::Record> source;
  std::vector<desktopfs::Record> destination;
  if (!co_await records(reader, directory, source) ||
      (moving && !co_await records(reader, into, destination))) {
    co_return SystemCallError::kUnexpected;
  }

  auto &target = moving ? destination : source;
  auto at = indexOf(source, name);
  auto existing = indexOf(target, to);
  if (at == source.size()) {
    co_return SystemCallError::kNotFound;
  }
  if (!moving && (existing == at)) {
    co_return SystemCallError::kExists;
  }

  auto number = source[at].object;

  // What the destination held, which goes in the same step as the rename. Prepared first, since
  // everything that can fail must fail before either directory changes.
  Object *replaced = nullptr;
  Inode replacedNumber = 0;
  std::optional<Busy> replacing;
  if (existing != target.size()) {
    if (!replace) {
      co_return SystemCallError::kExists;
    }

    replacedNumber = target[existing].object;
    replaced = co_await objectAt(reader, replacedNumber);
    auto *renaming = co_await objectAt(reader, number);
    // A file may replace a link and a link a file, but a directory only a directory.
    auto directories = [](const Object &object) {
      return object.header.type == desktopfs::kTypeDirectory;
    };
    if (!replaced || !renaming || (directories(*replaced) != directories(*renaming))) {
      co_return SystemCallError::kUnexpected;
    }

    if (replaced->header.type == desktopfs::kTypeDirectory) {
      std::vector<desktopfs::Record> inside;
      if (!co_await records(reader, replacedNumber, inside)) {
        co_return SystemCallError::kUnexpected;
      }
      if (!inside.empty()) {
        co_return SystemCallError::kNotReady;
      }
    }

    // A file is orphaned, as orphan() leaves one, and anything else freed with its tree, as
    // remove() frees it. Both need the block list and tree, which loading reads, all of it held.
    replacing.emplace(*this, *replaced);
    if (!co_await load(reader, *replaced) || !co_await ensureAll(reader, *replaced)) {
      co_return SystemCallError::kUnexpected;
    }
  }

  auto record = source[at];
  auto spelled = record.name;
  record.name = to;
  if (!moving) {
    source[at] = record;
    if (existing != source.size()) {
      source.erase(source.begin() + static_cast<long>(existing));
    }
  } else {
    source.erase(source.begin() + static_cast<long>(at));
    if (existing != destination.size()) {
      destination[existing] = record;
    } else {
      destination.push_back(record);
    }
  }

  auto *from = co_await objectAt(reader, directory);
  auto *receiving = moving ? co_await objectAt(reader, into) : from;
  if (!from || !receiving || !co_await load(reader, *from) ||
      (moving && !co_await load(reader, *receiving))) {
    co_return SystemCallError::kUnexpected;
  }

  // The object moved, whose header names the directory it is in. naming_ keeps its name, and so the
  // object, in place while this waits.
  auto *moved = moving ? co_await objectAt(reader, number) : nullptr;
  if (moving && !moved) {
    co_return SystemCallError::kUnexpected;
  }

  std::vector<std::vector<uint8_t>> fromBlocks;
  std::vector<std::vector<uint8_t>> intoBlocks;
  if (!packRecords(source, fromBlocks) || (moving && !packRecords(destination, intoBlocks))) {
    co_return SystemCallError::kUnexpected;
  }

  // A directory losing a name may use the margin a removal does (see takeData), as may one whose
  // new name replaces another, since what that frees is the point.
  std::vector<desktopfs::Pointer> fromWritten;
  std::vector<desktopfs::Pointer> intoWritten;
  if (!co_await writeContents(reader, *from, fromBlocks, moving || replaced, fromWritten)) {
    co_return SystemCallError::kNoMemory;
  }
  if (moving &&
      !co_await writeContents(reader, *receiving, intoBlocks, replaced != nullptr, intoWritten)) {
    for (const auto &pointer : fromWritten) {
      untake(placeOf(pointer));
    }
    co_return SystemCallError::kNoMemory;
  }

  // From here to the end of the replaced object's change nothing awaits, so a commit takes either
  // the volume before the rename or after it: never the name in both directories or neither, and
  // never the replaced object without its name. See services/storage.md.
  installContents(*from, std::move(fromWritten), fromBlocks.size() * desktopfs::kBlockSize);
  if (moving) {
    installContents(*receiving, std::move(intoWritten), intoBlocks.size() * desktopfs::kBlockSize);
    moved->header.parent = into;
    changed(*moved);
  }

  if (replaced && (replaced->header.type == desktopfs::kTypeFile)) {
    replaced->orphaned = true;
    changed(*replaced);
    displaced = replacedNumber;
  } else if (replaced) {
    forgetObject(replacedNumber, *replaced);
  }

  // A file's name moved, over a file's or none, goes in a record; anything else does not.
  if ((record.type == desktopfs::kTypeFile) &&
      (!replaced || (replaced->header.type == desktopfs::kTypeFile))) {
    journal({.kind = desktopfs::kLogRename,
             .object = number,
             .flags = static_cast<uint16_t>(replaced ? desktopfs::kLogReplace : 0),
             .directory = directory,
             .into = into,
             .name = spelled,
             .to = to});
    if (replaced) {
      remember(*replaced);
    }
  } else {
    breakJournal();
  }

  co_return co_await describe(reader, number, to, renamed) ? SystemCallError::kSuccess
                                                           : SystemCallError::kUnexpected;
}

// The seal, the last check before a mount serves anything: a volume that does not match what it
// was built as is not mounted.
base::Async<bool> DesktopFormat::verify(Reader &reader) {
  // A volume returned to a snapshot as it was probed records that before it serves anything, so a
  // mount after does not revert it again, where its device can be written.
  if (reverted_ && !snapshotOf_ && !reader.readOnly()) {
    auto held = co_await committing_->lock();
    if (reverted_ && !co_await commitLocked(reader)) {
      desktop::base::logWarning("%s was returned to its snapshot and could not record it; its next "
                                "mount returns it again.",
                                superblock_.label.c_str());
    }
  }

  // Every writable volume fills its partition, so one whose partition was extended grows to fill it
  // before it serves anything. A volume that started to grow and stopped goes on from where its
  // device says it got to. See services/storage.md#growing.
  if (!superblock_.sealed() && !snapshotOf_ && !replica_) {
    auto held = co_await committing_->lock();
    if (!co_await grow(reader)) {
      desktop::base::logError("%s could not grow to fill its partition.",
                              superblock_.label.c_str());
      co_return false;
    }
  }

  if (!superblock_.sealed()) {
    co_return true;
  }

  // The seal covers the superblock, with its check and digest read as zeros, and the checkpoint,
  // whose tree every read checks a block against: a SHA-256 in the pointer that names it. So this
  // reads nothing more, and a block changed at any time is caught when it is read.
  std::vector<uint8_t> bare = sealedSuperblock_;
  memset(bare.data() + desktopfs::kSuperCheckOffset, 0, 16);
  memset(bare.data() + desktopfs::kSuperDigestOffset, 0, desktopfs::kDigestSize);
  desktopfs::Digest digest;
  digest.add(bare.data(), bare.size());
  digest.add(storedCheckpoint_.data(), storedCheckpoint_.size());
  uint8_t found[desktopfs::kDigestSize];
  digest.finish(found);

  if (memcmp(found, superblock_.digest, sizeof(found))) {
    desktop::base::logError("%s does not match the digest it was sealed with.",
                            superblock_.label.c_str());
    co_return false;
  }

  desktop::base::logInfo("%s matches the digest it was sealed with, and may not be written to.",
                         superblock_.label.c_str());
  co_return true;
}

bool DesktopFormat::superblockWritable(const Reader &reader) const {
  // Not for a locked volume, whose probe stops before it would commit.
  return committing_ && !locked_ && !superblock_.sealed() && !snapshotOf_ && !replica_ &&
         !halted_ && !reader.readOnly();
}

base::Async<bool>
DesktopFormat::editSuperblock(Reader &reader,
                              const std::function<void(desktopfs::Superblock &)> &edit) {
  auto turn = co_await committing_->lock();
  auto replacement = superblock_;
  edit(replacement);
  uint8_t superblock[desktopfs::kBlockSize];
  desktopfs::writeSuperblock(superblock, replacement);
  for (auto end : {true, false}) {
    auto held = co_await reader.claim();
    if (!held) {
      co_return false;
    }
    memcpy(held.data(), superblock, desktopfs::kBlockSize);
    auto at = desktopfs::rootBlock(superblock_.blockCount, desktopfs::kSuperblockBlock, end);
    if (!co_await reader.write(deviceBlock(at), perBlock_, held) || !co_await reader.flush()) {
      co_return false;
    }
  }
  superblock_ = std::move(replacement);
  co_return true;
}

base::Async<bool> DesktopFormat::renewIdentity(Reader &reader) {
  if (!superblockWritable(reader)) {
    co_return false;
  }

  // A random UUID, version 4 in RFC 9562's terms, as tools/mkdesktopfs.py --uuid random makes.
  uint8_t uuid[desktopfs::kUuidSize];
  if (getentropy(uuid, sizeof(uuid))) {
    co_return false;
  }
  uuid[6] = static_cast<uint8_t>((uuid[6] & 0x0f) | 0x40);
  uuid[8] = static_cast<uint8_t>((uuid[8] & 0x3f) | 0x80);
  if (!co_await editSuperblock(reader, [&](desktopfs::Superblock &renewed) {
        memcpy(renewed.uuid, uuid, sizeof(uuid));
        renewed.identifier = "desktopfs:" + desktopfs::formatUuid(uuid);
      })) {
    co_return false;
  }

  identifier_ = superblock_.identifier;
  desktop::base::logInfo("%s is now %s.", superblock_.label.c_str(), identifier_.c_str());
  co_return true;
}

base::Async<bool> DesktopFormat::setUserVolume(Reader &reader, bool userVolume) {
  if (!superblockWritable(reader)) {
    co_return false;
  }
  if (((superblock_.flags & desktopfs::kVolumeUser) != 0) == userVolume) {
    co_return true;
  }

  if (!co_await editSuperblock(reader, [&](desktopfs::Superblock &marked) {
        marked.flags = static_cast<uint16_t>(userVolume ? (marked.flags | desktopfs::kVolumeUser)
                                                        : (marked.flags & ~desktopfs::kVolumeUser));
      })) {
    co_return false;
  }

  desktop::base::logInfo("%s is %s a user volume.", superblock_.label.c_str(),
                         userVolume ? "now" : "no longer");
  co_return true;
}

base::Async<SystemCallError> DesktopFormat::setLabel(Reader &reader, const std::string &label,
                                                     uint64_t) {
  if (!superblockWritable(reader)) {
    co_return SystemCallError::kNoCall;
  }
  if ((label.size() > desktopfs::kLabelSize) || !text::valid(label)) {
    co_return SystemCallError::kInvalid;
  }
  if (!co_await editSuperblock(reader,
                               [&](desktopfs::Superblock &labeled) { labeled.label = label; })) {
    co_return SystemCallError::kUnexpected;
  }
  label_ = superblock_.label;
  co_return SystemCallError::kSuccess;
}

base::Async<bool> DesktopFormat::grow(Reader &reader) {
  // Asked again, since the partition may have been extended since the probe described it.
  if (halted_ || locked_ || converting_ || !co_await reader.describe() || reader.readOnly()) {
    co_return true;
  }

  // Room for a root area past the old one, so the new one is written over nothing a checkpoint
  // names, and a block count a pointer can name.
  auto was = superblock_.blockCount;
  auto blocks = reader.blockCount() / perBlock_;
  if ((blocks < was + desktopfs::kRootAreaBlocks) || (blocks > desktopfs::kPointerFieldMask)) {
    co_return true;
  }

  // The key area as the newer copy holds it, read while the old geometry says where the end's is,
  // or zeros for a volume in the clear. An encrypted volume whose key area cannot be read waits
  // for a mount that can, rather than leave zeros where a copy of its keys belongs.
  std::vector<uint8_t> area(desktopfs::kKeyAreaBlocks * desktopfs::kBlockSize, 0);
  uint64_t keyGeneration = 0;
  std::vector<uint8_t> keys;
  if (!co_await readKeys(reader, keyGeneration, keys)) {
    if (!ciphers_.empty()) {
      co_return true;
    }
  } else if (!desktopfs::writeKeyArea(area.data(), keyGeneration, keys)) {
    co_return false;
  }

  desktop::base::logInfo("%s grows from %llu to %llu blocks to fill its partition.",
                         superblock_.label.c_str(), static_cast<unsigned long long>(was),
                         static_cast<unsigned long long>(blocks));

  // In memory: the map covers the new blocks, free but for the new root area, and the old root
  // area stays used until the volume no longer ends there, so nothing is written over it while a
  // mount would still read it. Bits past the old end in its last byte described nothing, and are
  // cleared with the rest.
  superblock_.blockCount = blocks;
  freeMap_.resize(static_cast<size_t>((blocks + 7) / 8), 0);
  for (auto block = was; (block < blocks) && (block % 8); ++block) {
    freeMap_[block / 8] &= static_cast<uint8_t>(~(1u << (block % 8)));
  }
  for (uint64_t at = 0; at < desktopfs::kRootAreaBlocks; ++at) {
    auto block = desktopfs::rootBlock(blocks, at, true);
    freeMap_[block / 8] |= static_cast<uint8_t>(1u << (block % 8));
  }
  free_ += blocks - was - desktopfs::kRootAreaBlocks;

  // Every map block from the one holding the old end on is written by the next commit, those past
  // the old map's end for the first time, so none counts anything yet.
  auto mapBlocks =
      static_cast<size_t>((freeMap_.size() + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize);
  mapUsed_.resize(mapBlocks, 0);
  mapDirty_.resize(mapBlocks, true);
  mapDirty_[static_cast<size_t>(was / kMapSpan)] = true;
  if (discards_) {
    undiscardedAll_ = true;
  }

  // The new root area's key area and checkpoint slots: zeros in every slot, since whatever the
  // blocks held before could pass for a checkpoint. A buffer of its own, given back before each
  // commit, which claims its own.
  auto held = co_await reader.claim();
  if (!held) {
    co_return false;
  }
  for (uint32_t which = 0; which < desktopfs::kKeyAreaBlocks; ++which) {
    auto at = desktopfs::rootBlock(blocks, desktopfs::kKeyAreaFirst + which, true);
    memcpy(held.data(), area.data() + which * desktopfs::kBlockSize, desktopfs::kBlockSize);
    if (!co_await reader.write(deviceBlock(at), perBlock_, held)) {
      co_return false;
    }
  }
  memset(held.data(), 0, desktopfs::kBlockSize);
  for (uint32_t slot = 0; slot < desktopfs::kCheckpointCount; ++slot) {
    auto at = desktopfs::rootBlock(blocks, desktopfs::kCheckpointFirst + slot, true);
    if (!co_await reader.write(deviceBlock(at), perBlock_, held)) {
      co_return false;
    }
  }

  // A checkpoint naming the enlarged map, in the new root area alone, and only then the superblocks
  // naming the new size: the copy at the end, then block 0, which is what a mount reads, each
  // behind a barrier. Until block 0 is on the device a mount finds the volume as it was, and after,
  // that checkpoint, whose map has the old root area free.
  held = {};
  growingFrom_ = was;
  dirty_ = true;
  auto committed = co_await commitLocked(reader);
  growingFrom_ = 0;
  if (!committed) {
    co_return false;
  }

  held = co_await reader.claim();
  if (!held) {
    co_return false;
  }
  uint8_t superblock[desktopfs::kBlockSize];
  desktopfs::writeSuperblock(superblock, superblock_);
  for (auto end : {true, false}) {
    memcpy(held.data(), superblock, desktopfs::kBlockSize);
    auto at = desktopfs::rootBlock(blocks, desktopfs::kSuperblockBlock, end);
    if (!co_await reader.write(deviceBlock(at), perBlock_, held) || !co_await reader.flush()) {
      co_return false;
    }
  }

  held = {};

  // The old root area is now inside the volume and holds nothing it reads, so it is free in memory
  // too, and a commit puts the new checkpoint in both root areas.
  for (uint64_t at = 0; at < desktopfs::kRootAreaBlocks; ++at) {
    auto block = desktopfs::rootBlock(was, at, true);
    freeMap_[block / 8] &= static_cast<uint8_t>(~(1u << (block % 8)));
    mapDirty_[static_cast<size_t>(block / kMapSpan)] = true;
    ++free_;
  }
  dirty_ = true;
  co_return co_await commitLocked(reader);
}

std::string DesktopFormat::seal() const {
  if (!superblock_.sealed()) {
    return {};
  }

  static constexpr char kDigits[] = "0123456789abcdef";
  std::string hex;
  hex.reserve(desktopfs::kDigestSize * 2);
  for (auto byte : superblock_.digest) {
    hex += kDigits[byte >> 4];
    hex += kDigits[byte & 0xf];
  }
  return hex;
}

base::Async<bool> DesktopFormat::readSnapshots(Reader &reader,
                                               std::vector<desktopfs::Snapshot> &into) {
  // Counted again at mount and not yet written, which is what the table holds as far as anything
  // that changes it is concerned.
  if (restated_) {
    into = *restated_;
    co_return true;
  }

  std::vector<uint8_t> bytes;
  if (!co_await readData(reader, snapshots_.blocks, bytes)) {
    co_return false;
  }

  bytes.resize(static_cast<size_t>(snapshots_.header.size));
  for (size_t at = 0; at + desktopfs::kSnapshotRecordSize <= bytes.size();
       at += desktopfs::kSnapshotRecordSize) {
    desktopfs::Snapshot kept;
    if (desktopfs::readSnapshot(bytes.data() + at, kept)) {
      into.push_back(std::move(kept));
    }
  }

  // Oldest first, which forgetting relies on to find a snapshot's neighbors. They are written in
  // that order; sorting keeps a damaged table from misleading it.
  std::stable_sort(into.begin(), into.end(), [](const auto &one, const auto &other) {
    return one.generation < other.generation;
  });
  co_return true;
}

base::Async<bool> DesktopFormat::writeStructure(Reader &reader, const std::vector<uint8_t> &bytes,
                                                bool freeing, Structure &into) {
  auto count = (bytes.size() + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize;
  std::vector<uint64_t> changed;
  for (uint64_t index = 0; index < count; ++index) {
    changed.push_back(index);
  }

  auto edit = plan(Tree{}, count, changed, [](uint64_t) { return desktopfs::Pointer{}; });

  // takeData rather than obtain: the caller holds committing_, so this cannot commit to make room.
  std::vector<uint64_t> taken;
  auto abandon = [&]() {
    for (auto block : taken) {
      untake(block);
    }
  };

  for (uint64_t index = 0; index < count + edit.nodes.size(); ++index) {
    auto block = takeData(nullptr, freeing, 0, 0, true);
    if (!block) {
      abandon();
      co_return false;
    }
    taken.push_back(block);
  }

  uint8_t block[desktopfs::kBlockSize];
  for (uint64_t index = 0; index < count; ++index) {
    auto at = static_cast<size_t>(index) * desktopfs::kBlockSize;
    memset(block, 0, sizeof(block));
    memcpy(block, bytes.data() + at, std::min<size_t>(desktopfs::kBlockSize, bytes.size() - at));

    desktopfs::Pointer written;
    if (!co_await writeBlock(reader, taken[static_cast<size_t>(index)], block, written)) {
      abandon();
      co_return false;
    }
    edit.data.emplace_back(index, written);
  }

  std::vector<uint64_t> nodes(taken.begin() + static_cast<long>(count), taken.end());
  std::vector<uint64_t> unused;
  if (!co_await writeEdit(reader, edit, nodes, unused)) {
    abandon();
    co_return false;
  }

  for (auto place : unused) {
    untake(place);
  }

  into = {};
  into.header.type = desktopfs::kTypeFile;
  into.header.size = bytes.size();
  into.header.levels = edit.levels;
  into.header.root = edit.root;
  into.blocks.resize(count);
  for (const auto &[index, pointer] : edit.data) {
    into.blocks.set(index, pointer);
  }
  apply(into.tree, edit);
  co_return true;
}

base::Async<bool> DesktopFormat::readDead(Reader &reader, const desktopfs::ObjectHeader &header,
                                          Structure &list, std::vector<desktopfs::Freed> &into) {
  list = {};
  list.header = header;
  std::vector<uint8_t> bytes;
  if (!co_await readTree(reader, header, header.blocks(), list.tree, list.blocks) ||
      !co_await readData(reader, list.blocks, bytes)) {
    co_return false;
  }

  auto count = std::min<uint64_t>(header.size, bytes.size()) / desktopfs::kFreedSize;
  for (uint64_t index = 0; index < count; ++index) {
    auto entry = desktopfs::readFreed(bytes.data(), static_cast<uint32_t>(index));
    if (entry.block) {
      into.push_back(entry);
    }
  }

  co_return true;
}

void DesktopFormat::giveStructure(const Structure &structure) {
  // Straight to pendingFree_ rather than through give(): no snapshot holds one of the volume's own
  // structures, since none is in an object table.
  auto free = [this](const desktopfs::Pointer &pointer) {
    eachBlock(pointer, [&](uint64_t block) { pendingFree_.push_back({block, pointer.birth}); });
  };

  structure.blocks.each([&](uint64_t, const desktopfs::Pointer &pointer) { free(pointer); });
  for (const auto &level : structure.tree.levels) {
    level.each([&](uint64_t, const desktopfs::Pointer &pointer) { free(pointer); });
  }
}

namespace {

// The snapshot table's contents.
std::vector<uint8_t> encodeSnapshots(const std::vector<desktopfs::Snapshot> &from) {
  std::vector<uint8_t> bytes(from.size() * desktopfs::kSnapshotRecordSize, 0);
  for (size_t index = 0; index < from.size(); ++index) {
    desktopfs::writeSnapshot(bytes.data() + index * desktopfs::kSnapshotRecordSize, from[index]);
  }
  return bytes;
}
} // namespace

base::Async<SystemCallError> DesktopFormat::snapshot(Reader &reader, const std::string &name,
                                                     uint64_t when) {
  if (halted_ || snapshotOf_) {
    co_return SystemCallError::kUnexpected;
  }

  if (name.empty() || (name.size() > desktopfs::kMaximumSnapshotName)) {
    co_return SystemCallError::kInvalid;
  }

  auto held = co_await committing_->lock();

  // A snapshot would keep blocks under the key a conversion is leaving, which it could then not
  // let go of; and a revert waiting for the next mount goes to the newest snapshot, which this
  // would replace.
  if (converting_) {
    desktop::base::logWarning("%s is being converted to another key, and keeps no snapshot until "
                              "that is done.",
                              label_.c_str());
    co_return SystemCallError::kBusy;
  }
  if (revert_) {
    desktop::base::logWarning("%s is to revert to a snapshot when next mounted, and keeps no other "
                              "until then.",
                              label_.c_str());
    co_return SystemCallError::kBusy;
  }

  // A replica holds what it received, and the next stream it receives starts from its newest
  // snapshot, which one taken here would replace.
  if (replica_) {
    co_return SystemCallError::kAccessDenied;
  }

  // Commit everything first, so the kept root is one on the volume rather than only in memory.
  if (!co_await commitLocked(reader)) {
    co_return SystemCallError::kUnexpected;
  }

  desktopfs::Snapshot kept{
      .time = when * desktopfs::kNanoseconds,
      .kind = desktopfs::kSnapshotTaken,
      .name = name,
  };

  // An identity of its own, which a stream sent from it names.
  if (getentropy(kept.uuid, sizeof(kept.uuid))) {
    co_return SystemCallError::kUnexpected;
  }
  co_return co_await keep(reader, std::move(kept));
}

base::Async<SystemCallError> DesktopFormat::keep(Reader &reader, desktopfs::Snapshot adding) {
  std::vector<desktopfs::Snapshot> kept;
  if (!co_await readSnapshots(reader, kept)) {
    co_return SystemCallError::kUnexpected;
  }

  for (const auto &one : kept) {
    if ((one.name == adding.name) || !memcmp(one.uuid, adding.uuid, sizeof(one.uuid))) {
      co_return SystemCallError::kExists;
    }
  }

  // Once a snapshot is held, removals put what it holds on a dead list rather than freeing it, and
  // the list needs room to grow. That room has to be there already: a full volume holding a
  // snapshot could otherwise free nothing.
  if (free_ <= commitNeeds(nullptr, true) + deadSpace()) {
    desktop::base::logWarning("Keeping %s as \"%s\" needs room it does not have.", label_.c_str(),
                              adding.name.c_str());
    co_return SystemCallError::kNoMemory;
  }

  // The snapshot that was the newest stops gaining blocks it alone holds, and records how many,
  // which the checkpoint kept for it.
  if (!kept.empty()) {
    kept.back().held = held_;
  }

  // The live volume's dead list goes with the snapshot. It lists what was freed since the snapshot
  // before this one that the one before may hold, which is this snapshot's to keep; the volume
  // starts a new one. Nothing changes it meanwhile, since only commits do.
  adding.generation = checkpoint_.generation;
  adding.held = 0;
  adding.table = checkpoint_.table;
  adding.dead = dead_.header;
  kept.push_back(std::move(adding));

  Structure table;
  if (!co_await writeStructure(reader, encodeSnapshots(kept), false, table)) {
    co_return SystemCallError::kNoMemory;
  }

  // From here nothing awaits until the commit that publishes it all. Blocks freed while the commit
  // above wrote, or since, may be in the checkpoint it wrote, which is now kept, so they wait on
  // the new dead list rather than being reused: all but those no commit published, which have no
  // birth and are in no checkpoint.
  previous_ = newest_;
  newest_ = checkpoint_.generation;
  held_ = 0;
  std::erase_if(pendingFree_, [this](const desktopfs::Freed &entry) {
    if (!entry.birth) {
      return false;
    }
    deadPending_.push_back(entry);
    return true;
  });
  dead_ = {};

  giveStructure(snapshots_);
  snapshots_ = std::move(table);
  restated_.reset();
  dirty_ = true;
  co_return (co_await commitLocked(reader)) ? SystemCallError::kSuccess
                                            : SystemCallError::kUnexpected;
}

base::Async<bool> DesktopFormat::listSnapshots(Reader &reader, std::vector<SnapshotInfo> &into) {
  std::vector<desktopfs::Snapshot> kept;
  if (!co_await readSnapshots(reader, kept)) {
    co_return false;
  }

  for (size_t at = 0; at < kept.size(); ++at) {
    auto &one = kept[at];
    into.push_back(SnapshotInfo{
        .name = std::move(one.name),
        .time = one.time / desktopfs::kNanoseconds,
        .generation = one.generation,
        .held = (at + 1 == kept.size()) ? held_ : one.held,
        .mounted = mountedSnapshots_->contains(one.generation),
        .reverting = revert_ && (revert_ == one.generation),
        .uuid = std::vector<uint8_t>(one.uuid, one.uuid + sizeof(one.uuid)),
        .received = one.kind == desktopfs::kSnapshotReceived,
    });
  }

  co_return true;
}

namespace {

// How many entries of a dead list were born after a generation.
uint64_t bornAfter(const std::vector<desktopfs::Freed> &entries, uint64_t generation) {
  return static_cast<uint64_t>(
      std::count_if(entries.begin(), entries.end(), [generation](const desktopfs::Freed &entry) {
        return entry.birth > generation;
      }));
}
} // namespace

base::Async<SystemCallError> DesktopFormat::forgetSnapshot(Reader &reader,
                                                           const std::string &name) {
  if (halted_ || snapshotOf_) {
    co_return SystemCallError::kUnexpected;
  }

  auto held = co_await committing_->lock();

  std::vector<desktopfs::Snapshot> kept;
  if (!co_await readSnapshots(reader, kept)) {
    co_return SystemCallError::kUnexpected;
  }

  size_t at = 0;
  while ((at < kept.size()) && (kept[at].name != name)) {
    ++at;
  }

  if (at == kept.size()) {
    co_return SystemCallError::kNotFound;
  }

  // A mounted snapshot is read from its blocks, which forgetting it would free, as is one a stream
  // is sent from or since; and the one a revert waits for has to be there when the volume is next
  // mounted.
  if (mountedSnapshots_->contains(kept[at].generation) || sending_.contains(kept[at].generation) ||
      (revert_ == kept[at].generation)) {
    co_return SystemCallError::kBusy;
  }

  auto previous = at ? kept[at - 1].generation : uint64_t{0};
  auto earlier = (at >= 2) ? kept[at - 2].generation : uint64_t{0};
  auto newest = (at + 1 == kept.size());

  // The dead list of what follows this snapshot, the next one or the live volume: blocks freed
  // between the two that were born no later than this one, and may be in it. Those born after the
  // one before it are in no other snapshot, so they are freed. The rest may be in the one before,
  // and stay listed, joined by this snapshot's own list, all of whose blocks were born no later
  // than the one before.
  Structure following;
  Structure own;
  std::vector<desktopfs::Freed> after;
  std::vector<desktopfs::Freed> before;
  if (!co_await readDead(reader, newest ? dead_.header : kept[at + 1].dead, following, after) ||
      !co_await readDead(reader, kept[at].dead, own, before)) {
    co_return SystemCallError::kUnexpected;
  }

  std::vector<desktopfs::Freed> list;
  std::vector<desktopfs::Freed> freeing;
  for (const auto &entry : after) {
    (entry.birth > previous ? freeing : list).push_back(entry);
  }
  list.insert(list.end(), before.begin(), before.end());

  // What each neighbor now holds alone. The one before is followed by the merged list, and holds of
  // it what was born after the one before that. The one after now comes after the one before, so it
  // holds alone what of its follower's list was born after that one, which may be more than it
  // held.
  auto heldBefore = bornAfter(list, earlier);
  uint64_t heldAfter = 0;
  if (!newest) {
    Structure beyond;
    std::vector<desktopfs::Freed> entries;
    if (!co_await readDead(reader, (at + 2 < kept.size()) ? kept[at + 2].dead : dead_.header,
                           beyond, entries)) {
      co_return SystemCallError::kUnexpected;
    }
    heldAfter = bornAfter(entries, previous);
  }

  // Written afresh, which needs room for the list while the two it replaces are still named. With a
  // snapshot held, allocation for data leaves that room; see deadSpace.
  std::vector<uint8_t> bytes(list.size() * desktopfs::kFreedSize, 0);
  for (size_t index = 0; index < list.size(); ++index) {
    desktopfs::writeFreed(bytes.data(), static_cast<uint32_t>(index), list[index]);
  }

  Structure merged;
  if (!co_await writeStructure(reader, bytes, true, merged)) {
    co_return SystemCallError::kNoMemory;
  }

  if (!newest) {
    kept[at + 1].dead = merged.header;
    kept[at + 1].held = (at + 2 < kept.size()) ? heldAfter : 0;
  }
  if (at && !newest) {
    kept[at - 1].held = heldBefore;
  }
  if (at && newest) {
    kept[at - 1].held = 0;
  }
  kept.erase(kept.begin() + static_cast<long>(at));

  Structure table;
  if (!co_await writeStructure(reader, encodeSnapshots(kept), true, table)) {
    auto unwritten = [this](uint64_t, const desktopfs::Pointer &pointer) {
      untake(placeOf(pointer));
    };
    merged.blocks.each(unwritten);
    for (const auto &level : merged.tree.levels) {
      level.each(unwritten);
    }
    co_return SystemCallError::kNoMemory;
  }

  // From here nothing awaits until the commit that publishes it all. What is freed is still named
  // by this snapshot until then, as pendingFree_ provides for.
  pendingFree_.insert(pendingFree_.end(), freeing.begin(), freeing.end());
  giveStructure(own);
  giveStructure(following);
  giveStructure(snapshots_);
  snapshots_ = std::move(table);
  restated_.reset();

  newest_ = kept.empty() ? uint64_t{0} : kept.back().generation;
  previous_ = (kept.size() >= 2) ? kept[kept.size() - 2].generation : uint64_t{0};
  if (newest) {
    dead_ = std::move(merged);
    held_ = at ? heldBefore : 0;

    // Blocks freed since the last commit that were born after the snapshot before this one were
    // held only by this one.
    std::erase_if(deadPending_, [this, previous](const desktopfs::Freed &entry) {
      if (entry.birth <= previous) {
        return false;
      }
      pendingFree_.push_back(entry);
      return true;
    });
  } else if (at + 2 == kept.size() + 1) {
    // The snapshot after this one is the newest, which the checkpoint counts for.
    held_ = heldAfter;
  }

  dirty_ = true;
  co_return (co_await commitLocked(reader)) ? SystemCallError::kSuccess
                                            : SystemCallError::kUnexpected;
}

base::Async<SystemCallError> DesktopFormat::revert(Reader &reader, const std::string &name) {
  if (halted_ || snapshotOf_ || superblock_.sealed()) {
    co_return SystemCallError::kUnexpected;
  }

  auto held = co_await committing_->lock();
  std::vector<desktopfs::Snapshot> kept;
  if (!co_await readSnapshots(reader, kept)) {
    co_return SystemCallError::kUnexpected;
  }

  // Taken back, or asked for: the newest snapshot only, as ZFS's rollback has it, since a dead list
  // assumes one line of snapshots, each newer than the last.
  uint64_t wanted = 0;
  if (name.empty()) {
    if (!revert_) {
      co_return SystemCallError::kNotFound;
    }
  } else {
    auto found = std::find_if(kept.begin(), kept.end(),
                              [&](const desktopfs::Snapshot &one) { return one.name == name; });
    if (found == kept.end()) {
      co_return SystemCallError::kNotFound;
    }
    if (found + 1 != kept.end()) {
      co_return SystemCallError::kInvalid;
    }
    wanted = found->generation;
  }

  // Recorded by a commit of its own, which every commit after carries until a mount reverts.
  auto was = revert_;
  revert_ = wanted;
  dirty_ = true;
  if (!co_await commitLocked(reader)) {
    revert_ = was;
    co_return SystemCallError::kUnexpected;
  }

  if (wanted) {
    desktop::base::logInfo("%s returns to \"%s\" when it is next mounted.", label_.c_str(),
                           name.c_str());
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> DesktopFormat::openSnapshot(Reader &reader, const std::string &name,
                                                         std::unique_ptr<Format> &into) {
  if (snapshotOf_ || locked_) {
    co_return SystemCallError::kInvalid;
  }

  std::vector<desktopfs::Snapshot> kept;
  if (!co_await readSnapshots(reader, kept)) {
    co_return SystemCallError::kUnexpected;
  }
  auto found = std::find_if(kept.begin(), kept.end(),
                            [&](const desktopfs::Snapshot &one) { return one.name == name; });
  if (found == kept.end()) {
    co_return SystemCallError::kNotFound;
  }

  // A volume of its own, read through its own reader, of which only the snapshot's table is new:
  // the superblock and the keys are the live volume's. See probeSnapshot.
  auto format = std::make_unique<DesktopFormat>();
  format->superblock_ = superblock_;
  format->label_ = label_;
  format->identifier_ = identifier_ + "@" + name;
  format->ciphers_ = ciphers_;
  format->checkpoint_.generation = found->generation;
  format->checkpoint_.table = found->table;
  format->snapshotOf_ = found->generation;
  format->mountedIn_ = mountedSnapshots_;
  ++(*mountedSnapshots_)[found->generation];
  into = std::move(format);
  co_return SystemCallError::kSuccess;
}

void DesktopFormat::detached() {
  if (!mountedIn_) {
    return;
  }

  auto known = mountedIn_->find(snapshotOf_);
  if ((known != mountedIn_->end()) && !--known->second) {
    mountedIn_->erase(known);
  }
  mountedIn_.reset();
}

base::Async<bool> DesktopFormat::probeSnapshot(Reader &reader) {
  auto blockSize = reader.blockSize();
  if (!blockSize || (desktopfs::kBlockSize % blockSize) || (blockSize > desktopfs::kBlockSize) ||
      (superblock_.blockCount > reader.blockCount() / (desktopfs::kBlockSize / blockSize))) {
    co_return false;
  }
  perBlock_ = desktopfs::kBlockSize / blockSize;

  // The snapshot's table and nothing else: no map, since nothing is allocated; no dead lists or
  // log, which are the live volume's. Its blocks stay as they are for as long as the snapshot is,
  // which forgetting it waits for.
  objects_.clear();
  active_.clear();
  leaves_.clear();
  nextObject_ = checkpoint_.table.size / desktopfs::kObjectHeaderSize;
  table_ = {};
  table_.header = checkpoint_.table;
  if (!co_await readTree(reader, table_.header, table_.header.blocks(), table_.tree,
                         table_.blocks)) {
    desktop::base::logError("The object table of %s's snapshot could not be read.", label_.c_str());
    co_return false;
  }

  auto *root = co_await objectAt(reader, desktopfs::kObjectRoot);
  if (!root || (root->header.type != desktopfs::kTypeDirectory)) {
    desktop::base::logError("The root of %s's snapshot is missing or is not a directory.",
                            label_.c_str());
    co_return false;
  }
  rootMode_ = root->header.mode();

  for (auto *mutex : {&committing_, &discardTurn_, &naming_, &scrubTurn_, &convertTurn_}) {
    if (!*mutex) {
      mutex->emplace(reader.executor());
    }
  }
  discards_ = false;
  co_return true;
}

base::Async<bool> DesktopFormat::recount(Reader &reader, std::vector<desktopfs::Snapshot> &kept) {
  // Each snapshot alone holds what of the list that follows it was born after the one before it.
  for (size_t at = 0; at < kept.size(); ++at) {
    Structure list;
    std::vector<desktopfs::Freed> entries;
    auto newest = (at + 1 == kept.size());
    if (!co_await readDead(reader, newest ? checkpoint_.dead : kept[at + 1].dead, list, entries)) {
      co_return false;
    }
    auto count = bornAfter(entries, at ? kept[at - 1].generation : uint64_t{0});
    if (newest) {
      held_ = count;
      kept[at].held = 0;
    } else {
      kept[at].held = count;
    }
  }
  restated_ = kept;
  desktop::base::logInfo("%s's snapshots were counted again.", superblock_.label.c_str());
  co_return true;
}

base::Async<bool> DesktopFormat::dropAfter(Reader &reader, const desktopfs::Pointer &root,
                                           uint32_t levels, uint64_t after) {
  // A node born no later than the snapshot names nothing born after it, since a change rewrites
  // every node above it.
  if (!root.block || (root.birth <= after)) {
    co_return true;
  }
  eachBlock(root, [&](uint64_t block) { pendingFree_.push_back({block, root.birth}); });
  if (!levels) {
    co_return true;
  }

  uint8_t node[desktopfs::kBlockSize];
  if (!co_await readBlock(reader, root, node)) {
    co_return false;
  }
  for (uint32_t slot = 0; slot < desktopfs::kFanout; ++slot) {
    if (!co_await dropAfter(reader, desktopfs::readPointer(node, slot), levels - 1, after)) {
      co_return false;
    }
  }
  co_return true;
}

base::Async<bool> DesktopFormat::revertLive(Reader &reader, const desktopfs::Snapshot &to) {
  desktop::base::logInfo("%s returns to its snapshot \"%s\".", superblock_.label.c_str(),
                         to.name.c_str());
  auto after = to.generation;
  auto drop = [&](const desktopfs::Pointer &pointer) {
    if (pointer.block && (pointer.birth > after)) {
      eachBlock(pointer, [&](uint64_t block) { pendingFree_.push_back({block, pointer.birth}); });
    }
  };

  // What the live volume uses that was born since: the table's nodes and blocks, and in each table
  // block born since, every object's tree from its root down to what was born no later.
  for (const auto &level : table_.tree.levels) {
    level.each([&](uint64_t, const desktopfs::Pointer &pointer) { drop(pointer); });
  }
  uint8_t block[desktopfs::kBlockSize];
  const auto &table = table_.blocks;
  for (auto index = table.next(0); index < table.size(); index = table.next(index + 1)) {
    auto pointer = table[index];
    if (pointer.birth <= after) {
      continue;
    }
    drop(pointer);
    if (!co_await readBlock(reader, pointer, block)) {
      co_return false;
    }
    for (size_t at = 0; at + desktopfs::kObjectHeaderSize <= desktopfs::kBlockSize;
         at += desktopfs::kObjectHeaderSize) {
      desktopfs::ObjectHeader header;
      if (desktopfs::readObjectHeader(block + at, header) &&
          (header.type != desktopfs::kTypeNone) &&
          !co_await dropAfter(reader, header.root, header.levels, after)) {
        co_return false;
      }
    }
  }

  // The live dead list holds blocks the snapshot holds and the live volume now uses again, as does
  // the kept list, which a mount would otherwise put on it.
  giveStructure(dead_);
  dead_ = {};
  giveStructure(kept_);
  kept_ = {};
  keptEntries_.clear();

  // The snapshot's table, and the object map made from it.
  checkpoint_.table = to.table;
  table_ = {};
  table_.header = to.table;
  std::vector<uint8_t> slots;
  if (!co_await readTree(reader, table_.header, table_.header.blocks(), table_.tree,
                         table_.blocks) ||
      !co_await readData(reader, table_.blocks, slots)) {
    co_return false;
  }
  // What files share, counted again from the snapshot's table: a clone since may have named its
  // blocks, and a file it holds may have been cloned since.
  if ((!shared_.empty() || checkpoint_.shared.size) && !co_await countShared(reader, to.table)) {
    co_return false;
  }

  nextObject_ = to.table.size / desktopfs::kObjectHeaderSize;
  std::vector<uint8_t> bits(static_cast<size_t>((nextObject_ + 7) / 8), 0);
  for (uint64_t number = 0; number < nextObject_; ++number) {
    desktopfs::ObjectHeader header;
    auto at = static_cast<size_t>(number * desktopfs::kObjectHeaderSize);
    if ((number < desktopfs::kFirstObject) ||
        ((at + desktopfs::kObjectHeaderSize <= slots.size()) &&
         desktopfs::readObjectHeader(slots.data() + at, header) &&
         (header.type != desktopfs::kTypeNone))) {
      bits[static_cast<size_t>(number / 8)] |= static_cast<uint8_t>(1u << (number % 8));
    }
  }
  reverted_ = std::move(bits);
  held_ = 0;
  revert_ = 0;
  dirty_ = true;
  co_return true;
}

uint32_t DesktopFormat::extraOf(uint64_t block) const {
  if (shared_.empty()) {
    return 0;
  }
  auto at = shared_.upper_bound(block);
  if (at == shared_.begin()) {
    return 0;
  }
  --at;
  return (block < at->first + at->second.length) ? at->second.extra : 0;
}

void DesktopFormat::share(uint64_t block, int64_t delta) {
  // The run holding the block, if any, split so the block is a run of its own.
  auto split = [this](uint64_t at) {
    auto found = shared_.upper_bound(at);
    if (found == shared_.begin()) {
      return;
    }
    --found;
    auto first = found->first;
    auto run = found->second;
    if ((at <= first) || (at >= first + run.length)) {
      return;
    }
    found->second.length = at - first;
    shared_[at] = {first + run.length - at, run.extra};
  };
  split(block);
  split(block + 1);

  auto extra = static_cast<int64_t>(extraOf(block)) + delta;
  shared_.erase(block);
  if (extra > 0) {
    shared_[block] = {1, static_cast<uint32_t>(extra)};
  }

  // Joined again with a neighbor that counts the same.
  auto join = [this](uint64_t at) {
    auto found = shared_.find(at);
    if ((found == shared_.end()) || (found == shared_.begin())) {
      return;
    }
    auto before = std::prev(found);
    if ((before->first + before->second.length == at) &&
        (before->second.extra == found->second.extra)) {
      before->second.length += found->second.length;
      shared_.erase(found);
    }
  };
  join(block + 1);
  join(block);
  sharedChanged_ = true;
}

base::Async<bool> DesktopFormat::loadShared(Reader &reader, const desktopfs::ObjectHeader &header) {
  shared_.clear();
  sharedChanged_ = false;
  sharedList_ = {};
  sharedList_.header = header;
  std::vector<uint8_t> bytes;
  if (!co_await readTree(reader, header, header.blocks(), sharedList_.tree, sharedList_.blocks) ||
      !co_await readData(reader, sharedList_.blocks, bytes)) {
    co_return false;
  }
  auto count = std::min<uint64_t>(header.size, bytes.size()) / desktopfs::kSharedSize;
  for (uint64_t index = 0; index < count; ++index) {
    auto run = desktopfs::readShared(bytes.data(), static_cast<uint32_t>(index));
    if (!run.block || !run.length || !run.extra || (run.block >= superblock_.blockCount) ||
        (run.length > superblock_.blockCount - run.block)) {
      co_return false;
    }
    shared_[run.block] = {run.length, run.extra};
  }
  co_return true;
}

base::Async<bool> DesktopFormat::publishShared(Reader &reader, Transaction &transaction) {
  if (!transaction.sharing) {
    co_return true;
  }

  // The table it replaces, which no snapshot holds, being one of the volume's own structures.
  auto replaced = [&](uint64_t, const desktopfs::Pointer &pointer) { stop(transaction, pointer); };
  sharedList_.blocks.each(replaced);
  for (const auto &level : sharedList_.tree.levels) {
    level.each(replaced);
  }

  constexpr uint64_t kPerBlock = desktopfs::kBlockSize / desktopfs::kSharedSize;
  auto count = (transaction.shared.size() + kPerBlock - 1) / kPerBlock;
  std::vector<uint64_t> changed;
  for (uint64_t index = 0; index < count; ++index) {
    changed.push_back(index);
  }

  auto &edit = transaction.sharedEdit;
  edit = plan(Tree{}, count, changed, [](uint64_t) { return desktopfs::Pointer{}; });

  std::vector<uint64_t> data;
  std::vector<uint64_t> nodes;
  if (!reserveFor(transaction, count, data) || !reserveFor(transaction, edit.nodes.size(), nodes)) {
    co_return false;
  }

  uint8_t block[desktopfs::kBlockSize];
  for (uint64_t index = 0; index < count; ++index) {
    memset(block, 0, sizeof(block));
    for (uint64_t slot = 0; slot < kPerBlock; ++slot) {
      auto at = index * kPerBlock + slot;
      if (at >= transaction.shared.size()) {
        break;
      }
      desktopfs::writeShared(block, static_cast<uint32_t>(slot),
                             transaction.shared[static_cast<size_t>(at)]);
    }

    desktopfs::Pointer written;
    if (!co_await writeBlock(reader, data[static_cast<size_t>(index)], block, written)) {
      co_return false;
    }
    edit.data.emplace_back(index, written);
  }

  std::vector<uint64_t> unused;
  if (!co_await writeEdit(reader, edit, nodes, unused)) {
    co_return false;
  }
  for (auto place : unused) {
    giveBack(transaction, place);
  }
  transaction.written += count + nodes.size() - unused.size();

  transaction.sharedHeader = desktopfs::ObjectHeader{};
  if (count) {
    transaction.sharedHeader.type = desktopfs::kTypeFile;
    transaction.sharedHeader.size = transaction.shared.size() * desktopfs::kSharedSize;
    transaction.sharedHeader.levels = edit.levels;
    transaction.sharedHeader.root = edit.root;
  }
  co_return true;
}

base::Async<bool> DesktopFormat::countShared(Reader &reader, const desktopfs::ObjectHeader &table) {
  // How many files name each data block, from every file's tree: a block named more than once is
  // shared, by one file for each count past the first.
  Tree tree;
  desktopfs::Pointers blocks;
  std::vector<uint8_t> slots;
  if (!co_await readTree(reader, table, table.blocks(), tree, blocks) ||
      !co_await readData(reader, blocks, slots)) {
    co_return false;
  }
  std::map<uint64_t, uint32_t> named;
  for (size_t at = 0; at + desktopfs::kObjectHeaderSize <= slots.size();
       at += desktopfs::kObjectHeaderSize) {
    desktopfs::ObjectHeader header;
    if (!desktopfs::readObjectHeader(slots.data() + at, header) ||
        (header.type != desktopfs::kTypeFile)) {
      continue;
    }
    Tree nodes;
    desktopfs::Pointers data;
    if (!co_await readTree(reader, header, header.blocks(), nodes, data)) {
      co_return false;
    }
    data.each([&named](uint64_t, const desktopfs::Pointer &pointer) { ++named[pointer.block]; });
  }

  shared_.clear();
  for (const auto &[block, count] : named) {
    if (count > 1) {
      share(block, static_cast<int64_t>(count) - 1);
    }
  }
  sharedChanged_ = true;
  co_return true;
}

base::Async<bool> DesktopFormat::clone(Reader &reader, const Place &from, const Place &into,
                                       uint64_t modified, Entry &cloned) {
  if (halted_ || snapshotOf_ || superblock_.sealed()) {
    co_return false;
  }

  Inode source = 0;
  Inode target = 0;
  auto *a = co_await objectOf(reader, from, source);
  auto *b = co_await objectOf(reader, into, target);
  auto file = [](const Object *object) {
    return object && (object->header.type == desktopfs::kTypeFile) && !object->header.compressed();
  };
  if (!file(a) || !file(b) || (source == target)) {
    co_return false;
  }

  // No commit may be publishing either meanwhile, or the clone's blocks could reach a checkpoint
  // with a count that leaves one out.
  //
  // Every block shared has its birth, which the commit that first published it stamped: both files
  // then name it as born then, as a snapshot and a dead list need. So a source with blocks written
  // since the last commit is committed first; one that a commit never publishes, an orphan, is not
  // cloned, and the library copies it instead.
  auto held = co_await committing_->lock();
  for (auto attempt = 0;; ++attempt) {
    a = co_await objectAt(reader, source);
    b = co_await objectAt(reader, target);
    if (!file(a) || !file(b) || a->orphaned || !co_await load(reader, *a) ||
        !co_await load(reader, *b)) {
      co_return false;
    }
    a = co_await objectAt(reader, source);
    b = co_await objectAt(reader, target);
    if (!file(a) || !file(b) || !a->loaded || !b->loaded) {
      continue;
    }
    auto unborn = false;
    a->blocks.each([&unborn](uint64_t, const desktopfs::Pointer &pointer) {
      unborn = unborn || !pointer.birth;
    });
    if (!unborn) {
      break;
    }
    if ((attempt >= 2) || !co_await commitLocked(reader)) {
      co_return false;
    }
  }

  // Every run of both held, which no commit lets go of while this holds committing_: the source's
  // to copy, the clone's to free.
  if (!co_await ensureAll(reader, *a) || !co_await ensureAll(reader, *b)) {
    co_return false;
  }
  a = co_await objectAt(reader, source);
  b = co_await objectAt(reader, target);
  if (!file(a) || !file(b) || !a->loaded || !b->loaded) {
    co_return false;
  }

  // The nodes are the clone's own, written by the next commit as for a file every block of which
  // changed; the data blocks are the source's, each named once more. What the clone held goes,
  // as truncation lets it go. Holes in both stay holes, and the next commit has nothing to write
  // for them.
  unplace(*b, 0);
  b->blocks.each([&](uint64_t index, const desktopfs::Pointer &pointer) {
    give(pointer);
    markChanged(*b, index);
  });
  b->blocks = a->blocks;
  b->trimmed = 0;
  b->blocks.each([&](uint64_t index, const desktopfs::Pointer &pointer) {
    share(pointer.block, 1);
    markChanged(*b, index);
  });
  crowd(*a);
  crowd(*b);
  b->header.size = a->header.size;
  b->header.flags = a->header.flags;
  b->header.modified = modified * desktopfs::kNanoseconds;
  b->rewritten = true;
  b->grafted = true;
  b->cloned = true;
  changed(*b);
  leaves_.clear();
  ++leafGeneration_;

  // No record of the intent log says a block is named twice.
  breakJournal();
  co_return co_await describe(reader, target, into.name, cloned);
}

base::Async<bool> DesktopFormat::space(Reader &reader, Space &into) {
  (void)reader;

  into.blockSize = desktopfs::kBlockSize;
  into.totalBlocks = superblock_.blockCount;
  into.files = objects_.size();

  // A snapshot mounted as a volume has nothing free that it could use.
  if (snapshotOf_) {
    co_return true;
  }

  // The in-memory map, so blocks this transaction allocated are already counted as used and blocks
  // it freed are not yet free (the previous checkpoint still references them). It lags by at most
  // one commit, toward reporting less free space. Blocks a discard holds are free: an allocation
  // that needs them waits for it in obtain(), and a pass after mount can hold most of the volume
  // for as long as the device takes. Less what is kept for committing and, with a snapshot held,
  // for the dead lists, which nothing else can use.
  auto kept = commitNeeds(nullptr, false) + reserved_;
  auto free = free_ + discarding_;
  into.freeBlocks = (free > kept) ? (free - kept) : 0;
  into.discardedBlocks = discarded_;
  co_return true;
}

base::Async<bool> DesktopFormat::discardFree(Reader &reader) {
  co_return co_await discardPending(reader, false);
}

base::Async<bool> DesktopFormat::settleDiscards(Reader &reader) {
  if (!discards_) {
    co_return true;
  }

  // A pass already under way stops waiting for quiet, or, over the whole volume, stops.
  ++hurry_;
  auto ok = co_await discardPending(reader, true);
  --hurry_;
  if (!ok) {
    co_return false;
  }

  // Recorded by a commit of its own, which writes nothing else unless something changed. Not if
  // something is left: blocks freed meanwhile, or a whole volume, which would take too long now.
  if (!discards_ || undiscardedAll_ || !undiscarded_.empty() || passHolding_ ||
      (checkpoint_.flags & desktopfs::kCheckpointDiscarded)) {
    co_return true;
  }
  dirty_ = true;
  co_return co_await commit(reader);
}

base::Async<bool> DesktopFormat::discardPending(Reader &reader, bool now) {
  auto turn = co_await discardTurn_->lock();

  // Freed blocks wait until there are a megabyte of them, so a volume changing a little at a time
  // does not send a discard for each block a commit replaced.
  constexpr size_t kDiscardAtLeast = 256;
  if (!discards_ || (now && undiscardedAll_) ||
      (!undiscardedAll_ && (undiscarded_.size() < (now ? 1 : kDiscardAtLeast)))) {
    co_return true;
  }

  // Taken before the first await, so blocks freed meanwhile wait for the next pass.
  std::vector<std::pair<uint64_t, uint64_t>> runs;
  auto whole = undiscardedAll_;
  if (whole) {
    runs.emplace_back(0, superblock_.blockCount);
  } else {
    auto blocks = std::move(undiscarded_);
    std::sort(blocks.begin(), blocks.end());
    blocks.erase(std::unique(blocks.begin(), blocks.end()), blocks.end());
    for (auto block : blocks) {
      if (!runs.empty() && (runs.back().second == block)) {
        ++runs.back().second;
      } else {
        runs.emplace_back(block, block + 1);
      }
    }
  }

  undiscarded_ = {};
  undiscardedAll_ = false;

  passHolding_ = true;
  auto ok = co_await discardWithin(reader, runs, whole, now);
  passHolding_ = false;
  if (!ok) {
    // Most likely the volume going away. A device that fails discards is not asked again, since
    // nothing depends on them.
    base::logWarning("Discarding free blocks failed; this volume sends no more discards.");
    discards_ = false;
    undiscarded_ = {};
    co_return false;
  }

  co_return true;
}

base::Async<bool>
DesktopFormat::discardWithin(Reader &reader, const std::vector<std::pair<uint64_t, uint64_t>> &runs,
                             bool whole, bool now) {
  // The most blocks marked at once, which bounds how long a commit waits for a discard: 64 MB.
  constexpr uint64_t kPiece = 16384;

  auto used = [this](uint64_t block) { return (freeMap_[block / 8] & (1u << (block % 8))) != 0; };
  auto mark = [this](uint64_t from, uint64_t to, bool taken) {
    for (auto block = from; block < to; ++block) {
      if (taken) {
        freeMap_[block / 8] |= static_cast<uint8_t>(1u << (block % 8));
      } else {
        freeMap_[block / 8] &= static_cast<uint8_t>(~(1u << (block % 8)));
      }
    }
  };

  size_t run = 0;
  auto at = runs.empty() ? uint64_t{0} : runs.front().first;
  while (run < runs.size()) {
    // Background work, which waits until the device has had nothing else to do for a while: until a
    // discard finishes, a solid-state device may answer no read, on any queue, so one sent while
    // page faults come in holds each of them up.
    if (!now) {
      if (!hurry_ && !co_await reader.quiet()) {
        co_return false;
      }

      // Every volume's flush is waiting (settleDiscards), as before the machine stops or sleeps.
      // The whole volume could take seconds, so it is left to the next pass, or the next mount.
      if (hurry_ && whole) {
        undiscardedAll_ = true;
        co_return true;
      }
    }

    // A discarded block is marked used while the device works on it, so nothing allocates and
    // writes it meanwhile, which the device would not order against the discard. committing_ is
    // held for as long, so no commit writes the map with it marked: a volume stopped then would
    // have lost the block for good.
    auto held = co_await committing_->lock();

    // As many free ranges as one request takes, from where the last stopped, and only what is free
    // now, since blocks may have been taken while this waited.
    std::vector<std::pair<uint64_t, uint64_t>> taken;
    std::vector<Reader::Range> ranges;
    uint64_t total = 0;
    while ((run < runs.size()) && (ranges.size() < Reader::kDiscardRanges) && (total < kPiece)) {
      auto end = std::min(runs[run].second, superblock_.blockCount);
      at = std::max(at, runs[run].first);
      while ((at < end) && used(at)) {
        at = ((at % 8) || (freeMap_[at / 8] != 0xff)) ? (at + 1) : (at + 8);
      }

      if (at >= end) {
        if (++run < runs.size()) {
          at = runs[run].first;
        }
        continue;
      }

      auto stop = at;
      while ((stop < end) && (total + (stop - at) < kPiece) && !used(stop)) {
        ++stop;
      }

      mark(at, stop, true);
      taken.emplace_back(at, stop);
      ranges.push_back({deviceBlock(at), (stop - at) * perBlock_});
      total += stop - at;
      at = stop;
    }

    if (ranges.empty()) {
      break;
    }

    free_ -= total;
    discarding_ += total;

    auto ok = co_await reader.discard(ranges);

    for (const auto &[from, to] : taken) {
      mark(from, to, false);
    }
    free_ += total;
    discarding_ -= total;
    if (!ok) {
      co_return false;
    }

    discarded_ += total;
  }

  co_return true;
}

base::Async<bool> DesktopFormat::commit(Reader &reader) {
  auto held = co_await committing_->lock();
  co_return co_await commitLocked(reader);
}

base::Async<bool> DesktopFormat::sync(Reader &reader, Inode file) {
  if (halted_) {
    co_return false;
  }

  // A commit ends with the device's barrier, so an object the last commit to finish published, and
  // nothing has changed since, is on the device already, as is one never loaded, which has not
  // changed since the checkpoint mount read. So is one the intent log recorded and nothing has
  // changed since. One a commit in progress took is durable when that commit is, which taking
  // committing_ waits for.
  auto durable = [this, file] {
    auto known = objects_.find(file);
    if (known == objects_.end()) {
      return true;
    }

    const auto &object = *known->second;
    return (!object.dirty && !object.publishing) ||
           (object.logged && (object.logged == object.changes));
  };

  if (durable()) {
    co_return true;
  }

  auto held = co_await committing_->lock();
  if (durable()) {
    co_return true;
  }

  // A file nothing names, a draft or one removed while open, is gone once the volume stops,
  // whatever is written, until an exchange gives what it holds to a file that has a name, whose
  // own sync records it.
  auto known = objects_.find(file);
  if ((known != objects_.end()) && known->second->orphaned) {
    co_return true;
  }

  // A record in the log costs a block and one barrier; a commit, the paths to every change on the
  // volume and two. See services/storage.md#the-intent-log.
  if ((known != objects_.end()) && co_await logLocked(reader, *known->second)) {
    co_return true;
  }

  co_return co_await commitLocked(reader);
}

base::Async<uint64_t> DesktopFormat::version(Reader &reader, Inode file) {
  // The generation of the commit that last published a change to the file's bytes, which the
  // header records: a write, a change of length, or the file being made. A change not published
  // yet is not in it, so one commit publishes it first. A time or a mode leaves it as it is.
  auto unpublished = [](const Object &object) { return object.dirty || object.publishing; };
  auto *object = co_await objectAt(reader, file);
  if (!object || (object->header.type != desktopfs::kTypeFile)) {
    co_return 0;
  }
  if (unpublished(*object)) {
    if (!co_await commit(reader)) {
      co_return 0;
    }
    object = co_await objectAt(reader, file);
    if (!object || unpublished(*object)) {
      co_return 0;
    }
  }

  co_return object->header.contents;
}

base::Async<bool> DesktopFormat::logLocked(Reader &reader, Object &object) {
  if (halted_ || !logNext_) {
    co_return false;
  }

  // What a record can say: a named file's length, time, flags, mode and data, a directory's names,
  // and every change to names since the checkpoint, which go first, so a replay meets a file as it
  // was when this was written. A change to names no record says, and a compressed file's stream,
  // go through a commit. See services/storage.md#the-intent-log.
  auto file = object.header.type == desktopfs::kTypeFile;
  auto directory = object.header.type == desktopfs::kTypeDirectory;
  if ((journalBroken_ && (!journal_.empty() || directory)) || (!file && !directory) ||
      (file && (!object.named || object.orphaned || object.header.compressed() || object.cloned ||
                !replayable(object)))) {
    co_return false;
  }

  // Everything is taken before the first await, as a commit takes what it publishes: a change made
  // while the record is written is the next record's or the next commit's.
  desktopfs::LogBlock block;
  block.generation = checkpoint_.generation;
  block.sequence = logSequence_;
  block.records = journal_;
  auto taken = journal_.size();

  // Each directory a change to names changed is as durable as the records, which say all of it
  // while nothing broke the journal: counted as it is now.
  struct Counted {
    Inode number = 0;
    uint64_t identity = 0;
    uint64_t changes = 0;
  };
  std::vector<Counted> covered;
  auto cover = [&](Inode number) {
    auto known = objects_.find(number);
    if ((known != objects_.end()) && (known->second->header.type == desktopfs::kTypeDirectory)) {
      covered.push_back({number, known->second->identity, known->second->changes});
    }
  };
  for (const auto &record : block.records) {
    if (record.kind != desktopfs::kLogExchange) {
      cover(record.directory);
    }
    if (record.kind == desktopfs::kLogRename) {
      cover(record.into);
    }
  }

  if (file) {
    desktopfs::LogRecord record;
    record.object = object.number;
    record.size = object.header.size;
    record.modified = object.header.modified;
    record.flags = object.header.flags;
    record.mode = object.header.mode();
    if (object.loaded) {
      // As a commit would publish them, but only a block written since the checkpoint, which has
      // no birth yet, or a hole put where data was: a block with a birth is the checkpoint's own,
      // still where the checkpoint has it, since a block never moves to another place.
      std::vector<uint64_t> indices(object.changed.begin(), object.changed.end());
      std::sort(indices.begin(), indices.end());
      auto count = object.header.blocks();
      for (auto index : indices) {
        auto pointer = blockOf(object, index);
        if ((index < count) && (!pointer.block || !pointer.birth)) {
          record.entries.push_back({index, pointer});
        }
      }
    }
    block.records.push_back(std::move(record));
  }

  size_t bytes = desktopfs::kLogHeaderSize;
  for (const auto &record : block.records) {
    bytes += record.bytes();
  }
  if ((bytes > desktopfs::kBlockSize) || block.records.empty()) {
    co_return false;
  }

  auto number = object.number;
  auto identity = object.identity;
  auto changes = object.changes;
  auto into = logNext_;

  // The block after this one is taken now, so this one can name it. Not from what commits keep
  // back, as data is not.
  block.next = takeData(nullptr, false);
  if (!block.next) {
    co_return false;
  }

  auto scratch = co_await reader.claim();
  if (!scratch || !desktopfs::writeLogBlock(scratch.data(), block)) {
    untake(block.next);
    co_return false;
  }

  // Under the key of the checkpoint whose log it is, which a mount replaying it has.
  encipher(checkpoint_.key, into, scratch.data());

  // The data the record names was written before it, and one barrier puts both on the device. A
  // volume stopped before the barrier may hold the record and not the data, which replay finds by
  // the data's checks; the fsync waiting here had not returned.
  if (!co_await reader.write(deviceBlock(into), perBlock_, scratch) || !co_await reader.flush()) {
    untake(block.next);
    co_return false;
  }

  logBlocks_.push_back(block.next);
  logNext_ = block.next;
  ++logSequence_;

  // What was recorded leaves the journal; what was made meanwhile stays for the next record.
  journal_.erase(journal_.begin(), journal_.begin() + static_cast<long>(taken));
  auto logged = [this](Inode at, uint64_t was, uint64_t count) {
    auto known = objects_.find(at);
    if ((known != objects_.end()) && (known->second->identity == was)) {
      known->second->logged = count;
    }
  };
  for (const auto &counted : covered) {
    logged(counted.number, counted.identity, counted.changes);
  }
  if (file) {
    logged(number, identity, changes);
    co_return true;
  }

  // A directory is durable if what changed it since the checkpoint is all recorded.
  auto known = objects_.find(number);
  co_return (known != objects_.end()) && (known->second->identity == identity) &&
      (known->second->logged == changes);
}

base::Async<bool> DesktopFormat::replay(Reader &reader) {
  replaying_ = true;
  auto ok = co_await replayLog(reader);
  replaying_ = false;

  // What the log leaves named by nothing, removed or replaced or a draft never given a name, was
  // released before the volume stopped, or would have been once nothing had it, as nothing has now.
  std::vector<Inode> orphans;
  for (const auto &[number, object] : objects_) {
    if (object->orphaned) {
      orphans.push_back(number);
    }
  }
  for (auto number : orphans) {
    auto *object = co_await objectAt(reader, number);
    if (!object) {
      continue;
    }
    Busy busy(*this, *object);
    if (object->orphaned && co_await load(reader, *object) && co_await ensureAll(reader, *object)) {
      object->orphaned = false;
      forgetObject(number, *object);
    }
  }
  co_return ok;
}

base::Async<bool> DesktopFormat::replayLog(Reader &reader) {
  // Read whole before any of it is applied. Applying a record of names writes its directories' new
  // blocks, taken from what the checkpoint's map has free, and that is where every block of the log
  // after the first went, and every block of data its records name, written after the checkpoint.
  // So all of those are taken first, and nothing a record names can become a directory before the
  // record is applied.
  std::vector<desktopfs::LogBlock> log;
  std::unordered_set<uint64_t> named;
  for (;;) {
    auto held = co_await reader.read(deviceBlock(logNext_), perBlock_);
    if (!held) {
      logNext_ = 0;
      co_return false;
    }

    // Under the checkpoint's key, as everything written while that checkpoint was in use is.
    desktopfs::LogBlock block;
    if (!decipher(checkpoint_.key, logNext_, held.data()) ||
        !desktopfs::readLogBlock(held.data(), checkpoint_.generation, logSequence_, block)) {
      break;
    }

    // Each record's data was written before it, with no barrier between, so a block whose
    // check does not match was lost with the volume, and so was the fsync that wrote the record:
    // it was waiting for the barrier after. That record and those after it are dropped. A block
    // the map gives to anything but an earlier record is damage, and ends the log too.
    auto whole = true;
    for (const auto &record : block.records) {
      if (record.kind != desktopfs::kLogData) {
        continue;
      }
      for (const auto &entry : record.entries) {
        auto at = entry.pointer.block;
        if (!at || entry.pointer.birth) {
          continue;
        }

        if ((at >= superblock_.blockCount) || (used(at) && !named.count(at))) {
          whole = false;
          break;
        }

        auto data = co_await reader.read(deviceBlock(at), perBlock_);
        if (!data) {
          logNext_ = 0;
          co_return false;
        }
        if (!decipher(entry.pointer.key, at, data.data()) ||
            (checkOf(data.data()) != entry.pointer.check)) {
          whole = false;
          break;
        }
      }

      if (!whole) {
        break;
      }
    }

    if (!whole) {
      break;
    }

    // Taken now, as applying the record will: a block within the length the record gives, written
    // since the checkpoint. One an earlier record named is taken already.
    for (const auto &record : block.records) {
      if (record.kind != desktopfs::kLogData) {
        continue;
      }
      auto count = (record.size + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize;
      for (const auto &entry : record.entries) {
        auto at = entry.pointer.block;
        if ((entry.index < count) && at && !entry.pointer.birth && !used(at)) {
          mark(at);
          --free_;
          named.insert(at);
        }
      }
    }
    auto next = block.next;
    log.push_back(std::move(block));

    // The next block is the log's too until the next commit, whether or not it was written: the
    // next record goes there. One the map already gives to something ends the log.
    if (!next || (next >= superblock_.blockCount) || used(next)) {
      logNext_ = 0;
      break;
    }

    mark(next);
    --free_;
    logBlocks_.push_back(next);
    logNext_ = next;
    ++logSequence_;
  }

  // Applied in order. A record what came before does not allow ends the log there; the blocks of
  // data only later records named are given back.
  uint64_t records = 0;
  std::unordered_set<uint64_t> applied;
  auto stopped = false;
  for (const auto &block : log) {
    for (const auto &record : block.records) {
      auto ok = (record.kind == desktopfs::kLogData) ? co_await applyRecord(reader, record, named)
                                                     : co_await applyNames(reader, record);
      if (!ok) {
        desktop::base::logError("%s's intent log has a record of kind %u for object %llu that its "
                                "checkpoint and the records before it do not allow; the log ends "
                                "there.",
                                superblock_.label.c_str(), static_cast<unsigned>(record.kind),
                                static_cast<unsigned long long>(record.object));
        stopped = true;
        break;
      }
      if (record.kind == desktopfs::kLogData) {
        for (const auto &entry : record.entries) {
          applied.insert(entry.pointer.block);
        }
      }
      ++records;
    }
    if (stopped) {
      break;
    }
  }

  if (stopped) {
    logNext_ = 0;
    for (auto at : named) {
      if (!applied.count(at)) {
        unmark(at);
        ++free_;
      }
    }
  }

  if (records) {
    desktop::base::logInfo("Applied %llu record(s) from %s's intent log.",
                           static_cast<unsigned long long>(records), superblock_.label.c_str());
  }
  co_return true;
}

base::Async<bool> DesktopFormat::applyRecord(Reader &reader, const desktopfs::LogRecord &record,
                                             std::unordered_set<uint64_t> &named) {
  if (record.kind != desktopfs::kLogData) {
    co_return false;
  }

  auto *object = co_await objectAt(reader, record.object);
  if (!object || (object->header.type != desktopfs::kTypeFile) || object->header.compressed()) {
    co_return false;
  }

  // The runs past the record's end, whose blocks go, and those of each pointer it names.
  Busy busy(*this, *object);
  if (!co_await load(reader, *object) ||
      !co_await ensure(reader, *object, record.size / desktopfs::kBlockSize,
                       std::max(object->blocks.size(), treeOf(*object).count))) {
    co_return false;
  }
  for (const auto &entry : record.entries) {
    if (!co_await ensure(reader, *object, entry.index, entry.index + 1)) {
      co_return false;
    }
  }

  // As truncate() and wrote() leave it: past the new end freed, and each pointer the record names
  // in place of what was there, which is freed unless an earlier record named it too.
  object->header.size = record.size;
  object->header.modified = record.modified;
  object->header.flags = record.flags;
  object->header.setMode(record.mode);
  auto count = object->header.blocks();
  object->blocks.each(count, UINT64_MAX, [&](uint64_t index, const desktopfs::Pointer &pointer) {
    give(pointer);
    markChanged(*object, index);
  });
  if (count < object->blocks.size()) {
    object->trimmed = std::min(object->trimmed, count);
  }
  object->blocks.resize(count);

  for (const auto &entry : record.entries) {
    // A block born no later than the checkpoint is its own, where it already is.
    if ((entry.index >= count) || (entry.pointer.block && entry.pointer.birth)) {
      continue;
    }

    // A block an earlier record named is taken already; any other, free in the checkpoint's map,
    // is taken now.
    auto at = entry.pointer.block;
    if (at && !used(at)) {
      mark(at);
      --free_;
      named.insert(at);
    }

    auto slot = object->blocks[entry.index];
    if (slot.block != at) {
      give(slot);
    }
    object->blocks.set(entry.index, entry.pointer);
    markChanged(*object, entry.index);
  }

  // Durable already, in the log, until the commit that publishes it.
  object->rewritten = true;
  changed(*object);
  object->logged = object->changes;
  co_return true;
}

base::Async<bool> DesktopFormat::applyNames(Reader &reader, const desktopfs::LogRecord &record) {
  auto number = record.object;
  if (number < desktopfs::kFirstObject) {
    co_return false;
  }

  // The file a record of a name names, which the directory still names so.
  auto named = [&](Inode directory, const std::string &name) -> base::Async<bool> {
    desktopfs::Record found;
    co_return co_await findRecord(reader, directory, name, found) && (found.object == number) &&
        (found.type == desktopfs::kTypeFile);
  };

  switch (record.kind) {
  case desktopfs::kLogMake: {
    // The number was free when the file was made: in the checkpoint, or by a record before this
    // one, whose orphan was released before the number was given out again.
    if (auto *held = co_await objectAt(reader, number)) {
      Busy busy(*this, *held);
      if (!held->orphaned || !co_await load(reader, *held) || !co_await ensureAll(reader, *held)) {
        co_return false;
      }
      held = co_await objectAt(reader, number);
      if (!held) {
        co_return false;
      }
      held->orphaned = false;
      forgetObject(number, *held);
    }
    if (number >= nextObject_) {
      for (auto skipped = nextObject_; skipped < number; ++skipped) {
        giveObject(skipped);
      }
      nextObject_ = number + 1;
    } else {
      std::erase(freeObjects_, number);
    }

    auto made = std::make_unique<Object>();
    made->header.type = desktopfs::kTypeFile;
    made->header.setMode(record.mode);
    made->header.modified = record.modified;
    made->header.created = record.modified;
    made->header.parent = record.directory;
    made->loaded = true;
    made->dirty = true;
    made->orphaned = record.name.empty();
    made->named = record.name.empty();
    auto *object = made.get();
    install(number, std::move(made));
    dirty_ = true;
    remember(*object);
    if (record.name.empty()) {
      co_return true;
    }

    desktopfs::Record existing;
    desktopfs::Record added{.object = number, .type = desktopfs::kTypeFile, .name = record.name};
    if (!co_await listingOf(reader, record.directory) ||
        co_await findRecord(reader, record.directory, record.name, existing) ||
        !co_await changeRecords(reader, record.directory, nullptr, &added, false)) {
      if (auto *undone = co_await objectAt(reader, number)) {
        forgetObject(number, *undone);
      }
      co_return false;
    }
    if (auto *now = co_await objectAt(reader, number)) {
      now->named = true;
    }
    co_return true;
  }

  case desktopfs::kLogRemove: {
    desktopfs::Record found;
    auto *object = co_await objectAt(reader, number);
    if (!object || !co_await named(record.directory, record.name) ||
        !co_await findRecord(reader, record.directory, record.name, found) ||
        !co_await load(reader, *object) ||
        !co_await changeRecords(reader, record.directory, &found.name, nullptr, true)) {
      co_return false;
    }
    object = co_await objectAt(reader, number);
    if (!object) {
      co_return false;
    }
    object->orphaned = true;
    changed(*object);
    co_return true;
  }

  case desktopfs::kLogRename: {
    if (!co_await named(record.directory, record.name)) {
      co_return false;
    }
    Entry renamed;
    Inode displaced = 0;
    auto status = co_await rename(reader, record.directory, record.name, record.into, record.to,
                                  (record.flags & desktopfs::kLogReplace) != 0, renamed, displaced);
    co_return (status == SystemCallError::kSuccess) && (renamed.inode == number);
  }

  case desktopfs::kLogExchange: {
    auto *a = co_await objectAt(reader, number);
    auto *b = co_await objectAt(reader, record.other);
    if (!a || !b || (a == b) || (a->header.type != desktopfs::kTypeFile) ||
        (b->header.type != desktopfs::kTypeFile) || !co_await load(reader, *a) ||
        !co_await load(reader, *b)) {
      co_return false;
    }
    a = co_await objectAt(reader, number);
    b = co_await objectAt(reader, record.other);
    if (!a || !b) {
      co_return false;
    }
    swapContents(*a, *b);
    co_return true;
  }

  default:
    co_return false;
  }
}

void DesktopFormat::retire(Transaction &transaction, const desktopfs::Pointer &pointer) const {
  if (!pointer.block || (pointer.block >= superblock_.blockCount)) {
    return;
  }

  // As give(), except that what this commit stops using it can free itself: the checkpoint it
  // writes is the first not to name the block.
  eachBlock(pointer, [&](uint64_t block) {
    if (pointer.birth && (pointer.birth <= newest_)) {
      transaction.dead.push_back({block, pointer.birth});
    } else {
      transaction.stopped.push_back(block);
    }
  });
}

void DesktopFormat::stop(Transaction &transaction, const desktopfs::Pointer &pointer) const {
  eachBlock(pointer, [&](uint64_t block) { transaction.stopped.push_back(block); });
}

base::Async<bool> DesktopFormat::commitLocked(Reader &reader) {
  if (halted_) {
    co_return false;
  }

  if (!dirty_) {
    co_return true;
  }

  // Snapshots counted again at mount, written first, as taking or forgetting one writes the table
  // before the commit that publishes it. Left for a later commit if there is no room for it now.
  if (restated_) {
    Structure table;
    if (co_await writeStructure(reader, encodeSnapshots(*restated_), false, table)) {
      giveStructure(snapshots_);
      snapshots_ = std::move(table);
      restated_.reset();
    }
  }

  // Free numbers at the end of the table are trimmed, so a volume whose files were removed has a
  // shorter table rather than carrying cleared slots forever. Only the end: the table is indexed by
  // number, so a hole in the middle stays.
  while (!freeObjects_.empty() && (freeObjects_.front() == nextObject_ - 1)) {
    freeObjects_.erase(freeObjects_.begin());
    --nextObject_;
  }

  // Nothing may remain here for a number beyond the table: objectAt rejects such numbers, and a
  // later create that grew the table back would find the stale entry.
  active_.erase(active_.lower_bound(nextObject_), active_.end());
  objects_.erase(objects_.lower_bound(nextObject_), objects_.end());

  // Everything this commit publishes is taken here, before its first await. Every other call runs
  // while it writes (see the note on the class), and what one changes then is the next commit's:
  // clearing `dirty` only once this one finished would forget it, and reading objects as the
  // writing reached them would publish a mix, such as a directory naming an object removed after
  // the directory was written.
  Transaction transaction;
  transaction.objectCount = nextObject_;
  transaction.finishing = converting_ && convertFinishing_ && (convertObject_ >= nextObject_);
  auto generation = checkpoint_.generation + 1;
  for (auto at = active_.begin(); at != active_.end();) {
    auto number = at->first;
    auto *object = at->second;

    // Nothing is publishing, since commits take turns, so an object neither changed nor waiting on
    // a write or a name, with nothing set aside, has nothing for this commit or the next.
    if (!object->dirty && object->placed.empty() && object->reserved.empty() && object->named) {
      at = active_.erase(at);
      continue;
    }
    ++at;

    if (!object->dirty) {
      continue;
    }

    // An object being created waits for the commit that publishes its name, and stays changed for
    // it. Until then its slot is published cleared, and its blocks free. So is an orphan, which no
    // name will reach again, until release() clears the object itself.
    if (!object->named || object->orphaned) {
      transaction.unnamed.push_back({number, object->identity});
      continue;
    }

    // The generations the header records: the commit that first published the object, the last
    // that changed its bytes, and the last that changed anything of it.
    if (!object->header.born) {
      object->header.born = generation;
      object->rewritten = true;
    }
    if (object->rewritten) {
      object->header.contents = generation;
    }
    if (object->grafted) {
      object->header.grafted = generation;
    }
    object->header.changed = generation;

    Publication publication;
    publication.number = number;
    publication.identity = object->identity;
    publication.header = object->header;
    publication.rewritten = object->rewritten;
    publication.grafted = object->grafted;
    publication.cloned = object->cloned;
    object->rewritten = false;
    object->grafted = false;
    object->cloned = false;

    // An object changed without its block list loaded (only its time, say) keeps its tree.
    publication.edited = object->loaded;
    if (publication.edited) {
      // Trimmed to the length, so blocks past the end of a file are not kept in a tree nothing
      // would walk.
      auto count = object->header.blocks();
      object->blocks.resize(count);

      // The header records how many blocks the list it publishes holds.
      object->header.occupied = object->blocks.count();
      object->header.counted = true;
      publication.header.occupied = object->header.occupied;
      publication.header.counted = true;

      publication.changed.assign(object->changed.begin(), object->changed.end());
      std::sort(publication.changed.begin(), publication.changed.end());
      object->changed.clear();
      object->lent = publication.changed.size();

      // What this commit publishes for the first time is born in it. Stamped here, in memory, so
      // a block replaced while the commit writes is freed with the birth the checkpoint gives it,
      // and a commit that fails and is retried stamps the same generation again.
      for (auto index : publication.changed) {
        if (index >= count) {
          continue;
        }
        auto pointer = object->blocks[index];
        if (pointer.block && !pointer.birth) {
          pointer.birth = generation;
          object->blocks.set(index, pointer);
        }
      }

      const auto &from = *object;
      publication.edit = plan(object->tree, count, publication.changed,
                              [&from](uint64_t index) { return blockOf(from, index); });
      publication.tree = std::move(object->tree);
      object->tree = {};
    }

    object->dirty = false;
    object->publishing = publication.edited;
    transaction.objects.push_back(std::move(publication));
  }

  // Each object's runs not held are read from the tree it took until it finishes, which ensure()
  // finds through the object; and shortening the file from now on is against the tree it
  // publishes. Pointed at only now, since the list no longer moves.
  for (auto &publication : transaction.objects) {
    auto known = objects_.find(publication.number);
    if (publication.edited && (known != objects_.end()) &&
        (known->second->identity == publication.identity)) {
      auto &object = *known->second;
      object.lentTree = &publication.tree;
      object.lentTrimmed = object.trimmed;
      object.trimmed = kUntrimmed;
    }
  }

  auto released = std::move(pendingFree_);
  pendingFree_.clear();
  for (const auto &freed : released) {
    transaction.freed.push_back(freed.block);
  }
  transaction.dead = std::move(deadPending_);
  transaction.captured = transaction.dead.size();
  deadPending_.clear();
  dirty_ = false;

  // The changes to names it publishes, which the log of the checkpoint it writes starts without,
  // and what a replay of that log reaches but the checkpoint does not, which is nothing yet.
  auto journaled = std::move(journal_);
  journal_.clear();
  auto broken = std::exchange(journalBroken_, false);
  auto recorded = std::move(recorded_);
  recorded_.clear();

  // What files share as the commit starts, which it writes if that changed.
  transaction.sharing = std::exchange(sharedChanged_, false);
  if (transaction.sharing) {
    for (const auto &[block, run] : shared_) {
      transaction.shared.push_back({block, static_cast<uint32_t>(run.length), run.extra});
    }
  }

  // The blocks open orphans hold that a snapshot may hold too, which the map this commit writes
  // leaves marked used and no tree names: on the kept list, so a mount after a stop puts them on
  // the live dead list rather than losing them. See services/storage.md#removed-open-files.
  for (const auto &[number, object] : active_) {
    if (!object->orphaned) {
      continue;
    }

    // And one another file names too, which the shared-block table counts the orphan for.
    auto keep = [&](const desktopfs::Pointer &pointer) {
      auto shared =
          pointer.block && !(pointer.flags & desktopfs::kPointerMirrored) && extraOf(pointer.block);
      if (shared || (pointer.birth && (pointer.birth <= newest_))) {
        eachBlock(pointer,
                  [&](uint64_t block) { transaction.kept.push_back({block, pointer.birth}); });
      }
    };

    object->blocks.each([&](uint64_t, const desktopfs::Pointer &pointer) { keep(pointer); });
    for (const auto &level : object->tree.levels) {
      level.each([&](uint64_t, const desktopfs::Pointer &pointer) { keep(pointer); });
    }
  }
  std::sort(transaction.kept.begin(), transaction.kept.end(),
            [](const auto &one, const auto &other) { return one.block < other.block; });

  // Whether every block free now has been discarded. What this commit frees cannot be until the
  // checkpoint that frees it is written, so a mount from that checkpoint leaves those few blocks
  // undiscarded.
  transaction.discarded = discards_ && !undiscardedAll_ && undiscarded_.empty() && !passHolding_;

  // The checkpoint's intent log starts empty, at a block taken now, before the map is written, so
  // that the map marks it. The current log's blocks are freed with what this commit stops using:
  // what they recorded, this commit publishes, since a record is written with committing_ held.
  transaction.log = take();
  transaction.stopped.insert(transaction.stopped.end(), logBlocks_.begin(), logBlocks_.end());

  desktopfs::Checkpoint next;
  auto published = co_await publish(reader, transaction, next);

  // The object a publication was taken from, if it is still there: a removal while this wrote may
  // have freed its number for another.
  auto current = [this](const Publication &publication) -> Object * {
    auto known = objects_.find(publication.number);
    if (known == objects_.end()) {
      return nullptr;
    }
    return (known->second->identity == publication.identity) ? known->second.get() : nullptr;
  };

  if (!published && transaction.checkpointing) {
    // The device may hold this checkpoint or the one before, and a mount takes whichever it finds,
    // so nothing may be written that either would contradict: no block is given back and nothing
    // writes again until the volume is mounted again.
    halted_ = true;
    desktop::base::logError("%s stopped writing: a commit failed writing its checkpoint, so the "
                            "device holds either it or the one before. Mount it again.",
                            superblock_.label.c_str());
    co_return false;
  }

  if (!published) {
    // What it took, which nothing names, is free again.
    for (auto block : transaction.taken) {
      untake(block);
    }

    // No checkpoint names what was written, so the changes are the next commit's again, and what
    // they freed stays held until it. What this commit stopped using is still named by the
    // checkpoint it would have replaced, and what it wrote is lost. An object removed meanwhile
    // left its tree to this commit, which frees it: the tree that checkpoint names.
    for (auto &publication : transaction.objects) {
      auto *object = current(publication);
      if (object) {
        object->publishing = false;
        if (object->lentTree) {
          object->lentTree = nullptr;
          object->trimmed = std::min(object->trimmed, object->lentTrimmed);
        }
      }

      if (object && (object->header.type != desktopfs::kTypeNone)) {
        object->dirty = true;
        object->rewritten |= publication.rewritten;
        object->grafted |= publication.grafted;
        object->cloned |= publication.cloned;
        if (publication.edited) {
          object->tree = std::move(publication.tree);
          object->changed.insert(publication.changed.begin(), publication.changed.end());
          object->lent = 0;
        }
        continue;
      }

      giveTree(publication.tree);
    }

    // The map blocks it would have rewritten, which the next commit must.
    for (const auto &[index, count] : transaction.mapUsed) {
      mapDirty_[static_cast<size_t>(index)] = true;
    }

    pendingFree_.insert(pendingFree_.begin(), released.begin(), released.end());
    deadPending_.insert(deadPending_.begin(), transaction.dead.begin(),
                        transaction.dead.begin() + static_cast<long>(transaction.captured));
    dirty_ = true;

    // The checkpoint's log still lacks what the journal held, which goes before what came since.
    journal_.insert(journal_.begin(), std::make_move_iterator(journaled.begin()),
                    std::make_move_iterator(journaled.end()));
    journalBroken_ = journalBroken_ || broken;
    recorded_.insert(recorded.begin(), recorded.end());
    sharedChanged_ = sharedChanged_ || transaction.sharing;

    // The checkpoint in use still names its log, which goes on.
    untake(transaction.log);
    co_return false;
  }

  // Committed. Only now can the blocks this transaction stopped using be reallocated, since the
  // checkpoint that still referenced them will never be chosen again. Those freed while it wrote
  // wait for the next commit in pendingFree_. The map just written has them all clear already.
  for (auto block : transaction.freed) {
    untake(block, true);
  }

  for (auto block : transaction.stopped) {
    untake(block, true);
  }

  checkpoint_ = next;
  held_ = next.held;
  reverted_.reset();
  logNext_ = transaction.log;
  logSequence_ = 0;
  logBlocks_.clear();
  if (logNext_) {
    logBlocks_.push_back(logNext_);
  }

  // Nothing is under the generation converted from any longer. What it left in the free blocks is
  // discarded with the rest of them.
  if (transaction.finishing) {
    desktop::base::logInfo("%s is now %s.", superblock_.label.c_str(),
                           !key_          ? "in the clear"
                           : convertFrom_ ? "under its new key"
                                          : "encrypted");
    converting_ = false;
    convertFinishing_ = false;
    convertFrom_ = 0;
    convertObject_ = 0;
    convertIndex_ = 0;
    convertLoaded_.clear();
    if (discards_) {
      undiscarded_.clear();
      undiscardedAll_ = true;
    }
  }

  // The table and map as just written.
  auto adopt = [](Structure &structure, const desktopfs::ObjectHeader &header, const Edit &edit) {
    structure.header = header;
    structure.blocks.resize(edit.count);
    for (const auto &[index, pointer] : edit.data) {
      structure.blocks.set(index, pointer);
    }
    apply(structure.tree, edit);
  };

  adopt(table_, transaction.tableHeader, transaction.tableEdit);
  adopt(objectMap_, transaction.objectsHeader, transaction.objectsEdit);
  objectBits_ = std::move(transaction.objectBits);
  adopt(map_, transaction.mapHeader, transaction.mapEdit);
  if (!transaction.dead.empty()) {
    adopt(dead_, transaction.deadHeader, transaction.deadEdit);
  }
  if (transaction.keptWritten) {
    kept_ = {};
    adopt(kept_, transaction.keptHeader, transaction.keptEdit);
    keptEntries_ = std::move(transaction.kept);
  }
  if (transaction.sharing) {
    sharedList_ = {};
    adopt(sharedList_, transaction.sharedHeader, transaction.sharedEdit);
  }
  for (const auto &[index, count] : transaction.mapUsed) {
    mapUsed_[static_cast<size_t>(index)] = count;
  }
  mapCleared_ = std::move(transaction.mapCleared);

  // Each object's tree is now the one just published, which the next commit edits. An object
  // removed while this wrote left that tree to this commit; the next commit no longer names it.
  for (auto &publication : transaction.objects) {
    auto *object = current(publication);
    if (object) {
      object->publishing = false;
      object->checkpointed = true;
      object->lent = 0;
      object->lentTree = nullptr;
    }

    if (!publication.edited) {
      continue;
    }

    apply(publication.tree, publication.edit);
    if (object && (object->header.type != desktopfs::kTypeNone)) {
      object->header.levels = publication.header.levels;
      object->header.root = publication.header.root;
      object->tree = std::move(publication.tree);
      continue;
    }

    giveTree(publication.tree);
  }

  // The leaf cache described the replaced tree.
  leaves_.clear();
  ++leafGeneration_;

  // What is changed now is only what changed while this wrote.
  marks_ = 0;
  for (const auto &[number, object] : active_) {
    marks_ += object->changed.size() + object->placed.size() + object->reserved.size();
  }

  // What it published of files' block lists need not stay in memory.
  letGo();

  desktop::base::logDebug(
      "Committed generation %llu: %llu changed object(s), %llu block(s) of trees, table, dead "
      "list and map.",
      static_cast<unsigned long long>(checkpoint_.generation),
      static_cast<unsigned long long>(transaction.objects.size() + transaction.unnamed.size()),
      static_cast<unsigned long long>(transaction.written));
  co_return true;
}

base::Async<bool> DesktopFormat::publish(Reader &reader, Transaction &transaction,
                                         desktopfs::Checkpoint &next) {
  // Each changed object's tree, rewritten along the paths to what changed. The nodes it replaces,
  // and those past a shorter tree's end, are this commit's to free.
  for (auto &publication : transaction.objects) {
    if (!publication.edited) {
      continue;
    }

    // The nodes just above a file's data keep one copy, and every other node two: a directory's or
    // a link's lowest nodes name metadata. See services/storage.md#mirrored-metadata.
    auto &edit = publication.edit;
    auto lowest =
        static_cast<size_t>(std::count_if(edit.nodes.begin(), edit.nodes.end(),
                                          [](const Edit::Node &node) { return node.level == 1; }));
    std::vector<uint64_t> nodes;
    std::vector<uint64_t> upper;
    std::vector<uint64_t> unused;
    if (!reserveFor(transaction, lowest, nodes, publication.header.type != desktopfs::kTypeFile) ||
        !reserveFor(transaction, edit.nodes.size() - lowest, upper)) {
      co_return false;
    }
    nodes.insert(nodes.end(), upper.begin(), upper.end());
    if (!co_await writeEdit(reader, edit, nodes, unused, lowest)) {
      co_return false;
    }

    for (auto place : unused) {
      giveBack(transaction, place);
    }
    transaction.written += nodes.size() - unused.size();

    for (const auto &node : edit.nodes) {
      retire(transaction, node.was);
    }

    for (const auto &node : edit.dropped) {
      retire(transaction, node);
    }

    publication.header.levels = edit.levels;
    publication.header.root = edit.root;
  }

  // The object table's blocks holding a slot this commit publishes, which are read back with those
  // slots written over them. A table whose length changed rewrites the block its end falls in,
  // whose slots past the end must read as cleared, and any blocks a longer table adds. Reserved
  // before the map, which marks them.
  constexpr uint64_t kPerBlock = desktopfs::kBlockSize / desktopfs::kObjectHeaderSize;
  auto tableBytes = transaction.objectCount * desktopfs::kObjectHeaderSize;
  auto tableBlocks = (tableBytes + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize;

  std::vector<std::pair<Inode, desktopfs::ObjectHeader>> slots;
  for (const auto &publication : transaction.objects) {
    slots.emplace_back(publication.number, publication.header);
  }

  for (const auto &unnamed : transaction.unnamed) {
    slots.emplace_back(unnamed.number, desktopfs::ObjectHeader{});
  }

  std::sort(slots.begin(), slots.end(),
            [](const auto &one, const auto &other) { return one.first < other.first; });

  std::vector<uint64_t> rewritten;
  for (const auto &[number, header] : slots) {
    rewritten.push_back(number / kPerBlock);
  }

  if (tableBytes != table_.header.size) {
    rewritten.push_back(tableBlocks - 1);
  }

  for (auto index = table_.blocks.size(); index < tableBlocks; ++index) {
    rewritten.push_back(index);
  }

  // Finishing a conversion, what of the table is not yet under the key it converted to.
  if (transaction.finishing) {
    auto old = stale(table_);
    rewritten.insert(rewritten.end(), old.begin(), old.end());
  }

  std::sort(rewritten.begin(), rewritten.end());
  rewritten.erase(std::unique(rewritten.begin(), rewritten.end()), rewritten.end());
  std::erase_if(rewritten, [tableBlocks](uint64_t index) { return index >= tableBlocks; });

  auto &tableEdit = transaction.tableEdit;
  tableEdit = plan(table_.tree, tableBlocks, rewritten, [this](uint64_t index) {
    return (index < table_.blocks.size()) ? table_.blocks[static_cast<size_t>(index)]
                                          : desktopfs::Pointer{};
  });

  std::vector<uint64_t> tableData;
  std::vector<uint64_t> tableNodes;
  if (!reserveFor(transaction, rewritten.size(), tableData) ||
      !reserveFor(transaction, tableEdit.nodes.size(), tableNodes)) {
    co_return false;
  }

  // The table blocks replaced and those past a shorter table's end, retired before the map is
  // written so this commit's map has them clear, or before the dead list is, for those a snapshot
  // may hold. They stay readable until the commit finishes, since nothing is untaken before then,
  // which lets the rewritten ones be read below.
  for (auto index : rewritten) {
    if (index < table_.blocks.size()) {
      retire(transaction, table_.blocks[static_cast<size_t>(index)]);
    }
  }

  for (auto index = tableBlocks; index < table_.blocks.size(); ++index) {
    retire(transaction, table_.blocks[static_cast<size_t>(index)]);
  }

  for (const auto &node : tableEdit.nodes) {
    retire(transaction, node.was);
  }

  for (const auto &node : tableEdit.dropped) {
    retire(transaction, node);
  }

  // The object map's bits for the slots the table is about to hold.
  if (!co_await publishObjects(reader, transaction, slots)) {
    co_return false;
  }

  // Everything this commit retires is known now, so the dead list can take what a snapshot may
  // hold.
  if (!co_await publishDead(reader, transaction)) {
    co_return false;
  }

  if (!co_await publishKept(reader, transaction)) {
    co_return false;
  }

  if (!co_await publishShared(reader, transaction)) {
    co_return false;
  }

  // From here until publishMap has decided what it writes, nothing awaits.
  //
  // Blocks the map leaves clear that stay in use, which the checkpoint does not name, so a volume
  // stopped before the next commit has nothing using them: those placed for a writeback under way,
  // and those written since this commit took what it publishes, which have no birth yet, at the
  // indices changed since.
  std::vector<uint64_t> holding;

  // The old root area of a volume growing, which its first checkpoint at the new end publishes as
  // free, since it holds nothing once the superblocks name the new end; see grow().
  if (growingFrom_) {
    for (uint64_t at = 0; at < desktopfs::kRootAreaBlocks; ++at) {
      holding.push_back(desktopfs::rootBlock(growingFrom_, at, true));
    }
  }

  // And the blocks of objects this commit publishes as cleared, because no name reached them when
  // it started, whether or not one has since, and those of objects being created since. Not an
  // object orphaned since: this commit publishes it with the name it had when it started, and its
  // blocks with it. An orphan's blocks include its tree, which no published tree names either, but
  // not those born no later than the newest snapshot: they were published under the orphan's
  // name, so the snapshot may hold them, and release() puts them on the dead list.
  for (const auto &[number, object] : active_) {
    for (const auto &[index, pointer] : object->placed) {
      eachBlock(pointer, [&](uint64_t block) { holding.push_back(block); });
    }
    for (auto index : object->changed) {
      auto pointer = blockOf(*object, index);
      if (pointer.block && !pointer.birth) {
        eachBlock(pointer, [&](uint64_t block) { holding.push_back(block); });
      }
    }

    auto waiting = !object->named && !object->orphaned;
    for (const auto &unnamed : transaction.unnamed) {
      waiting |= (unnamed.number == number) && (unnamed.identity == object->identity);
    }

    if (waiting) {
      // A block another file names stays marked: the shared-block table counts the orphan, and
      // the kept list gives it back.
      auto hold = [&](const desktopfs::Pointer &pointer) {
        auto shared = pointer.block && !(pointer.flags & desktopfs::kPointerMirrored) &&
                      extraOf(pointer.block);
        if (!shared && (!object->orphaned || !pointer.birth || (pointer.birth > newest_))) {
          eachBlock(pointer, [&](uint64_t block) { holding.push_back(block); });
        }
      };

      object->blocks.each([&](uint64_t, const desktopfs::Pointer &pointer) { hold(pointer); });
      for (const auto &level : object->tree.levels) {
        level.each([&](uint64_t, const desktopfs::Pointer &pointer) { hold(pointer); });
      }
    }
  }

  if (!co_await publishMap(reader, transaction, holding)) {
    co_return false;
  }

  // The table blocks: what the last checkpoint had in each, with this commit's slots written over
  // it. A block past the old end starts as cleared slots, and slots past the new end are cleared,
  // since they are not part of the table and must not be readable if it grows back over them.
  uint8_t block[desktopfs::kBlockSize];
  for (size_t at = 0; at < rewritten.size(); ++at) {
    auto index = rewritten[at];
    memset(block, 0, sizeof(block));
    if ((index < table_.blocks.size()) && table_.blocks[static_cast<size_t>(index)].block &&
        !co_await readBlock(reader, table_.blocks[static_cast<size_t>(index)], block)) {
      co_return false;
    }

    auto first = index * kPerBlock;
    auto slot =
        std::lower_bound(slots.begin(), slots.end(), first,
                         [](const auto &entry, Inode number) { return entry.first < number; });
    for (; (slot != slots.end()) && (slot->first < first + kPerBlock); ++slot) {
      desktopfs::writeObjectHeader(block + static_cast<size_t>(slot->first - first) *
                                               desktopfs::kObjectHeaderSize,
                                   slot->second);
    }

    if (first + kPerBlock > transaction.objectCount) {
      auto kept =
          static_cast<size_t>(transaction.objectCount - first) * desktopfs::kObjectHeaderSize;
      memset(block + kept, 0, sizeof(block) - kept);
    }

    desktopfs::Pointer written;
    if (!co_await writeBlock(reader, tableData[at], block, written)) {
      co_return false;
    }

    tableEdit.data.emplace_back(index, written);
  }

  std::vector<uint64_t> unused;
  if (!co_await writeEdit(reader, tableEdit, tableNodes, unused)) {
    co_return false;
  }

  for (auto place : unused) {
    giveBack(transaction, place);
  }
  transaction.written += rewritten.size() + tableNodes.size() - unused.size();

  transaction.tableHeader = desktopfs::ObjectHeader{};
  transaction.tableHeader.type = desktopfs::kTypeFile;
  transaction.tableHeader.size = tableBytes;
  transaction.tableHeader.levels = tableEdit.levels;
  transaction.tableHeader.root = tableEdit.root;

  // Everything the checkpoint will reference has been issued. This barrier enforces the order: a
  // checkpoint that reached the disk before the tree it names would reference unwritten blocks.
  if (!co_await reader.flush()) {
    co_return false;
  }

  next.generation = checkpoint_.generation + 1;
  next.nextObject = transaction.objectCount;
  next.time = checkpoint_.time;
  next.features = checkpoint_.features | desktopfs::kFeatureNamesLogged |
                  (superblock_.mirror ? desktopfs::kFeatureMirrored : uint64_t{0});
  next.table = transaction.tableHeader;
  next.objects = transaction.objectsHeader;
  next.map = transaction.mapHeader;
  next.snapshots = snapshots_.header;
  next.dead = transaction.deadHeader;
  next.shared = transaction.sharing ? transaction.sharedHeader : sharedList_.header;
  next.features &= ~desktopfs::kFeatureShared;
  if (next.shared.size) {
    next.features |= desktopfs::kFeatureShared;
  }
  next.kept = transaction.keptWritten ? transaction.keptHeader : kept_.header;
  next.log = transaction.log;
  next.flags = (transaction.discarded ? desktopfs::kCheckpointDiscarded : 0) |
               (damaged_ ? desktopfs::kCheckpointDamaged : 0) | desktopfs::kCheckpointCounted;
  next.scrubbed = scrubbedAt_;

  // What the newest snapshot alone holds, and a revert the next mount makes.
  next.held = newest_ ? held_ + transaction.held : 0;
  next.revert = revert_;
  next.features &= ~desktopfs::kFeatureReverting;
  if (revert_) {
    next.features |= desktopfs::kFeatureReverting;
  }

  // What a replica copies, and the stream it is part way through receiving.
  next.features &= ~desktopfs::kFeatureReplica;
  if (replica_) {
    next.features |= desktopfs::kFeatureReplica;
    memcpy(next.replicaOf, replicaOf_, sizeof(next.replicaOf));
  }
  if (replica_ && receiving_) {
    next.flags |= desktopfs::kCheckpointReceiving;
    memcpy(next.receivingFrom, receivingFrom_, sizeof(next.receivingFrom));
    memcpy(next.receivingTo, receivingTo_, sizeof(next.receivingTo));
  }

  // A conversion's progress, and the key that lets a mount read what it has got to, until the
  // commit that finishes it.
  next.key = transaction.finishing ? key_ : checkpointKey();
  next.features &= ~desktopfs::kFeatureConverting;
  if (converting_ && !transaction.finishing) {
    next.features |= desktopfs::kFeatureConverting;
    next.convertFrom = convertFrom_;
    next.convertTo = key_;
    next.convertObject = convertObject_;
    next.convertIndex = convertIndex_;
  }

  // What the map marks used, which the checkpoint records: the blocks of it this commit rewrote as
  // counted while writing them, and the rest as counted when they were last written.
  next.blocksUsed = 0;
  for (auto count : mapUsed_) {
    next.blocksUsed += count;
  }

  for (const auto &[index, count] : transaction.mapUsed) {
    next.blocksUsed = next.blocksUsed - mapUsed_[static_cast<size_t>(index)] + count;
  }

  uint8_t slot[desktopfs::kBlockSize];
  desktopfs::writeCheckpoint(slot, next);

  auto held = co_await reader.claim();
  if (!held) {
    co_return false;
  }

  // To the same slot in both root areas, behind the one barrier: either copy is enough, and a
  // torn write of both leaves the generation before in the other slots.
  // Each copy under its own block's tweak.
  transaction.checkpointing = true;
  auto at = desktopfs::kCheckpointFirst + (next.generation % desktopfs::kCheckpointCount);
  for (auto end : {false, true}) {
    // The volume growing writes its first checkpoint at the new end alone; see grow().
    if (growingFrom_ && !end) {
      continue;
    }
    auto where = desktopfs::rootBlock(superblock_.blockCount, at, end);
    memcpy(held.data(), slot, desktopfs::kBlockSize);
    if (next.key) {
      desktopfs::encryptCheckpoint(held.data(), where, *ciphers_.at(next.key));
    }
    if (!co_await reader.write(deviceBlock(where), perBlock_, held)) {
      co_return false;
    }
  }

  co_return co_await reader.flush();
}

base::Async<bool>
DesktopFormat::publishObjects(Reader &reader, Transaction &transaction,
                              const std::vector<std::pair<Inode, desktopfs::ObjectHeader>> &slots) {
  // The map as the last commit wrote it, with the bits of the slots this one writes, sized to the
  // table, so a number is in use exactly when the table this checkpoint names fills its slot.
  auto &bits = transaction.objectBits;
  bits = reverted_ ? *reverted_ : objectBits_;
  bits.resize(static_cast<size_t>((transaction.objectCount + 7) / 8), 0);
  auto set = [&bits](uint64_t number, bool on) {
    auto &byte = bits[static_cast<size_t>(number / 8)];
    auto mask = static_cast<uint8_t>(1u << (number % 8));
    byte = static_cast<uint8_t>(on ? (byte | mask) : (byte & ~mask));
  };

  for (uint64_t number = 0; number < desktopfs::kFirstObject; ++number) {
    if (number < transaction.objectCount) {
      set(number, true);
    }
  }

  for (const auto &[number, header] : slots) {
    if (number < transaction.objectCount) {
      set(number, header.type != desktopfs::kTypeNone);
    }
  }

  for (auto number = transaction.objectCount; number % 8; ++number) {
    set(number, false);
  }

  // The blocks whose bytes changed, or whose part of the map grew or shrank.
  constexpr size_t kBlock = desktopfs::kBlockSize;
  auto count = (bits.size() + kBlock - 1) / kBlock;
  auto had = objectMap_.blocks.size();
  std::vector<uint64_t> changed;
  for (size_t index = 0; index < count; ++index) {
    auto first = index * kBlock;
    auto end = std::min(first + kBlock, bits.size());
    auto ended = std::min(first + kBlock, std::max(objectBits_.size(), first));
    if ((index >= had) || (end != ended) ||
        memcmp(bits.data() + first, objectBits_.data() + first, end - first)) {
      changed.push_back(index);
    }
  }

  if (transaction.finishing) {
    for (auto index : stale(objectMap_)) {
      if (index < count) {
        changed.push_back(index);
      }
    }
    std::sort(changed.begin(), changed.end());
    changed.erase(std::unique(changed.begin(), changed.end()), changed.end());
  }

  auto &edit = transaction.objectsEdit;
  edit = plan(objectMap_.tree, count, changed, [this](uint64_t index) {
    return (index < objectMap_.blocks.size()) ? objectMap_.blocks[static_cast<size_t>(index)]
                                              : desktopfs::Pointer{};
  });

  std::vector<uint64_t> data;
  std::vector<uint64_t> nodes;
  if (!reserveFor(transaction, changed.size(), data) ||
      !reserveFor(transaction, edit.nodes.size(), nodes)) {
    co_return false;
  }

  // What the map stops using, which no snapshot holds, since the object map is in no object table:
  // the blocks rewritten, those past a shorter map's end, and the nodes above them. Still readable
  // until the commit finishes.
  for (auto index : changed) {
    if (index < had) {
      stop(transaction, objectMap_.blocks[static_cast<size_t>(index)]);
    }
  }

  for (auto index = count; index < had; ++index) {
    stop(transaction, objectMap_.blocks[static_cast<size_t>(index)]);
  }

  for (const auto &node : edit.nodes) {
    stop(transaction, node.was);
  }

  for (const auto &node : edit.dropped) {
    stop(transaction, node);
  }

  uint8_t block[desktopfs::kBlockSize];
  for (size_t at = 0; at < changed.size(); ++at) {
    auto first = static_cast<size_t>(changed[at]) * kBlock;
    memset(block, 0, sizeof(block));
    memcpy(block, bits.data() + first, std::min(kBlock, bits.size() - first));

    desktopfs::Pointer written;
    if (!co_await writeBlock(reader, data[at], block, written)) {
      co_return false;
    }
    edit.data.emplace_back(changed[at], written);
  }

  std::vector<uint64_t> unused;
  if (!co_await writeEdit(reader, edit, nodes, unused)) {
    co_return false;
  }

  for (auto place : unused) {
    giveBack(transaction, place);
  }
  transaction.written += changed.size() + nodes.size() - unused.size();

  transaction.objectsHeader = desktopfs::ObjectHeader{};
  transaction.objectsHeader.type = desktopfs::kTypeFile;
  transaction.objectsHeader.size = bits.size();
  transaction.objectsHeader.levels = edit.levels;
  transaction.objectsHeader.root = edit.root;
  co_return true;
}

bool DesktopFormat::reserveFor(Transaction &transaction, uint64_t count,
                               std::vector<uint64_t> &into, bool mirrored) {
  if (!reserve(count, into, mirrored)) {
    return false;
  }
  transaction.taken.insert(transaction.taken.end(), into.begin(), into.end());
  return true;
}

void DesktopFormat::giveBack(Transaction &transaction, uint64_t place) {
  untake(place);
  auto found = std::find(transaction.taken.begin(), transaction.taken.end(), place);
  if (found != transaction.taken.end()) {
    *found = transaction.taken.back();
    transaction.taken.pop_back();
  }
}

base::Async<bool> DesktopFormat::publishKept(Reader &reader, Transaction &transaction) {
  auto same = (transaction.kept.size() == keptEntries_.size()) &&
              std::equal(transaction.kept.begin(), transaction.kept.end(), keptEntries_.begin(),
                         [](const auto &one, const auto &other) {
                           return (one.block == other.block) && (one.birth == other.birth);
                         });
  if (same) {
    co_return true;
  }

  // The list it replaces, which no snapshot holds, being one of the volume's own structures.
  auto replaced = [&](uint64_t, const desktopfs::Pointer &pointer) { stop(transaction, pointer); };
  kept_.blocks.each(replaced);
  for (const auto &level : kept_.tree.levels) {
    level.each(replaced);
  }

  constexpr uint64_t kPerBlock = desktopfs::kBlockSize / desktopfs::kFreedSize;
  auto count = (transaction.kept.size() + kPerBlock - 1) / kPerBlock;
  std::vector<uint64_t> changed;
  for (uint64_t index = 0; index < count; ++index) {
    changed.push_back(index);
  }

  auto &edit = transaction.keptEdit;
  edit = plan(Tree{}, count, changed, [](uint64_t) { return desktopfs::Pointer{}; });

  std::vector<uint64_t> data;
  std::vector<uint64_t> nodes;
  if (!reserveFor(transaction, count, data) || !reserveFor(transaction, edit.nodes.size(), nodes)) {
    co_return false;
  }

  uint8_t block[desktopfs::kBlockSize];
  for (uint64_t index = 0; index < count; ++index) {
    memset(block, 0, sizeof(block));
    for (uint64_t slot = 0; slot < kPerBlock; ++slot) {
      auto at = index * kPerBlock + slot;
      if (at >= transaction.kept.size()) {
        break;
      }
      desktopfs::writeFreed(block, static_cast<uint32_t>(slot),
                            transaction.kept[static_cast<size_t>(at)]);
    }

    desktopfs::Pointer written;
    if (!co_await writeBlock(reader, data[static_cast<size_t>(index)], block, written)) {
      co_return false;
    }
    edit.data.emplace_back(index, written);
  }

  std::vector<uint64_t> unused;
  if (!co_await writeEdit(reader, edit, nodes, unused)) {
    co_return false;
  }
  for (auto place : unused) {
    giveBack(transaction, place);
  }
  transaction.written += count + nodes.size() - unused.size();

  transaction.keptHeader = desktopfs::ObjectHeader{};
  if (count) {
    transaction.keptHeader.type = desktopfs::kTypeFile;
    transaction.keptHeader.size = transaction.kept.size() * desktopfs::kFreedSize;
    transaction.keptHeader.levels = edit.levels;
    transaction.keptHeader.root = edit.root;
  }
  transaction.keptWritten = true;
  co_return true;
}

base::Async<bool> DesktopFormat::publishDead(Reader &reader, Transaction &transaction) {
  transaction.deadHeader = dead_.header;
  if (transaction.dead.empty()) {
    co_return true;
  }

  // The entries go after the list's last, so the blocks rewritten are the one it ends part way
  // into, whose entries are read back, and those it grows by.
  constexpr uint64_t kPerBlock = desktopfs::kBlockSize / desktopfs::kFreedSize;
  auto had = dead_.header.size / desktopfs::kFreedSize;
  auto total = had + transaction.dead.size();
  auto first = had / kPerBlock;
  auto count = (total + kPerBlock - 1) / kPerBlock;

  std::vector<uint64_t> changed;
  for (auto index = first; index < count; ++index) {
    changed.push_back(index);
  }

  auto &edit = transaction.deadEdit;
  edit = plan(dead_.tree, count, changed, [this](uint64_t index) {
    return (index < dead_.blocks.size()) ? dead_.blocks[static_cast<size_t>(index)]
                                         : desktopfs::Pointer{};
  });

  std::vector<uint64_t> data;
  std::vector<uint64_t> nodes;
  if (!reserveFor(transaction, changed.size(), data) ||
      !reserveFor(transaction, edit.nodes.size(), nodes)) {
    co_return false;
  }

  // What the list stops using, which no snapshot holds, since the dead lists are in no object
  // table: the block it ended part way into and the nodes above what it rewrites. Still readable
  // until the commit finishes.
  auto partial = (first < dead_.blocks.size()) ? dead_.blocks[static_cast<size_t>(first)]
                                               : desktopfs::Pointer{};
  stop(transaction, partial);

  for (const auto &node : edit.nodes) {
    stop(transaction, node.was);
  }

  std::vector<uint8_t> image(changed.size() * desktopfs::kBlockSize, 0);
  if (partial.block && !co_await readBlock(reader, partial, image.data())) {
    co_return false;
  }

  // What of it the newest snapshot alone holds: born after the snapshot before it.
  for (size_t at = 0; at < transaction.dead.size(); ++at) {
    auto slot = had + at - first * kPerBlock;
    desktopfs::writeFreed(image.data(), static_cast<uint32_t>(slot), transaction.dead[at]);
    transaction.held += (transaction.dead[at].birth > previous_) ? 1 : 0;
  }

  for (size_t at = 0; at < changed.size(); ++at) {
    desktopfs::Pointer written;
    if (!co_await writeBlock(reader, data[at], image.data() + at * desktopfs::kBlockSize,
                             written)) {
      co_return false;
    }
    edit.data.emplace_back(changed[at], written);
  }

  std::vector<uint64_t> unused;
  if (!co_await writeEdit(reader, edit, nodes, unused)) {
    co_return false;
  }

  for (auto place : unused) {
    giveBack(transaction, place);
  }
  transaction.written += changed.size() + nodes.size() - unused.size();

  transaction.deadHeader = desktopfs::ObjectHeader{};
  transaction.deadHeader.type = desktopfs::kTypeFile;
  transaction.deadHeader.size = total * desktopfs::kFreedSize;
  transaction.deadHeader.levels = edit.levels;
  transaction.deadHeader.root = edit.root;
  co_return true;
}

base::Async<bool> DesktopFormat::publishMap(Reader &reader, Transaction &transaction,
                                            const std::vector<uint64_t> &held) {
  // Nothing awaits until the map's blocks are decided and their contents copied, so nothing
  // allocates or frees meanwhile. The map blocks to rewrite are those changed since the last commit
  // wrote the map, those in which the last commit's map has bits clear that are set here, and those
  // holding a bit this one clears. A map that grew with the volume has blocks past those it was
  // written with, which grow() marks changed.
  auto mapBlocks =
      static_cast<size_t>((freeMap_.size() + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize);
  auto had = map_.blocks.size();
  std::vector<bool> rewriting(mapBlocks, false);
  for (auto index : mapCleared_) {
    rewriting[static_cast<size_t>(index)] = true;
  }
  if (transaction.finishing) {
    for (auto index : stale(map_)) {
      if (index < mapBlocks) {
        rewriting[static_cast<size_t>(index)] = true;
      }
    }
  }

  auto rewrite = [&rewriting](uint64_t block) {
    if (!block || rewriting[static_cast<size_t>(block / kMapSpan)]) {
      return false;
    }

    rewriting[static_cast<size_t>(block / kMapSpan)] = true;
    return true;
  };

  const std::vector<uint64_t> *const clears[] = {&transaction.freed, &transaction.stopped, &held};
  for (const auto *list : clears) {
    for (auto block : *list) {
      if (block < superblock_.blockCount) {
        rewrite(block);
      }
    }
  }

  // The map describes its own blocks, so the blocks it takes for itself and those of it it replaces
  // change it too. One pass reserves what the map blocks found so far need and marks it, then adds
  // the map blocks that changed; it repeats until a pass adds none. Passes only add, so this ends,
  // at worst with the whole map, which commitBase keeps space for.
  std::vector<uint64_t> changed;
  std::vector<uint64_t> own;
  std::vector<uint64_t> replacing;
  Edit edit;
  for (;;) {
    for (size_t index = 0; index < mapBlocks; ++index) {
      if (mapDirty_[index]) {
        rewriting[index] = true;
      }
    }

    changed.clear();
    for (size_t index = 0; index < mapBlocks; ++index) {
      if (rewriting[index]) {
        changed.push_back(index);
      }
    }

    edit = plan(map_.tree, mapBlocks, changed, [this](uint64_t index) {
      return (index < map_.blocks.size()) ? map_.blocks[static_cast<size_t>(index)]
                                          : desktopfs::Pointer{};
    });

    auto wanted = changed.size() + edit.nodes.size();
    std::vector<uint64_t> more;
    if ((own.size() < wanted) && !reserveFor(transaction, wanted - own.size(), more)) {
      co_return false;
    }
    own.insert(own.end(), more.begin(), more.end());

    // Both blocks of every pair it takes or replaces.
    auto replace = [&](const desktopfs::Pointer &pointer) {
      eachBlock(pointer, [&](uint64_t block) { replacing.push_back(block); });
    };
    replacing.clear();
    for (auto index : changed) {
      if (index < had) {
        replace(map_.blocks[index]);
      }
    }

    for (const auto &node : edit.nodes) {
      replace(node.was);
    }

    auto added = false;
    for (auto place : own) {
      eachBlock(place, [&](uint64_t block) { added |= rewrite(block); });
    }

    for (auto block : replacing) {
      added |= rewrite(block);
    }

    if (!added) {
      break;
    }
  }

  // No snapshot holds the map, so what of it this commit replaces is reusable once it is written.
  std::fill(mapDirty_.begin(), mapDirty_.end(), false);
  for (auto block : replacing) {
    if (block) {
      transaction.stopped.push_back(block);
    }
  }

  // Each block's contents: the map in memory, with the bits this commit clears cleared. Copied now,
  // since allocation resumes once this awaits.
  std::vector<uint8_t> image(changed.size() * desktopfs::kBlockSize, 0);
  for (size_t at = 0; at < changed.size(); ++at) {
    auto first = static_cast<size_t>(changed[at]) * desktopfs::kBlockSize;
    auto length = std::min<size_t>(desktopfs::kBlockSize, freeMap_.size() - first);
    memcpy(image.data() + at * desktopfs::kBlockSize, freeMap_.data() + first, length);
  }

  // Every block cleared is in a map block being rewritten, since the passes above saw each one.
  auto clear = [&](uint64_t block) {
    auto found = std::lower_bound(changed.begin(), changed.end(), block / kMapSpan);
    if ((found == changed.end()) || (*found != block / kMapSpan)) {
      return;
    }

    auto bit = block % kMapSpan;
    auto at = static_cast<size_t>(found - changed.begin()) * desktopfs::kBlockSize + bit / 8;
    image[at] &= static_cast<uint8_t>(~(1u << (bit % 8)));
  };

  for (const auto *list : clears) {
    for (auto block : *list) {
      if (block && (block < superblock_.blockCount)) {
        clear(block);
      }
    }
  }

  for (size_t at = 0; at < changed.size(); ++at) {
    uint32_t count = 0;
    for (size_t byte = 0; byte < desktopfs::kBlockSize; ++byte) {
      count += static_cast<uint32_t>(__builtin_popcount(image[at * desktopfs::kBlockSize + byte]));
    }
    transaction.mapUsed.emplace_back(changed[at], count);
  }

  for (auto block : held) {
    if (block && (block < superblock_.blockCount)) {
      transaction.mapCleared.push_back(block / kMapSpan);
    }
  }
  std::sort(transaction.mapCleared.begin(), transaction.mapCleared.end());
  transaction.mapCleared.erase(
      std::unique(transaction.mapCleared.begin(), transaction.mapCleared.end()),
      transaction.mapCleared.end());

  // Then the writes: the map's blocks into the first of its own, and the paths to them into the
  // rest.
  for (size_t at = 0; at < changed.size(); ++at) {
    desktopfs::Pointer written;
    if (!co_await writeBlock(reader, own[at], image.data() + at * desktopfs::kBlockSize, written)) {
      co_return false;
    }
    edit.data.emplace_back(changed[at], written);
  }

  std::vector<uint64_t> nodes(own.begin() + static_cast<long>(changed.size()), own.end());
  std::vector<uint64_t> unused;
  if (!co_await writeEdit(reader, edit, nodes, unused)) {
    co_return false;
  }

  for (auto place : unused) {
    giveBack(transaction, place);
  }
  transaction.written += changed.size() + nodes.size() - unused.size();

  transaction.mapHeader = desktopfs::ObjectHeader{};
  transaction.mapHeader.type = desktopfs::kTypeFile;
  transaction.mapHeader.size = freeMap_.size();
  transaction.mapHeader.levels = edit.levels;
  transaction.mapHeader.root = edit.root;
  transaction.mapEdit = std::move(edit);
  co_return true;
}

base::Async<bool> DesktopFormat::checkRead(Reader &reader, Inode file, uint64_t offset,
                                           const std::vector<Reader::Segment> &segments,
                                           uint8_t *bytes) {
  // Every block first, under the key extent() said its run is under, since what follows may stop
  // checking part way.
  for (const auto &segment : segments) {
    auto blocks = segment.count / perBlock_;
    for (uint64_t which = 0; which < blocks; ++which) {
      if (!decipher(segment.key, segment.block / perBlock_ + which,
                    bytes + segment.offset + which * desktopfs::kBlockSize)) {
        co_return false;
      }
    }
  }

  std::shared_ptr<const Leaf> leaf;
  for (const auto &segment : segments) {
    auto blocks = segment.count / perBlock_;
    for (uint64_t which = 0; which < blocks; ++which) {
      auto at = segment.offset + which * desktopfs::kBlockSize;
      auto index = (offset + at) / desktopfs::kBlockSize;
      auto block = segment.block / perBlock_ + which;

      // Found again for each block, since finding a leaf awaits, as extent() found the block: from
      // this session's copy of a loaded object, and otherwise from the volume's tree.
      auto *object = co_await objectAt(reader, file);
      if (!object) {
        co_return true;
      }

      desktopfs::Pointer pointer;
      if (object->loaded && !unheld(*object, index >> desktopfs::kFanoutShift)) {
        if (index >= object->blocks.size()) {
          continue;
        }
        pointer = object->blocks[index];
      } else {
        if (!leaf || (index < leaf->first) || (index - leaf->first >= leaf->pointers.size())) {
          auto header = object->header;
          leaf = co_await leafFor(reader, header, file, index);
          if (!leaf) {
            co_return false;
          }
        }
        if (index - leaf->first >= leaf->pointers.size()) {
          continue;
        }
        pointer = leaf->pointers[static_cast<size_t>(index - leaf->first)];
      }

      if (pointer.block != block) {
        continue;
      }

      if (checkOf(bytes + at) != pointer.check) {
        desktop::base::logError(
            "Block %llu of the volume does not match the pointer that named it.",
            static_cast<unsigned long long>(block));
        co_return false;
      }
    }
  }

  co_return true;
}

base::Async<Extent> DesktopFormat::extent(Reader &reader, Inode file, uint64_t offset) {
  Extent answer;

  auto *object = co_await objectAt(reader, file);
  if (!object) {
    co_return answer;
  }

  const auto &header = object->header;
  if (offset >= header.size) {
    co_return answer;
  }

  auto index = offset / desktopfs::kBlockSize;

  // From this session's copy if the object has uncommitted changes, otherwise from the volume. The
  // two agree for unmodified objects, and for the runs of a changed one that are not held.
  //
  // As far as the run extends: consecutive blocks under one key, or consecutive holes. Either is a
  // run the caller can handle in one step, and reporting one block at a time would be the slow read
  // path this format avoids. Holes held run no further than the next run not held.
  auto limit = header.blocks() - index;
  desktopfs::Pointer pointer;
  uint64_t blocks = 0;
  if (object->loaded && !unheld(*object, index >> desktopfs::kFanoutShift)) {
    pointer = object->blocks[index];
    if (!pointer.block) {
      limit = heldUntil(*object, index, index + limit) - index;
    }
    blocks = object->blocks.consecutive(index, limit);
  } else {
    auto leaf = co_await leafFor(reader, header, file, index);
    if (!leaf) {
      co_return answer;
    }

    const auto &pointers = leaf->pointers;
    auto slot = static_cast<size_t>(index - leaf->first);
    if (slot < pointers.size()) {
      pointer = pointers[slot];
      blocks = 1;
      while ((blocks < limit) && (slot + blocks < pointers.size())) {
        const auto &next = pointers[slot + static_cast<size_t>(blocks)];
        if (pointer.block ? ((next.block != pointer.block + blocks) || (next.key != pointer.key))
                          : (next.block != 0)) {
          break;
        }
        ++blocks;
      }
    }
  }

  if (!blocks) {
    co_return answer;
  }
  auto first = pointer.block;
  auto key = pointer.key;

  // Whole blocks, which is what a run consists of and what a check covers. The last block of a
  // file extends past its last byte; that slack is read with the rest and zeroed by the library,
  // and written with the rest, since a block with an untouched tail would no longer match its hash.
  auto length = blocks * desktopfs::kBlockSize;
  auto within = header.size - index * desktopfs::kBlockSize;
  if (length > within) {
    length = ((within + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize) * desktopfs::kBlockSize;
  }

  answer.block = first ? deviceBlock(first) : 0;
  answer.length = length;
  answer.key = first ? key : 0;
  co_return answer;
}

base::Async<bool> DesktopFormat::sending(Reader &, Inode, uint64_t block, uint8_t *bytes,
                                         uint64_t length, uint16_t key) {
  if ((block % perBlock_) || (length % desktopfs::kBlockSize) || (key && !ciphers_.contains(key))) {
    co_return false;
  }

  for (uint64_t done = 0; done < length; done += desktopfs::kBlockSize) {
    encipher(key, block / perBlock_ + done / desktopfs::kBlockSize, bytes + done);
  }
  co_return true;
}

base::Async<bool> DesktopFormat::readKeys(Reader &reader, uint64_t &generation,
                                          std::vector<uint8_t> &payload) {
  // Both copies, block by block, since the end's runs backwards. The newest that checks.
  auto found = false;
  std::vector<uint8_t> area(desktopfs::kKeyAreaBlocks * desktopfs::kBlockSize);
  for (auto end : {false, true}) {
    auto whole = true;
    for (uint32_t which = 0; whole && (which < desktopfs::kKeyAreaBlocks); ++which) {
      auto at = desktopfs::rootBlock(superblock_.blockCount, desktopfs::kKeyAreaFirst + which, end);
      auto held = co_await reader.read(deviceBlock(at), perBlock_);
      if (held) {
        memcpy(area.data() + which * desktopfs::kBlockSize, held.data(), desktopfs::kBlockSize);
      }
      whole = static_cast<bool>(held);
    }

    uint64_t copy = 0;
    std::vector<uint8_t> holds;
    if (whole && desktopfs::readKeyArea(area.data(), copy, holds) &&
        (!found || (copy > generation))) {
      generation = copy;
      payload = std::move(holds);
      found = true;
    }
  }
  co_return found;
}

base::Async<bool> DesktopFormat::readKeyArea(Reader &reader, std::vector<uint8_t> &into) {
  uint64_t generation = 0;
  co_return co_await readKeys(reader, generation, into);
}

base::Async<bool> DesktopFormat::writeKeyArea(Reader &reader, const std::vector<uint8_t> &from) {
  if (superblock_.sealed() || halted_ || (from.size() > desktopfs::kKeyAreaPayload)) {
    co_return false;
  }

  // Past the newest copy either end holds, or the first if neither checks.
  uint64_t generation = 0;
  std::vector<uint8_t> held;
  if (!co_await readKeys(reader, generation, held)) {
    generation = 0;
  }

  std::vector<uint8_t> area(desktopfs::kKeyAreaBlocks * desktopfs::kBlockSize);
  desktopfs::writeKeyArea(area.data(), generation + 1, from);

  // The start's copy and then the end's, each behind a barrier, so one of them is whole whenever
  // the volume stops.
  auto scratch = co_await reader.claim();
  if (!scratch) {
    co_return false;
  }
  for (auto end : {false, true}) {
    for (uint32_t which = 0; which < desktopfs::kKeyAreaBlocks; ++which) {
      auto at = desktopfs::rootBlock(superblock_.blockCount, desktopfs::kKeyAreaFirst + which, end);
      memcpy(scratch.data(), area.data() + which * desktopfs::kBlockSize, desktopfs::kBlockSize);
      if (!co_await reader.write(deviceBlock(at), perBlock_, scratch)) {
        co_return false;
      }
    }
    if (!co_await reader.flush()) {
      co_return false;
    }
  }
  co_return true;
}
} // namespace desktop::filesystem
