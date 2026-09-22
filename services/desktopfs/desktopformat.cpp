/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   desktopfs as a file system format
 *   Desktop Core Program
 **********************************************************/
#include "desktopformat.h"

#include <algorithm>
#include <base/log.h>
#include <base/trace.h>
#include <desktop/lz4.h>
#include <filesystem/name.h>
#include <string.h>
#include <utility>

namespace desktop::filesystem {
namespace {

// An object header's type, said the way Entry says it. Anything this does not recognise has already
// been refused by readObjectHeader, so there is no fourth case to answer for.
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
} // namespace

base::Async<bool> DesktopFormat::readBlock(Reader &reader, const desktopfs::Pointer &pointer,
                                           uint8_t *into) {
  if (!pointer.block || (pointer.block >= superblock_.blockCount)) {
    co_return false;
  }

  auto held = co_await reader.read(deviceBlock(pointer.block), perBlock_);
  if (!held) {
    co_return false;
  }

  if (desktopfs::checksum(held.data(), desktopfs::kBlockSize) != pointer.hash) {
    desktop::base::logError("Block %llu of the volume does not match the pointer that named it.",
                            static_cast<unsigned long long>(pointer.block));
    co_return false;
  }

  memcpy(into, held.data(), desktopfs::kBlockSize);
  co_return true;
}

base::Async<bool> DesktopFormat::probe(Reader &reader) {
  auto blockSize = reader.blockSize();
  if (!blockSize || (desktopfs::kBlockSize % blockSize) || (blockSize > desktopfs::kBlockSize)) {
    co_return false;
  }

  perBlock_ = desktopfs::kBlockSize / blockSize;

  auto held = co_await reader.read(deviceBlock(desktopfs::kSuperblockBlock), perBlock_);
  if (!held) {
    co_return false;
  }

  if (!desktopfs::readSuperblock(held.data(), superblock_)) {
    co_return false;
  }

  if (superblock_.blockCount > reader.blockCount() / perBlock_) {
    desktop::base::logError("The volume says it is %llu blocks and the device is smaller.",
                            static_cast<unsigned long long>(superblock_.blockCount));
    co_return false;
  }

  // The highest generation whose checksum validates, which is the whole of what a mount decides. A
  // torn slot fails its checksum and the generation before it is used; a volume none of whose slots
  // validate is not one this can read, which is a refusal rather than a repair.
  auto found = false;
  for (uint32_t slot = 0; slot < superblock_.checkpointCount; ++slot) {
    auto block = co_await reader.read(deviceBlock(superblock_.checkpointFirst + slot), perBlock_);
    if (!block) {
      co_return false;
    }

    desktopfs::Checkpoint candidate;
    if (!desktopfs::readCheckpoint(block.data(), candidate)) {
      continue;
    }

    if (!found || (candidate.generation > checkpoint_.generation)) {
      checkpoint_ = candidate;
      found = true;
    }
  }

  if (!found) {
    desktop::base::logError("No checkpoint on this volume is readable.");
    co_return false;
  }

  // The root has to be there, or nothing above this can mount it -- and reading it is also the
  // first end-to-end check that the object table's tree walks and that its hashes agree with the
  // ones the writer computed.
  nextObject_ = checkpoint_.nextObject;

  auto *root = co_await objectAt(reader, desktopfs::kObjectRoot);
  if (!root || (root->header.type != desktopfs::kTypeDirectory)) {
    desktop::base::logError("The volume's root is missing or is not a directory.");
    co_return false;
  }

  // The free-space map, whole. A bit per block is two kilobytes for a sixty-four megabyte volume,
  // so holding all of it costs less than reading a page of it would -- and an allocator that had to
  // read the map to answer would be a disk read inside every write fault.
  auto *map = co_await objectAt(reader, desktopfs::kObjectFreeMap);
  if (!map) {
    desktop::base::logError("The volume has no free space map.");
    co_return false;
  }

  std::vector<uint8_t> bytes;
  if (!co_await readBytes(reader, desktopfs::kObjectFreeMap, *map, bytes)) {
    co_return false;
  }

  auto wanted = (superblock_.blockCount + 7) / 8;
  if (bytes.size() < wanted) {
    desktop::base::logError("The free space map is shorter than the volume it describes.");
    co_return false;
  }

  freeMap_.assign(bytes.begin(), bytes.begin() + static_cast<long>(wanted));
  cursor_ = 0;

  // How many roots are being kept, which is what decides whether anything may be given back.
  std::vector<desktopfs::Snapshot> kept;
  if (!co_await readSnapshots(reader, kept)) {
    co_return false;
  }

  snapshots_ = kept.size();

  // Which numbers earlier mounts gave back, so that this one hands those out before it grows the
  // table. A volume that has had files made and removed for years mounts with the holes they left.
  if (!superblock_.sealed() && !co_await readFreeObjects(reader)) {
    desktop::base::logError("The volume's object table could not be read.");
    co_return false;
  }

  // And the seal, which is the last thing before this says it can read the volume: a volume that
  // does not match what it was built as is not one to mount and then wonder about.
  if (superblock_.sealed()) {
    // Seal verification reads and hashes every allocated block before mounting.
    desktop::base::logDebug(
        "Verifying the seal on %s: %llu block(s) of %u bytes.", superblock_.label.c_str(),
        static_cast<unsigned long long>(superblock_.blockCount), desktopfs::kBlockSize);

    if (!co_await verifySeal(reader)) {
      desktop::base::logError("%s does not match the digest it was sealed with.",
                              superblock_.label.c_str());
      co_return false;
    }

    desktop::base::logInfo("%s matches the digest it was sealed with, and may not be written to.",
                           superblock_.label.c_str());
  }

  label_ = superblock_.label;
  identifier_ = superblock_.identifier;
  co_return true;
}

base::Async<bool> DesktopFormat::pointerAt(Reader &reader, const desktopfs::ObjectHeader &header,
                                           uint64_t index, desktopfs::Pointer &into) {
  if (index >= header.blocks()) {
    co_return false;
  }

  // No tree: the root pointer is the one data block.
  if (!header.levels) {
    into = header.root;
    co_return true;
  }

  auto pointer = header.root;
  uint8_t node[desktopfs::kBlockSize];

  for (uint32_t level = header.levels; level; --level) {
    // A hole above the leaves is every block below it being a hole, so there is nothing to descend
    // into and the answer is already known.
    if (!pointer.block) {
      into = {};
      co_return true;
    }

    if (!co_await readBlock(reader, pointer, node)) {
      co_return false;
    }

    pointer = desktopfs::readPointer(node, desktopfs::slotFor(index, level));
  }

  into = pointer;
  co_return true;
}

base::Async<bool> DesktopFormat::leafFor(Reader &reader, const desktopfs::ObjectHeader &header,
                                         Inode object, uint64_t index) {
  // Which run of blocks one leaf covers. With no tree the object is one block and is its own leaf.
  auto first = header.levels ? (index & ~uint64_t{desktopfs::kFanout - 1}) : uint64_t{0};

  if ((leafObject_ == object) && leafCount_ && (index >= leafFirst_) &&
      (index < leafFirst_ + leafCount_)) {
    co_return true;
  }

  // Built aside and installed only after the last read. Fills run concurrently, and one that
  // reached the cache while this was suspended would otherwise find it half made or add its own
  // leaf to it.
  auto generation = leafGeneration_;
  std::vector<desktopfs::Pointer> built;

  if (!header.levels) {
    built.push_back(header.root);
  } else {
    auto pointer = header.root;
    uint8_t node[desktopfs::kBlockSize];

    // Down to the node above the data, which is level one.
    for (uint32_t level = header.levels; level > 1; --level) {
      if (!pointer.block) {
        pointer = {};
        break;
      }

      if (!co_await readBlock(reader, pointer, node)) {
        co_return false;
      }

      pointer = desktopfs::readPointer(node, desktopfs::slotFor(index, level));
    }

    if (!pointer.block) {
      // A hole covering the whole leaf. Said as holes rather than as a failure, so that a sparse
      // file reads as the zeroes it promises.
      built.assign(desktopfs::kFanout, desktopfs::Pointer{});
    } else {
      if (!co_await readBlock(reader, pointer, node)) {
        co_return false;
      }

      built.reserve(desktopfs::kFanout);
      for (uint32_t slot = 0; slot < desktopfs::kFanout; ++slot) {
        built.push_back(desktopfs::readPointer(node, slot));
      }
    }
  }

  // A commit while this was reading replaced the tree it read from. The caller started before that
  // commit and is still answered, but the leaf is not kept for anyone after it.
  leaf_ = std::move(built);
  leafObject_ = (generation == leafGeneration_) ? object : desktopfs::kObjectNone;
  leafFirst_ = first;
  leafCount_ = leaf_.size();
  co_return true;
}

base::Async<DesktopFormat::Object *> DesktopFormat::objectAt(Reader &reader, Inode object) {
  if ((object == desktopfs::kObjectNone) || (object >= nextObject_)) {
    co_return nullptr;
  }

  // A removed object keeps its place in the table with its header cleared. Answered as nothing, so
  // that a removal made in this session reads the same way as one made in an earlier one, where
  // what comes off the volume is a header readObjectHeader refuses.
  auto held = [this](Inode number, Object **into) {
    for (const auto &known : objects_) {
      if (known.first == number) {
        *into = (known.second->header.type == desktopfs::kTypeNone) ? nullptr : known.second.get();
        return true;
      }
    }
    return false;
  };

  Object *found = nullptr;
  if (held(object, &found)) {
    co_return found;
  }

  auto at = object * desktopfs::kObjectHeaderSize;
  if (at + desktopfs::kObjectHeaderSize > checkpoint_.table.size) {
    co_return nullptr;
  }

  desktopfs::Pointer pointer;
  if (!co_await pointerAt(reader, checkpoint_.table, at / desktopfs::kBlockSize, pointer)) {
    co_return nullptr;
  }

  // An object table with a hole in it is a table that has lost an object, which is corruption
  // rather than a sparse file: it is written whole by whoever wrote the checkpoint.
  if (!pointer.block) {
    co_return nullptr;
  }

  uint8_t block[desktopfs::kBlockSize];
  if (!co_await readBlock(reader, pointer, block)) {
    co_return nullptr;
  }

  // Another caller may have read the same object in while this one was suspended. Its entry is the
  // one every later lookup finds, so this answers with it rather than adding a second.
  if (held(object, &found)) {
    co_return found;
  }

  auto made = std::make_unique<Object>();
  if (!desktopfs::readObjectHeader(block + (at % desktopfs::kBlockSize), made->header)) {
    co_return nullptr;
  }

  objects_.emplace_back(object, std::move(made));
  co_return objects_.back().second.get();
}

base::Async<bool> DesktopFormat::load(Reader &reader, Inode number, Object &object) {
  if (object.loaded) {
    co_return true;
  }

  // Built aside for the same reason leafFor builds aside: another load of this object may be
  // suspended in the loop below at the same time. The first to finish installs its list, and a
  // later one leaves it alone, because a change may already have been made to it.
  auto count = object.header.blocks();
  std::vector<desktopfs::Pointer> built;
  built.reserve(static_cast<size_t>(count));

  // A leaf at a time rather than a walk per block, which is the same answer for a great deal less
  // reading: one node covers a megabyte of a file.
  for (uint64_t index = 0; index < count;) {
    if (!co_await leafFor(reader, object.header, number, index)) {
      co_return false;
    }

    auto slot = static_cast<size_t>(index - leafFirst_);
    for (; (slot < leaf_.size()) && (index < count); ++slot, ++index) {
      built.push_back(leaf_[slot]);
    }
  }

  if (!object.loaded) {
    object.blocks = std::move(built);
    object.loaded = true;
  }
  co_return true;
}

base::Async<bool> DesktopFormat::readBytes(Reader &reader, Inode number, Object &object,
                                           std::vector<uint8_t> &into) {
  if (!co_await load(reader, number, object)) {
    co_return false;
  }

  into.assign(object.blocks.size() * desktopfs::kBlockSize, 0);
  for (size_t index = 0; index < object.blocks.size(); ++index) {
    // A hole reads as the zeroes the buffer already holds.
    if (!object.blocks[index].block) {
      continue;
    }

    if (!co_await readBlock(reader, object.blocks[index],
                            into.data() + index * desktopfs::kBlockSize)) {
      co_return false;
    }
  }

  co_return true;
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

uint64_t DesktopFormat::take() {
  auto blocks = superblock_.blockCount;
  for (uint64_t tried = 0; tried < blocks; ++tried) {
    auto block = (cursor_ + tried) % blocks;
    if (freeMap_[block / 8] & (1u << (block % 8))) {
      continue;
    }

    freeMap_[block / 8] |= static_cast<uint8_t>(1u << (block % 8));
    cursor_ = (block + 1) % blocks;

    // A sweep marks what the roots can reach, and this block is not among them: it was handed out
    // in one of the gaps the sweep's own reading leaves. Remembered so that what the sweep settles
    // on does not call it free.
    if (sweeping_) {
      sweptAllocations_.push_back(block);
    }

    return block;
  }

  return 0;
}

Inode DesktopFormat::takeObject() {
  if (!freeObjects_.empty()) {
    // Sorted largest first, so the back is the lowest free number. Taking the lowest keeps the
    // table dense, which is what makes the trim at commit able to reach the end of it.
    auto number = freeObjects_.back();
    freeObjects_.pop_back();
    return number;
  }

  return nextObject_++;
}

void DesktopFormat::install(Inode number, std::unique_ptr<Object> made) {
  auto known = std::find_if(objects_.begin(), objects_.end(),
                            [number](const auto &entry) { return entry.first == number; });
  if (known != objects_.end()) {
    known->second = std::move(made);
    return;
  }

  objects_.emplace_back(number, std::move(made));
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

  auto count = checkpoint_.table.size / desktopfs::kObjectHeaderSize;
  if (count > nextObject_) {
    count = nextObject_;
  }

  // A block at a time, because sixty-four slots share one and reading the table per slot is the
  // cost this exists to stop paying.
  constexpr uint64_t kPerBlock = desktopfs::kBlockSize / desktopfs::kObjectHeaderSize;
  uint8_t block[desktopfs::kBlockSize];

  for (uint64_t index = 0; index * kPerBlock < count; ++index) {
    desktopfs::Pointer pointer;
    if (!co_await pointerAt(reader, checkpoint_.table, index, pointer) || !pointer.block ||
        !co_await readBlock(reader, pointer, block)) {
      // A block of the table that cannot be read is damage, and a volume with damage is still one
      // to mount: what it costs is the numbers in that block, which stay unavailable rather than
      // being handed out over whatever they describe.
      continue;
    }

    auto first = index * kPerBlock;
    auto last = first + kPerBlock;
    if (last > count) {
      last = count;
    }

    for (auto number = (first < desktopfs::kFirstObject) ? desktopfs::kFirstObject : first;
         number < last; ++number) {
      // Free means cleared and nothing else. readObjectHeader also refuses a header whose depth
      // cannot hold its length, and that is damage rather than a spare number: handing it out
      // would write over whatever it describes.
      desktopfs::ObjectHeader header;
      desktopfs::readObjectHeader(
          block + (number * desktopfs::kObjectHeaderSize) % desktopfs::kBlockSize, header);
      if (header.type == desktopfs::kTypeNone) {
        freeObjects_.push_back(number);
      }
    }
  }

  // Largest first, which is the order takeObject and the trim at commit both want.
  std::reverse(freeObjects_.begin(), freeObjects_.end());
  co_return true;
}

void DesktopFormat::give(uint64_t block) {
  if (!block || (block >= superblock_.blockCount)) {
    return;
  }

  // Nothing is given back while a snapshot exists. What this transaction stopped using may be what
  // the snapshot still holds, and one block at a time there is no way to tell -- so the accounting
  // stops being incremental and the sweep becomes the only thing that frees anything. That is the
  // whole cost of a snapshot, and it is paid here.
  if (snapshots_) {
    return;
  }

  // The bit stays set until the commit that stops the previous checkpoint pointing here. What is
  // written down in that commit has it clear, because the checkpoint being written does not
  // reference it; what this allocator may hand out does not, because the one before it still does.
  pendingFree_.push_back(block);
}

bool DesktopFormat::reserve(uint64_t count, std::vector<uint64_t> &into) {
  into.clear();
  into.reserve(static_cast<size_t>(count));

  for (uint64_t index = 0; index < count; ++index) {
    auto block = take();
    if (!block) {
      return false;
    }

    into.push_back(block);
  }

  return true;
}

void DesktopFormat::release(const std::vector<desktopfs::Pointer> &blocks) {
  for (const auto &pointer : blocks) {
    give(pointer.block);
  }
}

base::Async<bool> DesktopFormat::collectNodes(Reader &reader, const desktopfs::ObjectHeader &header,
                                              std::vector<uint64_t> &into) {
  if (!header.levels || !header.root.block) {
    co_return true;
  }

  std::vector<desktopfs::Pointer> level{header.root};
  for (uint32_t depth = header.levels; depth; --depth) {
    std::vector<desktopfs::Pointer> below;
    uint8_t node[desktopfs::kBlockSize];

    for (const auto &pointer : level) {
      if (!pointer.block) {
        continue;
      }

      into.push_back(pointer.block);
      if (depth == 1) {
        continue;
      }

      if (!co_await readBlock(reader, pointer, node)) {
        co_return false;
      }

      for (uint32_t slot = 0; slot < desktopfs::kFanout; ++slot) {
        auto child = desktopfs::readPointer(node, slot);
        if (child.block) {
          below.push_back(child);
        }
      }
    }

    level = std::move(below);
  }

  co_return true;
}

base::Async<bool> DesktopFormat::writeBlock(Reader &reader, uint64_t block, const uint8_t *bytes,
                                            desktopfs::Pointer &into) {
  auto held = co_await reader.claim();
  if (!held) {
    co_return false;
  }

  memcpy(held.data(), bytes, desktopfs::kBlockSize);
  if (!co_await reader.write(deviceBlock(block), perBlock_, held)) {
    co_return false;
  }

  into.block = block;
  into.hash = desktopfs::checksum(bytes, desktopfs::kBlockSize);
  co_return true;
}

base::Async<bool> DesktopFormat::buildTreeInto(Reader &reader,
                                               const std::vector<desktopfs::Pointer> &data,
                                               const std::vector<uint64_t> &nodes, uint32_t &levels,
                                               desktopfs::Pointer &root) {
  levels = 0;
  root = {};

  if (data.empty()) {
    co_return true;
  }

  if (data.size() == 1) {
    root = data.front();
    co_return true;
  }

  auto below = data;
  size_t taken = 0;
  uint8_t node[desktopfs::kBlockSize];

  while (below.size() > 1) {
    std::vector<desktopfs::Pointer> above;
    for (size_t start = 0; start < below.size(); start += desktopfs::kFanout) {
      memset(node, 0, sizeof(node));

      auto end = start + desktopfs::kFanout;
      if (end > below.size()) {
        end = below.size();
      }

      for (size_t slot = start; slot < end; ++slot) {
        auto at = node + (slot - start) * desktopfs::kPointerSize;
        for (unsigned byte = 0; byte < 8; ++byte) {
          at[byte] = static_cast<uint8_t>(below[slot].block >> (8 * byte));
          at[8 + byte] = static_cast<uint8_t>(below[slot].hash >> (8 * byte));
        }
      }

      if (taken >= nodes.size()) {
        co_return false;
      }

      desktopfs::Pointer written;
      if (!co_await writeBlock(reader, nodes[taken++], node, written)) {
        co_return false;
      }

      above.push_back(written);
    }

    below = std::move(above);
    ++levels;
  }

  root = below.front();
  co_return taken == nodes.size();
}

base::Async<bool> DesktopFormat::buildTree(Reader &reader,
                                           const std::vector<desktopfs::Pointer> &data,
                                           uint32_t &levels, desktopfs::Pointer &root) {
  uint32_t depth = 0;
  auto count = nodesFor(data.size(), depth);

  std::vector<uint64_t> nodes;
  if (!reserve(count, nodes)) {
    co_return false;
  }

  co_return co_await buildTreeInto(reader, data, nodes, levels, root);
}

base::Async<bool> DesktopFormat::records(Reader &reader, Inode directory,
                                         std::vector<desktopfs::Record> &into) {
  auto *object = co_await objectAt(reader, directory);
  if (!object || (object->header.type != desktopfs::kTypeDirectory)) {
    co_return false;
  }

  std::vector<uint8_t> bytes;
  if (!co_await readBytes(reader, directory, *object, bytes)) {
    co_return false;
  }

  for (size_t start = 0; start + desktopfs::kBlockSize <= bytes.size();
       start += desktopfs::kBlockSize) {
    const auto *block = bytes.data() + start;
    size_t offset = 0;
    desktopfs::Record record;

    while (desktopfs::readRecord(block, offset, record)) {
      // A record that was removed is a hole in the block and not the end of it. It is dropped here
      // rather than kept, because what this answers is what the directory holds and the packing is
      // rebuilt from scratch whenever it changes.
      if (!record.object) {
        continue;
      }

      // And a record naming an object the table does not hold is one that outlived what it named.
      // Dropped for the same reason: a name nothing can be looked up under must not be a name
      // nothing may be created under either, and the next change to this directory packs it away.
      if (!co_await objectAt(reader, record.object)) {
        desktop::base::logWarning("A directory names object %llu, which this volume does not hold.",
                                  static_cast<unsigned long long>(record.object));
        continue;
      }

      into.push_back(record);
    }
  }

  co_return true;
}

base::Async<bool> DesktopFormat::setRecords(Reader &reader, Inode directory,
                                            const std::vector<desktopfs::Record> &from) {
  auto *object = co_await objectAt(reader, directory);
  if (!object) {
    co_return false;
  }

  if (!co_await load(reader, directory, *object)) {
    co_return false;
  }

  // Packed afresh rather than edited in place. A directory is a few blocks and rewriting one is
  // what copy-on-write would do to it anyway, so keeping a free-record list would be bookkeeping
  // in exchange for nothing.
  std::vector<std::vector<uint8_t>> blocks;
  blocks.emplace_back(desktopfs::kBlockSize, 0);
  size_t at = 0;

  for (const auto &record : from) {
    auto length = (desktopfs::kDirectoryRecordSize + record.name.size() + 7) & ~size_t{7};
    if (length > desktopfs::kBlockSize) {
      co_return false;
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

  // New blocks for all of it, and the old ones given back: nothing is written twice.
  std::vector<desktopfs::Pointer> written;
  written.reserve(blocks.size());

  for (auto &block : blocks) {
    auto where = take();
    if (!where) {
      co_return false;
    }

    desktopfs::Pointer pointer;
    if (!co_await writeBlock(reader, where, block.data(), pointer)) {
      co_return false;
    }

    written.push_back(pointer);
  }

  // Put in place only now that the whole packing is down, so that a failure above leaves the
  // directory describing the blocks it already had rather than half of a new set.
  release(object->blocks);
  object->blocks = std::move(written);

  object->header.size = blocks.size() * desktopfs::kBlockSize;
  object->loaded = true;
  object->dirty = true;
  dirty_ = true;
  co_return true;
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
      .executable = found->header.executable(),
      .compressed = found->header.compressed(),
      .modified = found->header.modified,
      .readOnly = found->header.readOnly(),
  };
  co_return true;
}

base::Async<bool> DesktopFormat::readStream(Reader &reader, Inode number, Object &object,
                                            uint64_t at, uint64_t length, uint8_t *into) {
  if (!co_await load(reader, number, object)) {
    co_return false;
  }

  auto held = object.header.blocks() * desktopfs::kBlockSize;
  if ((at > held) || (length > held - at)) {
    co_return false;
  }

  auto perRead = reader.bufferSize() / desktopfs::kBlockSize;

  while (length) {
    auto index = at / desktopfs::kBlockSize;
    if (index >= object.blocks.size()) {
      co_return false;
    }

    // A hole in a compressed stream is a stream that has lost a piece of itself, which is
    // corruption rather than a sparse file: nothing writes one.
    auto first = object.blocks[static_cast<size_t>(index)].block;
    if (!first) {
      co_return false;
    }

    // As many consecutive blocks as the buffer holds and the stream carries on for, read in one
    // transfer. The writer lays a stream down contiguously, so this is almost always the whole of
    // what is left -- and reading it a block at a time was costing a round trip per four kilobytes.
    uint64_t run = 1;
    auto covered = desktopfs::kBlockSize - (at % desktopfs::kBlockSize);
    while ((run < perRead) && (covered < length) && (index + run < object.blocks.size()) &&
           (object.blocks[static_cast<size_t>(index + run)].block == first + run)) {
      ++run;
      covered += desktopfs::kBlockSize;
    }

    auto held = co_await reader.read(deviceBlock(first), static_cast<uint32_t>(run * perBlock_));
    if (!held) {
      co_return false;
    }

    // Every block of the run against the pointer that named it, which is the same check readBlock
    // makes and the reason a walk cannot descend into what a bad sector holds.
    for (uint64_t which = 0; which < run; ++which) {
      auto *bytes = held.data() + which * desktopfs::kBlockSize;
      if (desktopfs::checksum(bytes, desktopfs::kBlockSize) !=
          object.blocks[static_cast<size_t>(index + which)].hash) {
        desktop::base::logError(
            "Block %llu of the volume does not match the pointer that named it.",
            static_cast<unsigned long long>(first + which));
        co_return false;
      }
    }

    auto within = static_cast<size_t>(at % desktopfs::kBlockSize);
    auto taking = run * desktopfs::kBlockSize - within;
    if (taking > length) {
      taking = length;
    }

    memcpy(into, held.data() + within, static_cast<size_t>(taking));
    into += taking;
    at += taking;
    length -= taking;
  }

  co_return true;
}

base::Async<bool> DesktopFormat::readChunks(Reader &reader, Inode number, Object &object) {
  if (object.chunksLoaded) {
    co_return true;
  }

  uint8_t head[8];
  if (!co_await readStream(reader, number, object, 0, sizeof(head), head)) {
    co_return false;
  }

  uint64_t count = static_cast<uint64_t>(head[0]) | (static_cast<uint64_t>(head[1]) << 8) |
                   (static_cast<uint64_t>(head[2]) << 16) | (static_cast<uint64_t>(head[3]) << 24);

  // What the file's length says it must be. A table claiming otherwise is one this will not walk.
  auto wanted = (object.header.size + desktopfs::kChunkSize - 1) / desktopfs::kChunkSize;
  if (count != wanted) {
    desktop::base::logError("Object %llu has a table of %llu chunks where its size needs %llu.",
                            static_cast<unsigned long long>(number),
                            static_cast<unsigned long long>(count),
                            static_cast<unsigned long long>(wanted));
    co_return false;
  }

  std::vector<uint8_t> table(static_cast<size_t>(count) * 4);
  if (count && !co_await readStream(reader, number, object, 4, table.size(), table.data())) {
    co_return false;
  }

  object.chunks.clear();
  object.chunks.reserve(static_cast<size_t>(count));
  for (uint64_t index = 0; index < count; ++index) {
    auto at = static_cast<size_t>(index) * 4;
    object.chunks.push_back(static_cast<uint32_t>(table[at]) |
                            (static_cast<uint32_t>(table[at + 1]) << 8) |
                            (static_cast<uint32_t>(table[at + 2]) << 16) |
                            (static_cast<uint32_t>(table[at + 3]) << 24));
  }

  // The chunks follow the table, which is padded to eight so that the first one starts aligned.
  object.chunksAt = (4 + table.size() + 7) & ~uint64_t{7};
  object.chunksLoaded = true;
  co_return true;
}

base::Async<bool> DesktopFormat::fetch(Reader &reader, Inode file, uint64_t offset, uint64_t length,
                                       uint8_t *into) {
  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kFs, "fetch");
  auto *object = co_await objectAt(reader, file);
  if (!object || !object->header.compressed()) {
    co_return false;
  }

  if (!co_await readChunks(reader, file, *object)) {
    co_return false;
  }

  auto end = offset + length;
  if (end > object->header.size) {
    end = object->header.size;
  }

  // Past the end of the file, which is not a failure: what is left of the buffer is already the
  // zeroes that map() promises there.
  if (offset >= end) {
    co_return true;
  }

  std::vector<uint8_t> packed;
  std::vector<uint8_t> plain(desktopfs::kChunkSize);

  // Where each chunk sits in the stream, which is the sum of the ones before it.
  auto first = offset / desktopfs::kChunkSize;
  uint64_t at = object->chunksAt;
  for (uint64_t index = 0; index < first; ++index) {
    at += object->chunks[static_cast<size_t>(index)];
  }

  for (auto index = first; index * desktopfs::kChunkSize < end; ++index) {
    if (index >= object->chunks.size()) {
      co_return false;
    }

    auto stored = object->chunks[static_cast<size_t>(index)];
    auto covers = object->header.size - index * desktopfs::kChunkSize;
    if (covers > desktopfs::kChunkSize) {
      covers = desktopfs::kChunkSize;
    }

    packed.assign(stored, 0);
    if (!co_await readStream(reader, file, *object, at, stored, packed.data())) {
      co_return false;
    }

    if (!desktop::lz4Expand(packed.data(), stored, plain.data(), static_cast<size_t>(covers))) {
      desktop::base::logError("A compressed chunk of object %llu would not expand.",
                              static_cast<unsigned long long>(file));
      co_return false;
    }

    // The part of this chunk the caller asked for, which is all of it except at the two ends.
    auto chunkStart = index * desktopfs::kChunkSize;
    auto from = offset > chunkStart ? offset - chunkStart : 0;
    auto to = (end - chunkStart) < covers ? (end - chunkStart) : covers;
    if (to > from) {
      memcpy(into + (chunkStart + from - offset), plain.data() + from,
             static_cast<size_t>(to - from));
    }

    at += stored;
  }

  co_return true;
}

base::Async<bool> DesktopFormat::list(Reader &reader, Inode directory, std::vector<Entry> &into) {
  // Through records() rather than over the blocks again, so that what a listing shows and what a
  // create() finds in its way are the one answer.
  std::vector<desktopfs::Record> held;
  if (!co_await records(reader, directory, held)) {
    co_return false;
  }

  for (const auto &record : held) {
    Entry entry;
    if (!co_await describe(reader, record.object, record.name, entry)) {
      co_return false;
    }

    into.push_back(std::move(entry));
  }

  co_return true;
}

base::Async<bool> DesktopFormat::readLink(Reader &reader, Inode link, std::string &into) {
  auto *object = co_await objectAt(reader, link);
  if (!object || (object->header.type != desktopfs::kTypeSymlink)) {
    co_return false;
  }

  // A link's target is the whole of its contents, so it is read the way anything small is. A target
  // longer than a path can be is refused here rather than handed on: what would follow is a walk of
  // something nothing could have written.
  if (object->header.size > desktopfs::kBlockSize) {
    co_return false;
  }

  std::vector<uint8_t> bytes;
  if (!co_await readBytes(reader, link, *object, bytes)) {
    co_return false;
  }

  into.assign(reinterpret_cast<const char *>(bytes.data()),
              static_cast<size_t>(object->header.size));
  co_return !into.empty();
}

namespace {

// Where in a directory's records a name is, or the end of them.
size_t indexOf(const std::vector<desktopfs::Record> &records, const std::string &name) {
  for (size_t index = 0; index < records.size(); ++index) {
    if (filesystem::sameName(records[index].name, name)) {
      return index;
    }
  }

  return records.size();
}
} // namespace

base::Async<bool> DesktopFormat::allocate(Reader &reader, Inode directory, const std::string &name,
                                          uint64_t offset, uint64_t length, uint64_t modified,
                                          Entry &into) {
  std::vector<desktopfs::Record> held;
  if (!co_await records(reader, directory, held)) {
    co_return false;
  }

  auto at = indexOf(held, name);
  if (at == held.size()) {
    co_return false;
  }

  auto *object = co_await objectAt(reader, held[at].object);
  if (!object || (object->header.type != desktopfs::kTypeFile)) {
    co_return false;
  }

  if (!co_await load(reader, held[at].object, *object)) {
    co_return false;
  }

  // Only what the file covers. A run reaches to the end of the page its last byte is in, and the
  // volume has nowhere to put what is written into that slack -- the length is what setSize was
  // told and not what a page boundary made of it.
  auto end = offset + length;
  if (end > object->header.size) {
    end = object->header.size;
  }

  if (offset >= end) {
    co_return co_await describe(reader, held[at].object, name, into);
  }

  auto first = offset / desktopfs::kBlockSize;
  auto last = (end + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize;

  for (auto index = first; index < last; ++index) {
    if (index >= object->blocks.size()) {
      object->blocks.resize(static_cast<size_t>(index) + 1);
    }

    auto where = take();

    // Nothing free, which may be the truth or may be what a snapshot is costing: while one is held
    // nothing is given back, so a volume can look full of blocks no root can reach. Working out
    // which it is means a sweep, and doing that here rather than answering "full" is the difference
    // between a volume that fills up and one that only says it did.
    if (!where && snapshots_) {
      if (!co_await sweep(reader)) {
        co_return false;
      }

      where = take();
    }

    if (!where) {
      co_return false;
    }

    auto had = object->blocks[static_cast<size_t>(index)];

    // The whole of what copy-on-write means, and the reason it is a copy rather than a fresh block:
    // a page granted here may never come back dirty -- reclaimed, or written and collected by an
    // earlier flush -- and a new block left holding zeroes would be the file losing what was
    // already in it. A block that was a hole is zeroed instead, which is what a hole reads as.
    auto held2 = co_await reader.claim();
    if (!held2) {
      co_return false;
    }

    if (had.block) {
      auto source = co_await reader.read(deviceBlock(had.block), perBlock_);
      if (!source) {
        co_return false;
      }

      memcpy(held2.data(), source.data(), desktopfs::kBlockSize);
    } else {
      memset(held2.data(), 0, desktopfs::kBlockSize);
    }

    if (!co_await reader.write(deviceBlock(where), perBlock_, held2)) {
      co_return false;
    }

    object->blocks[static_cast<size_t>(index)] = {
        where, desktopfs::checksum(held2.data(), desktopfs::kBlockSize)};
    give(had.block);
  }

  object->header.modified = modified;
  object->dirty = true;
  dirty_ = true;
  co_return co_await describe(reader, held[at].object, name, into);
}

base::Async<bool> DesktopFormat::wrote(Reader &reader, Inode file, uint64_t offset,
                                       const uint8_t *bytes, uint64_t length) {
  auto *object = co_await objectAt(reader, file);
  if (!object || !object->loaded) {
    co_return false;
  }

  if ((offset % desktopfs::kBlockSize) || (length % desktopfs::kBlockSize)) {
    co_return false;
  }

  // The hash of what is about to be written, recorded against the block it is going to. The library
  // is what moves the bytes; this is the only place the format sees them, and without it a pointer
  // would carry the hash of whatever the block held before.
  for (uint64_t done = 0; done < length; done += desktopfs::kBlockSize) {
    auto index = (offset + done) / desktopfs::kBlockSize;
    if (index >= object->blocks.size()) {
      co_return false;
    }

    object->blocks[static_cast<size_t>(index)].hash =
        desktopfs::checksum(bytes + done, desktopfs::kBlockSize);
  }

  object->dirty = true;
  dirty_ = true;
  co_return true;
}

base::Async<bool> DesktopFormat::truncate(Reader &reader, Inode directory, const std::string &name,
                                          uint64_t size, uint64_t modified, Entry &into) {
  std::vector<desktopfs::Record> held;
  if (!co_await records(reader, directory, held)) {
    co_return false;
  }

  auto at = indexOf(held, name);
  if (at == held.size()) {
    co_return false;
  }

  auto *object = co_await objectAt(reader, held[at].object);
  if (!object || (object->header.type == desktopfs::kTypeDirectory)) {
    co_return false;
  }

  if (!co_await load(reader, held[at].object, *object)) {
    co_return false;
  }

  auto wanted = (size + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize;

  // Shrinking gives the blocks past the new end back. Growing leaves holes, which read as the
  // zeroes growing a file promises and cost nothing until something writes there.
  if (wanted < object->blocks.size()) {
    for (auto index = wanted; index < object->blocks.size(); ++index) {
      give(object->blocks[static_cast<size_t>(index)].block);
    }
  }

  object->blocks.resize(static_cast<size_t>(wanted));

  // The slack in the last block is emptied, which is the half of this that is not arithmetic.
  //
  // What is past the new length is what the file used to say, and a block that kept it would hand
  // it straight back the next time the file grew: bytes past the length read as zeroes, and the
  // fill path only zeroes past the length it is told about now. So the block is rewritten -- to a
  // new one, like everything else here -- with its tail cleared.
  auto tail = static_cast<size_t>(size % desktopfs::kBlockSize);
  if (tail && !object->blocks.empty()) {
    auto &last = object->blocks.back();
    auto scratch = co_await reader.claim();
    if (!scratch) {
      co_return false;
    }

    if (last.block) {
      auto source = co_await reader.read(deviceBlock(last.block), perBlock_);
      if (!source) {
        co_return false;
      }

      memcpy(scratch.data(), source.data(), desktopfs::kBlockSize);
    } else {
      memset(scratch.data(), 0, desktopfs::kBlockSize);
    }

    memset(scratch.data() + tail, 0, desktopfs::kBlockSize - tail);

    auto where = take();
    if (!where) {
      co_return false;
    }

    if (!co_await reader.write(deviceBlock(where), perBlock_, scratch)) {
      co_return false;
    }

    give(last.block);
    last = {where, desktopfs::checksum(scratch.data(), desktopfs::kBlockSize)};
  }

  object->header.size = size;
  object->header.modified = modified;
  object->dirty = true;
  dirty_ = true;
  co_return co_await describe(reader, held[at].object, name, into);
}

base::Async<bool> DesktopFormat::setModified(Reader &reader, Inode directory,
                                             const std::string &name, uint64_t modified,
                                             Entry &into) {
  std::vector<desktopfs::Record> held;
  if (!co_await records(reader, directory, held)) {
    co_return false;
  }

  auto at = indexOf(held, name);
  if (at == held.size()) {
    co_return false;
  }

  auto *object = co_await objectAt(reader, held[at].object);
  if (!object || object->header.readOnly()) {
    co_return false;
  }

  object->header.modified = modified;
  object->dirty = true;
  dirty_ = true;
  co_return co_await describe(reader, held[at].object, name, into);
}

base::Async<bool> DesktopFormat::create(Reader &reader, Inode directory, const std::string &name,
                                        bool isDirectory, uint64_t modified, Entry &into) {
  if (name.empty() || (name.size() > desktopfs::kMaximumNameLength)) {
    co_return false;
  }

  std::vector<desktopfs::Record> held;
  if (!co_await records(reader, directory, held)) {
    co_return false;
  }

  if (indexOf(held, name) != held.size()) {
    co_return false;
  }

  auto number = takeObject();
  auto made = std::make_unique<Object>();
  made->header.type = isDirectory ? desktopfs::kTypeDirectory : desktopfs::kTypeFile;
  made->header.modified = modified;
  made->header.created = modified;
  made->loaded = true;
  made->dirty = true;

  install(number, std::move(made));
  dirty_ = true;

  // An empty directory is one block of no records rather than nothing, so that reading it is the
  // same code as reading any other.
  if (isDirectory && !co_await setRecords(reader, number, {})) {
    co_return false;
  }

  held.push_back(desktopfs::Record{
      .object = number,
      .length = 0,
      .type = isDirectory ? desktopfs::kTypeDirectory : desktopfs::kTypeFile,
      .flags = 0,
      .name = name,
  });

  if (!co_await setRecords(reader, directory, held)) {
    co_return false;
  }

  co_return co_await describe(reader, number, name, into);
}

base::Async<bool> DesktopFormat::remove(Reader &reader, Inode directory, const std::string &name) {
  std::vector<desktopfs::Record> held;
  if (!co_await records(reader, directory, held)) {
    co_return false;
  }

  auto at = indexOf(held, name);
  if (at == held.size()) {
    co_return false;
  }

  auto number = held[at].object;
  auto *object = co_await objectAt(reader, number);
  if (!object) {
    co_return false;
  }

  // A directory that still holds something is refused rather than emptied, because what is in it is
  // somebody else's to take out.
  if (object->header.type == desktopfs::kTypeDirectory) {
    std::vector<desktopfs::Record> inside;
    if (!co_await records(reader, number, inside)) {
      co_return false;
    }

    if (!inside.empty()) {
      co_return false;
    }
  }

  if (!co_await load(reader, number, *object)) {
    co_return false;
  }

  // Everything it occupied, data and tree alike, given back. The tree is collected before the
  // header is cleared, since the header is what says where it is.
  std::vector<uint64_t> nodes;
  if (!co_await collectNodes(reader, object->header, nodes)) {
    co_return false;
  }

  // The directory goes first, because it is the last thing here that can fail. Clearing the object
  // before the name that reaches it would leave, if this did not go through, a record naming
  // nothing -- a name that could then be neither looked up nor made again.
  held.erase(held.begin() + static_cast<long>(at));
  if (!co_await setRecords(reader, directory, held)) {
    co_return false;
  }

  release(object->blocks);
  for (auto block : nodes) {
    give(block);
  }

  object->blocks.clear();
  object->header = desktopfs::ObjectHeader{};
  object->loaded = true;
  object->dirty = true;
  giveObject(number);
  dirty_ = true;
  co_return true;
}

base::Async<bool> DesktopFormat::rename(Reader &reader, Inode directory, const std::string &name,
                                        const std::string &to, Entry &into) {
  if (to.empty() || (to.size() > desktopfs::kMaximumNameLength)) {
    co_return false;
  }

  std::vector<desktopfs::Record> held;
  if (!co_await records(reader, directory, held)) {
    co_return false;
  }

  auto at = indexOf(held, name);
  if ((at == held.size()) || (indexOf(held, to) != held.size())) {
    co_return false;
  }

  held[at].name = to;
  if (!co_await setRecords(reader, directory, held)) {
    co_return false;
  }

  co_return co_await describe(reader, held[at].object, to, into);
}

base::Async<bool> DesktopFormat::verifySeal(Reader &reader) {
  desktopfs::Digest digest;

  auto perRead = reader.bufferSize() / desktopfs::kBlockSize;
  auto used = [this](uint64_t block) { return (freeMap_[block / 8] & (1u << (block % 8))) != 0; };

  for (uint64_t block = 0; block < superblock_.blockCount;) {
    if (!used(block)) {
      ++block;
      continue;
    }

    // A run of blocks that are all in use, read in one transfer rather than one apiece: a sealed
    // volume is read whole, and reading it a block at a time would be a round trip per four
    // kilobytes of an install.
    uint64_t run = 1;
    while ((run < perRead) && (block + run < superblock_.blockCount) && used(block + run)) {
      ++run;
    }

    auto held = co_await reader.read(deviceBlock(block), static_cast<uint32_t>(run * perBlock_));
    if (!held) {
      desktop::base::logError("Seal read failed on %s at filesystem block %llu.",
                              superblock_.label.c_str(), static_cast<unsigned long long>(block));
      co_return false;
    }

    // The superblock is taken with its own checksum and digest read as zeroes, so that what is
    // covered does not depend on either of the two fields written after it was computed.
    if (!block) {
      uint8_t bare[desktopfs::kBlockSize];
      memcpy(bare, held.data(), sizeof(bare));
      memset(bare + desktopfs::kSuperChecksumOffset, 0, 8);
      memset(bare + desktopfs::kSuperDigestOffset, 0, desktopfs::kDigestSize);
      digest.add(bare, sizeof(bare));

      if (run > 1) {
        digest.add(held.data() + desktopfs::kBlockSize,
                   static_cast<size_t>(run - 1) * desktopfs::kBlockSize);
      }
    } else {
      digest.add(held.data(), static_cast<size_t>(run) * desktopfs::kBlockSize);
    }

    block += run;
  }

  uint8_t found[desktopfs::kDigestSize];
  desktop::base::logDebug("Finishing the seal digest on %s.", superblock_.label.c_str());
  digest.finish(found);
  co_return memcmp(found, superblock_.digest, sizeof(found)) == 0;
}

base::Async<bool> DesktopFormat::readSnapshots(Reader &reader,
                                               std::vector<desktopfs::Snapshot> &into) {
  if (!checkpoint_.snapshotTable) {
    co_return true;
  }

  auto *object = co_await objectAt(reader, checkpoint_.snapshotTable);
  if (!object) {
    co_return false;
  }

  std::vector<uint8_t> bytes;
  if (!co_await readBytes(reader, checkpoint_.snapshotTable, *object, bytes)) {
    co_return false;
  }

  for (size_t at = 0; at + desktopfs::kSnapshotRecordSize <= bytes.size();
       at += desktopfs::kSnapshotRecordSize) {
    desktopfs::Snapshot kept;
    if (desktopfs::readSnapshot(bytes.data() + at, kept)) {
      into.push_back(std::move(kept));
    }
  }

  co_return true;
}

base::Async<bool> DesktopFormat::writeSnapshots(Reader &reader,
                                                const std::vector<desktopfs::Snapshot> &from) {
  // The table is an object like any other, made the first time anything is kept.
  auto number = checkpoint_.snapshotTable;
  if (!number) {
    number = takeObject();
    auto made = std::make_unique<Object>();
    made->header.type = desktopfs::kTypeFile;
    made->loaded = true;
    install(number, std::move(made));
    checkpoint_.snapshotTable = number;
  }

  auto *object = co_await objectAt(reader, number);
  if (!object) {
    co_return false;
  }

  if (!co_await load(reader, number, *object)) {
    co_return false;
  }

  auto size = from.size() * desktopfs::kSnapshotRecordSize;
  auto blocks = (size + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize;
  std::vector<uint8_t> image(blocks * desktopfs::kBlockSize, 0);
  for (size_t index = 0; index < from.size(); ++index) {
    desktopfs::writeSnapshot(image.data() + index * desktopfs::kSnapshotRecordSize, from[index]);
  }

  std::vector<desktopfs::Pointer> written;
  written.reserve(blocks);

  for (size_t index = 0; index < blocks; ++index) {
    auto where = take();
    if (!where) {
      co_return false;
    }

    desktopfs::Pointer pointer;
    if (!co_await writeBlock(reader, where, image.data() + index * desktopfs::kBlockSize,
                             pointer)) {
      co_return false;
    }

    written.push_back(pointer);
  }

  // Put in place only now that the whole table is down, so that a failure above leaves the
  // snapshots as they were. The old blocks are given back by hand rather than through give(),
  // because give() refuses while a snapshot exists and these are the table's own -- which no
  // snapshot references, the table not being part of any root's tree.
  for (const auto &pointer : object->blocks) {
    if (pointer.block) {
      pendingFree_.push_back(pointer.block);
    }
  }

  object->blocks = std::move(written);
  object->header.size = size;
  object->loaded = true;
  object->dirty = true;
  dirty_ = true;
  co_return true;
}

base::Async<bool> DesktopFormat::snapshot(Reader &reader, const std::string &name, uint64_t when) {
  if (name.empty() || (name.size() > desktopfs::kMaximumSnapshotName)) {
    co_return false;
  }

  // Everything so far goes down first, so that what is kept is a root that is on the volume rather
  // than one this still holds in memory.
  if (!co_await commit(reader)) {
    co_return false;
  }

  std::vector<desktopfs::Snapshot> kept;
  if (!co_await readSnapshots(reader, kept)) {
    co_return false;
  }

  for (const auto &one : kept) {
    if (one.name == name) {
      co_return false;
    }
  }

  kept.push_back(desktopfs::Snapshot{
      .generation = checkpoint_.generation,
      .time = when,
      .table = checkpoint_.table,
      .name = name,
  });

  if (!co_await writeSnapshots(reader, kept)) {
    co_return false;
  }

  // Counted before the commit that follows, so that the commit's own allocation already knows
  // nothing may be given back.
  snapshots_ = kept.size();
  co_return co_await commit(reader);
}

base::Async<bool> DesktopFormat::listSnapshots(Reader &reader, std::vector<std::string> &into) {
  std::vector<desktopfs::Snapshot> kept;
  if (!co_await readSnapshots(reader, kept)) {
    co_return false;
  }

  for (auto &one : kept) {
    into.push_back(std::move(one.name));
  }

  co_return true;
}

base::Async<bool> DesktopFormat::markFrom(Reader &reader, const desktopfs::ObjectHeader &table,
                                          std::vector<uint8_t> &marks) {
  auto mark = [&marks](uint64_t block) {
    if (block && (block / 8 < marks.size())) {
      marks[block / 8] |= static_cast<uint8_t>(1u << (block % 8));
    }
  };

  // The table itself, and then everything it names.
  std::vector<uint64_t> nodes;
  if (!co_await collectNodes(reader, table, nodes)) {
    co_return false;
  }

  for (auto block : nodes) {
    mark(block);
  }

  auto count = table.size / desktopfs::kObjectHeaderSize;
  for (uint64_t index = 0; index < table.blocks(); ++index) {
    desktopfs::Pointer pointer;
    if (!co_await pointerAt(reader, table, index, pointer) || !pointer.block) {
      continue;
    }

    mark(pointer.block);
  }

  for (uint64_t number = 0; number < count; ++number) {
    auto at = number * desktopfs::kObjectHeaderSize;
    desktopfs::Pointer pointer;
    if (!co_await pointerAt(reader, table, at / desktopfs::kBlockSize, pointer) || !pointer.block) {
      continue;
    }

    uint8_t block[desktopfs::kBlockSize];
    if (!co_await readBlock(reader, pointer, block)) {
      co_return false;
    }

    desktopfs::ObjectHeader header;
    if (!desktopfs::readObjectHeader(block + (at % desktopfs::kBlockSize), header)) {
      continue;
    }

    std::vector<uint64_t> within;
    if (!co_await collectNodes(reader, header, within)) {
      co_return false;
    }

    for (auto used : within) {
      mark(used);
    }

    for (uint64_t index = 0; index < header.blocks(); ++index) {
      desktopfs::Pointer data;
      if (co_await pointerAt(reader, header, index, data)) {
        mark(data.block);
      }
    }
  }

  co_return true;
}

base::Async<bool> DesktopFormat::sweep(Reader &reader) {
  std::vector<uint8_t> marks(freeMap_.size(), 0);

  // The superblock and the checkpoint slots, which belong to no root and are never free.
  for (uint64_t block = 0; block < desktopfs::kCheckpointFirst + superblock_.checkpointCount;
       ++block) {
    marks[block / 8] |= static_cast<uint8_t>(1u << (block % 8));
  }

  sweeping_ = true;
  sweptAllocations_.clear();

  auto ok = co_await markFrom(reader, checkpoint_.table, marks);

  std::vector<desktopfs::Snapshot> kept;
  if (ok) {
    ok = co_await readSnapshots(reader, kept);
  }

  for (const auto &one : kept) {
    if (!ok) {
      break;
    }

    ok = co_await markFrom(reader, one.table, marks);
  }

  // And the snapshot table itself, which no root's tree reaches but the checkpoint names.
  if (ok && checkpoint_.snapshotTable) {
    auto *object = co_await objectAt(reader, checkpoint_.snapshotTable);
    if (object) {
      std::vector<uint64_t> nodes;
      ok = co_await collectNodes(reader, object->header, nodes);
      for (auto block : nodes) {
        marks[block / 8] |= static_cast<uint8_t>(1u << (block % 8));
      }

      if (ok && object->loaded) {
        for (const auto &pointer : object->blocks) {
          if (pointer.block) {
            marks[pointer.block / 8] |= static_cast<uint8_t>(1u << (pointer.block % 8));
          }
        }
      }
    }
  }

  sweeping_ = false;

  if (!ok) {
    sweptAllocations_.clear();
    co_return false;
  }

  // What the roots reach, plus what was taken while this was reading, plus what this transaction
  // has stopped using and may not hand out again until it commits.
  for (auto block : sweptAllocations_) {
    marks[block / 8] |= static_cast<uint8_t>(1u << (block % 8));
  }

  for (auto block : pendingFree_) {
    marks[block / 8] |= static_cast<uint8_t>(1u << (block % 8));
  }

  sweptAllocations_.clear();
  freeMap_ = std::move(marks);
  cursor_ = 0;
  dirty_ = true;
  co_return true;
}

base::Async<bool> DesktopFormat::forgetSnapshot(Reader &reader, const std::string &name) {
  std::vector<desktopfs::Snapshot> kept;
  if (!co_await readSnapshots(reader, kept)) {
    co_return false;
  }

  auto before = kept.size();
  for (size_t index = 0; index < kept.size(); ++index) {
    if (kept[index].name == name) {
      kept.erase(kept.begin() + static_cast<long>(index));
      break;
    }
  }

  if (kept.size() == before) {
    co_return false;
  }

  if (!co_await writeSnapshots(reader, kept)) {
    co_return false;
  }

  // Counted before the sweep, because the sweep reads the table back and what it finds has to agree
  // with what may be given back afterwards.
  snapshots_ = kept.size();

  // The table has to be on the volume before the sweep walks it, and the sweep's answer has to be
  // on the volume before anything allocates against it.
  co_return (co_await commit(reader)) && (co_await sweep(reader)) && (co_await commit(reader));
}

base::Async<bool> DesktopFormat::space(Reader &reader, Space &into) {
  (void)reader;

  // A popcount of the map this format already holds whole, so this reads nothing and costs a walk
  // of two kilobytes for a sixty-four megabyte volume.
  uint64_t used = 0;
  for (auto byte : freeMap_) {
    used += static_cast<uint64_t>(__builtin_popcount(byte));
  }

  into.blockSize = desktopfs::kBlockSize;
  into.totalBlocks = superblock_.blockCount;
  into.files = objects_.size();

  // The committed map, so blocks this transaction has claimed are already gone from it and blocks
  // it has freed are not yet back -- the previous checkpoint still points at those. It lags by at
  // most one commit, in the direction of reporting less room than there is.
  into.freeBlocks = (into.totalBlocks > used) ? (into.totalBlocks - used) : 0;
  co_return true;
}

base::Async<bool> DesktopFormat::commit(Reader &reader) {
  if (!dirty_) {
    co_return true;
  }

  // Every object that changed gets a new tree, and the tree it replaces is given back. The old one
  // is collected before the new one is built, because the header is what says where the old one is
  // and building the new one overwrites it.
  for (auto &known : objects_) {
    auto &object = *known.second;
    if (!object.dirty) {
      continue;
    }

    std::vector<uint64_t> nodes;
    if (!co_await collectNodes(reader, object.header, nodes)) {
      co_return false;
    }

    // Trimmed to what the length covers, so that blocks past the end of a file are not carried in a
    // tree that nothing would ever walk into.
    object.blocks.resize(static_cast<size_t>(object.header.blocks()));

    uint32_t levels = 0;
    desktopfs::Pointer root;
    if (!co_await buildTree(reader, object.blocks, levels, root)) {
      co_return false;
    }

    object.header.levels = levels;
    object.header.root = root;

    for (auto block : nodes) {
      give(block);
    }
  }

  // Free numbers at the end of the table come off it, so that a volume whose files have been
  // removed writes a shorter table from here on rather than carrying their cleared slots for ever.
  // Only the end: the table is indexed by number, so a hole in the middle has to stay a hole.
  while (!freeObjects_.empty() && (freeObjects_.front() == nextObject_ - 1)) {
    freeObjects_.erase(freeObjects_.begin());
    --nextObject_;
  }

  // Nothing may be left here describing a number the table no longer reaches: objectAt refuses one
  // past the end, and a later create that grew the table back would find this stale entry first.
  std::erase_if(objects_, [this](const auto &entry) { return entry.first >= nextObject_; });

  // The two objects whose contents describe the allocation they are part of. Their sizes do not
  // depend on it -- the table is one header per object and the map is one bit per block -- so their
  // blocks are taken here, before either is serialised, and nothing has to be repeated. See
  // services/storage.md.
  auto tableBytes = nextObject_ * desktopfs::kObjectHeaderSize;
  auto tableBlocks = (tableBytes + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize;
  auto mapBytes = (superblock_.blockCount + 7) / 8;
  auto mapBlocks = (mapBytes + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize;

  uint32_t tableDepth = 0;
  uint32_t mapDepth = 0;
  auto tableNodes = nodesFor(tableBlocks, tableDepth);
  auto mapNodes = nodesFor(mapBlocks, mapDepth);

  std::vector<uint64_t> tableData;
  std::vector<uint64_t> tableTree;
  std::vector<uint64_t> mapData;
  std::vector<uint64_t> mapTree;

  std::vector<uint64_t> oldTable;
  if (!co_await collectNodes(reader, checkpoint_.table, oldTable)) {
    co_return false;
  }

  for (uint64_t index = 0; index < checkpoint_.table.blocks(); ++index) {
    desktopfs::Pointer pointer;
    if (co_await pointerAt(reader, checkpoint_.table, index, pointer)) {
      oldTable.push_back(pointer.block);
    }
  }

  // Given back before the map is written rather than after, so that the map this commit writes has
  // them clear. They stay readable until the commit finishes -- the bit is what says a block may be
  // handed out, and give() does not clear it -- which is what lets the new table be built out of
  // the old one below.
  for (auto block : oldTable) {
    give(block);
  }

  if (!reserve(tableBlocks, tableData) || !reserve(tableNodes, tableTree) ||
      !reserve(mapBlocks, mapData) || !reserve(mapNodes, mapTree)) {
    co_return false;
  }

  // The free map object's own old blocks, given back now that its replacement is placed.
  auto *map = co_await objectAt(reader, desktopfs::kObjectFreeMap);
  if (map) {
    std::vector<uint64_t> was;
    if (!co_await collectNodes(reader, map->header, was)) {
      co_return false;
    }

    if (!co_await load(reader, desktopfs::kObjectFreeMap, *map)) {
      co_return false;
    }

    release(map->blocks);
    for (auto block : was) {
      give(block);
    }
  }

  // Allocation is finished, so the map can be written down: everything this transaction took is
  // marked, and everything it gave back is clear -- which is safe to say here and not before,
  // because the checkpoint about to be written is the first one that does not point at them.
  std::vector<uint8_t> mapImage(static_cast<size_t>(mapBlocks) * desktopfs::kBlockSize, 0);
  memcpy(mapImage.data(), freeMap_.data(), static_cast<size_t>(mapBytes));
  for (auto block : pendingFree_) {
    mapImage[block / 8] &= static_cast<uint8_t>(~(1u << (block % 8)));
  }

  std::vector<desktopfs::Pointer> mapPointers;
  for (uint64_t index = 0; index < mapBlocks; ++index) {
    desktopfs::Pointer written;
    if (!co_await writeBlock(reader, mapData[static_cast<size_t>(index)],
                             mapImage.data() + index * desktopfs::kBlockSize, written)) {
      co_return false;
    }

    mapPointers.push_back(written);
  }

  desktopfs::ObjectHeader mapHeader;
  mapHeader.type = desktopfs::kTypeFile;
  mapHeader.size = mapBytes;
  if (!co_await buildTreeInto(reader, mapPointers, mapTree, mapHeader.levels, mapHeader.root)) {
    co_return false;
  }

  if (map) {
    map->header = mapHeader;
    map->blocks = mapPointers;
    map->dirty = false;
  }

  // And the table, which is every object's header including the one just written. What the previous
  // checkpoint had is carried across a block at a time rather than a slot at a time: sixty-four
  // slots share a block, and a commit that read one block per number read the whole table for every
  // change, which cost more the more objects the volume had ever held.
  std::vector<uint8_t> tableImage(static_cast<size_t>(tableBlocks) * desktopfs::kBlockSize, 0);
  auto carried = (checkpoint_.table.size + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize;
  if (carried > tableBlocks) {
    carried = tableBlocks;
  }

  for (uint64_t index = 0; index < carried; ++index) {
    desktopfs::Pointer pointer;
    if (!co_await pointerAt(reader, checkpoint_.table, index, pointer) || !pointer.block) {
      // A hole in the table is a table that has lost an object. The slots it covered are written
      // below from what this holds, and any it does not hold read as cleared.
      continue;
    }

    if (!co_await readBlock(reader, pointer, tableImage.data() + index * desktopfs::kBlockSize)) {
      co_return false;
    }
  }

  // Then the ones this session knows better than the volume does. A removed object is here with a
  // cleared header, which is what writes its slot back to zeroes.
  for (const auto &entry : objects_) {
    desktopfs::writeObjectHeader(tableImage.data() + entry.first * desktopfs::kObjectHeaderSize,
                                 entry.second->header);
  }

  desktopfs::writeObjectHeader(
      tableImage.data() + desktopfs::kObjectFreeMap * desktopfs::kObjectHeaderSize, mapHeader);

  // Past the last slot is not part of the table. A previous table that was longer left its own
  // slots there when its blocks were carried across, and nothing should be able to read them back.
  memset(tableImage.data() + tableBytes, 0, tableImage.size() - tableBytes);

  std::vector<desktopfs::Pointer> tablePointers;
  for (uint64_t index = 0; index < tableBlocks; ++index) {
    desktopfs::Pointer written;
    if (!co_await writeBlock(reader, tableData[static_cast<size_t>(index)],
                             tableImage.data() + index * desktopfs::kBlockSize, written)) {
      co_return false;
    }

    tablePointers.push_back(written);
  }

  desktopfs::ObjectHeader tableHeader;
  tableHeader.type = desktopfs::kTypeFile;
  tableHeader.size = tableBytes;
  if (!co_await buildTreeInto(reader, tablePointers, tableTree, tableHeader.levels,
                              tableHeader.root)) {
    co_return false;
  }

  // Everything the checkpoint will point at is on its way. The barrier here is what makes the order
  // real: a checkpoint that reached the platter before the tree it names is a checkpoint naming
  // blocks that hold nothing.
  if (!co_await reader.flush()) {
    co_return false;
  }

  desktopfs::Checkpoint next;
  next.generation = checkpoint_.generation + 1;
  next.nextObject = nextObject_;
  next.blocksUsed = 0;
  next.snapshotTable = checkpoint_.snapshotTable;
  next.time = checkpoint_.time;
  next.table = tableHeader;

  for (uint64_t block = 0; block < superblock_.blockCount; ++block) {
    if (mapImage[block / 8] & (1u << (block % 8))) {
      ++next.blocksUsed;
    }
  }

  uint8_t slot[desktopfs::kBlockSize];
  desktopfs::writeCheckpoint(slot, next);

  auto held = co_await reader.claim();
  if (!held) {
    co_return false;
  }

  memcpy(held.data(), slot, desktopfs::kBlockSize);
  auto where = superblock_.checkpointFirst + (next.generation % superblock_.checkpointCount);
  if (!co_await reader.write(deviceBlock(where), perBlock_, held)) {
    co_return false;
  }

  if (!co_await reader.flush()) {
    co_return false;
  }

  // Committed. Only now do the blocks this transaction stopped using become allocatable, because
  // only now is the checkpoint that still pointed at them one nothing will ever choose again.
  for (auto block : pendingFree_) {
    freeMap_[block / 8] &= static_cast<uint8_t>(~(1u << (block % 8)));
  }

  pendingFree_.clear();
  checkpoint_ = next;
  for (auto &known : objects_) {
    known.second->dirty = false;
  }

  // The leaf cache described the tree that has just been replaced.
  leafObject_ = desktopfs::kObjectNone;
  leaf_.clear();
  ++leafGeneration_;
  dirty_ = false;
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

  // Out of what this holds when the object has been changed and not yet committed, and out of the
  // volume otherwise. The two are the same answer for anything nobody has written to.
  const std::vector<desktopfs::Pointer> *pointers = nullptr;
  size_t slot = 0;

  if (object->loaded) {
    pointers = &object->blocks;
    slot = static_cast<size_t>(index);
  } else {
    if (!co_await leafFor(reader, header, file, index)) {
      co_return answer;
    }

    pointers = &leaf_;
    slot = static_cast<size_t>(index - leafFirst_);
  }

  if (slot >= pointers->size()) {
    co_return answer;
  }

  auto first = (*pointers)[slot].block;

  // As far as the run goes: consecutive blocks while there are blocks, and consecutive holes while
  // there are holes. Both are runs the caller can act on in one step, and telling it about them one
  // block at a time would be the read path this format exists to avoid.
  auto blocks = uint64_t{1};
  auto limit = header.blocks() - index;
  while ((blocks < limit) && (slot + blocks < pointers->size())) {
    auto next = (*pointers)[slot + blocks].block;
    if (first ? (next != first + blocks) : (next != 0)) {
      break;
    }
    ++blocks;
  }

  // Whole blocks of this format's own, which is what a run of them is and what a checksum covers.
  // The last block of a file runs past its last byte; that slack is read along with the rest and
  // the library zeroes it, and it is written along with the rest because a block whose tail was
  // left alone would be a block whose hash no longer matches what is in it.
  auto length = blocks * desktopfs::kBlockSize;
  auto within = header.size - index * desktopfs::kBlockSize;
  if (length > within) {
    length = ((within + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize) * desktopfs::kBlockSize;
  }

  answer.block = first ? deviceBlock(first) : 0;
  answer.length = length;
  co_return answer;
}
} // namespace desktop::filesystem
