/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
    if (superblock_.version && (superblock_.version != desktopfs::kVersion)) {
      desktop::base::logError("The volume is desktopfs version %u and this system reads only "
                              "version %u; reformat it to use it.",
                              static_cast<unsigned>(superblock_.version),
                              static_cast<unsigned>(desktopfs::kVersion));
    }
    co_return false;
  }

  if (superblock_.blockCount > reader.blockCount() / perBlock_) {
    desktop::base::logError("The volume says it is %llu blocks and the device is smaller.",
                            static_cast<unsigned long long>(superblock_.blockCount));
    co_return false;
  }

  // The highest generation whose checksum validates, which is all a mount decides. A torn slot
  // fails its checksum and the previous generation is used; a volume with no valid slot is refused,
  // not repaired.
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

  // The root must exist for anything to mount. Reading it is also the first end-to-end check that
  // the object table can be read and its hashes match the writer's.
  auto *root = co_await objectAt(reader, desktopfs::kObjectRoot);
  if (!root || (root->header.type != desktopfs::kTypeDirectory)) {
    desktop::base::logError("The volume's root is missing or is not a directory.");
    co_return false;
  }

  // The whole free-space map. At one bit per block it is 2 KB for a 64 MB volume, so holding it
  // costs less than reading a page of it, and an allocator that read the map on demand would put a
  // disk read inside every write fault.
  map_ = {};
  std::vector<uint8_t> bytes;
  if (!co_await headerAt(reader, desktopfs::kObjectFreeMap, map_.header) ||
      !co_await readTree(reader, map_.header, map_.header.blocks(), map_.tree, map_.blocks) ||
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
  takenSinceSnapshot_.assign(freeMap_.size(), 0);
  cursor_ = 0;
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

  discards_ = reader.discards() && !superblock_.sealed();
  undiscarded_.clear();
  undiscardedAll_ = discards_;
  discarded_ = 0;

  if (!committing_) {
    committing_.emplace(reader.executor());
  }

  if (!naming_) {
    naming_.emplace(reader.executor());
  }

  // How many roots are kept, which decides whether any block may be freed.
  std::vector<desktopfs::Snapshot> kept;
  if (!co_await readSnapshots(reader, kept)) {
    co_return false;
  }

  snapshots_ = kept.size();

  // Object numbers freed by earlier mounts, handed out before the table grows. A volume where files
  // have been created and removed for years mounts with the resulting holes.
  if (!superblock_.sealed() && !co_await readFreeObjects(reader)) {
    desktop::base::logError("The volume's object table could not be read.");
    co_return false;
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

  // No tree: the root pointer is the single data block.
  if (!header.levels) {
    into = header.root;
    co_return true;
  }

  auto pointer = header.root;
  uint8_t node[desktopfs::kBlockSize];

  for (uint32_t level = header.levels; level; --level) {
    // A hole above the leaves means every block below it is a hole, so the answer is known without
    // descending.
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

base::Async<bool> DesktopFormat::readTree(Reader &reader, const desktopfs::ObjectHeader &header,
                                          uint64_t count, Tree &tree,
                                          std::vector<desktopfs::Pointer> &data) {
  tree.count = count;
  tree.levels.assign(header.levels, {});
  data.clear();

  if (!header.levels) {
    if (count) {
      data.push_back(header.root);
    }
    co_return true;
  }

  // A level at a time from the root, each node read once. A hole above the data stands for holes
  // all the way down, so it is expanded rather than read.
  tree.levels.back().push_back(header.root);
  uint8_t node[desktopfs::kBlockSize];
  for (auto level = header.levels; level; --level) {
    auto wanted = (level > 1) ? nodesAt(count, level - 1) : count;
    std::vector<desktopfs::Pointer> below;
    below.reserve(static_cast<size_t>(wanted));

    for (const auto &pointer : tree.levels[level - 1]) {
      if (below.size() >= wanted) {
        break;
      }

      if (!pointer.block) {
        below.resize(below.size() + desktopfs::kFanout);
        continue;
      }

      if (!co_await readBlock(reader, pointer, node)) {
        co_return false;
      }

      for (uint32_t slot = 0; slot < desktopfs::kFanout; ++slot) {
        below.push_back(desktopfs::readPointer(node, slot));
      }
    }

    below.resize(static_cast<size_t>(wanted));
    if (level > 1) {
      tree.levels[level - 2] = std::move(below);
    } else {
      data = std::move(below);
    }
  }

  co_return true;
}

base::Async<bool> DesktopFormat::readData(Reader &reader,
                                          const std::vector<desktopfs::Pointer> &data,
                                          std::vector<uint8_t> &into) {
  into.assign(data.size() * desktopfs::kBlockSize, 0);
  for (size_t index = 0; index < data.size(); ++index) {
    if (data[index].block &&
        !co_await readBlock(reader, data[index], into.data() + index * desktopfs::kBlockSize)) {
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
    if (!level || (level > had) || (index >= tree.levels[level - 1].size())) {
      return desktopfs::Pointer{};
    }
    return tree.levels[level - 1][static_cast<size_t>(index)];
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
    const auto &nodes = tree.levels[level - 1];
    for (auto index = keep; index < nodes.size(); ++index) {
      if (nodes[static_cast<size_t>(index)].block) {
        edit.dropped.push_back(nodes[static_cast<size_t>(index)]);
      }
    }
  }

  return edit;
}

base::Async<bool> DesktopFormat::writeEdit(Reader &reader, Edit &edit,
                                           const std::vector<uint64_t> &into, size_t &used) {
  used = 0;
  edit.written.assign(edit.nodes.size(), desktopfs::Pointer{});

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

    if (used >= into.size()) {
      co_return false;
    }

    memset(block, 0, sizeof(block));
    for (uint32_t slot = 0; slot < desktopfs::kFanout; ++slot) {
      desktopfs::writePointer(block, slot, node.slots[slot]);
    }

    if (!co_await writeBlock(reader, into[used], block, edit.written[at])) {
      co_return false;
    }
    ++used;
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
    tree.levels[level - 1].resize(static_cast<size_t>(nodesAt(edit.count, level)));
  }

  for (size_t at = 0; at < edit.nodes.size(); ++at) {
    const auto &node = edit.nodes[at];
    tree.levels[node.level - 1][static_cast<size_t>(node.index)] = edit.written[at];
  }

  tree.count = edit.count;
}

void DesktopFormat::giveTree(const Tree &tree) {
  for (const auto &level : tree.levels) {
    for (const auto &pointer : level) {
      give(pointer.block);
    }
  }
}

desktopfs::Pointer DesktopFormat::publishedAt(const Object &object, uint64_t index) {
  if (index >= object.blocks.size()) {
    return {};
  }

  auto replaced = object.unsettled.find(index);
  return (replaced != object.unsettled.end()) ? replaced->second
                                              : object.blocks[static_cast<size_t>(index)];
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

base::Async<bool> DesktopFormat::leafFor(Reader &reader, const desktopfs::ObjectHeader &header,
                                         Inode object, uint64_t index) {
  // The block range one leaf covers. With no tree the object is one block and is its own leaf.
  auto first = header.levels ? (index & ~uint64_t{desktopfs::kFanout - 1}) : uint64_t{0};

  if ((leafObject_ == object) && leafCount_ && (index >= leafFirst_) &&
      (index < leafFirst_ + leafCount_)) {
    co_return true;
  }

  // Built separately and installed only after the last read. Fills run concurrently, and one
  // reaching the cache while this was suspended would otherwise find it half built or add its own
  // leaf.
  auto generation = leafGeneration_;
  std::vector<desktopfs::Pointer> built;

  if (!header.levels) {
    built.push_back(header.root);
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
        co_return false;
      }

      pointer = desktopfs::readPointer(node, desktopfs::slotFor(index, level));
    }

    if (!pointer.block) {
      // A hole covering the whole leaf, reported as holes rather than failure so a sparse file
      // reads as zeroes.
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

  // A commit during the read replaced the tree read from. The caller started before that commit and
  // is still answered, but the leaf is not cached for later callers.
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

  // A removed object keeps its table slot with a cleared header. Reported as absent, so a removal
  // in this session reads the same as one from an earlier session, whose header readObjectHeader
  // rejects.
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

  // The free map belongs to the volume rather than living in it, and is held apart; see map_.
  desktopfs::ObjectHeader header;
  if ((object == desktopfs::kObjectFreeMap) || !co_await headerAt(reader, object, header)) {
    co_return nullptr;
  }

  // Another caller may have loaded the same object while this one was suspended. Its entry is what
  // later lookups find, so it is returned rather than adding a second.
  if (held(object, &found)) {
    co_return found;
  }

  auto made = std::make_unique<Object>();
  made->header = header;

  made->identity = ++identities_;
  objects_.emplace_back(object, std::move(made));
  co_return objects_.back().second.get();
}

base::Async<bool> DesktopFormat::load(Reader &reader, Object &object) {
  if (object.loaded) {
    co_return true;
  }

  // Built separately, as in leafFor, since another load of this object may be suspended reading.
  // The first to finish installs its list, and later ones leave it alone, since it may already
  // have been changed. The tree comes with it, which costs one pointer per 256 blocks, so a commit
  // can rewrite the paths to what changed and a removal can free the tree without reading it.
  Tree tree;
  std::vector<desktopfs::Pointer> built;
  if (!co_await readTree(reader, object.header, object.header.blocks(), tree, built)) {
    co_return false;
  }

  if (!object.loaded) {
    object.blocks = std::move(built);
    object.tree = std::move(tree);
    object.loaded = true;
  }
  co_return true;
}

base::Async<bool> DesktopFormat::readBytes(Reader &reader, Object &object,
                                           std::vector<uint8_t> &into) {
  if (!co_await load(reader, object)) {
    co_return false;
  }

  into.assign(object.blocks.size() * desktopfs::kBlockSize, 0);
  for (size_t index = 0; index < object.blocks.size(); ++index) {
    // A hole reads as the zeroes already in the buffer.
    const auto &pointer = contents(object, index);
    if (!pointer.block) {
      continue;
    }

    if (!co_await readBlock(reader, pointer, into.data() + index * desktopfs::kBlockSize)) {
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
  if (!free_) {
    return 0;
  }

  for (uint64_t tried = 0; tried < blocks; ++tried) {
    auto block = (cursor_ + tried) % blocks;
    if (used(block)) {
      continue;
    }

    mark(block);
    cursor_ = (block + 1) % blocks;
    --free_;

    // No committed root reaches this block yet, so a sweep would otherwise find it unused.
    taken_.push_back(block);
    takenSinceSnapshot_[block / 8] |= static_cast<uint8_t>(1u << (block % 8));
    return block;
  }

  return 0;
}

void DesktopFormat::mark(uint64_t block) {
  freeMap_[block / 8] |= static_cast<uint8_t>(1u << (block % 8));
  mapDirty_[block / kMapSpan] = true;
}

void DesktopFormat::unmark(uint64_t block) {
  freeMap_[block / 8] &= static_cast<uint8_t>(~(1u << (block % 8)));
  mapDirty_[block / kMapSpan] = true;
}

void DesktopFormat::untake(uint64_t block, bool committed) {
  if (!block || (block >= superblock_.blockCount) || !used(block)) {
    return;
  }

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

  uint32_t levels = 0;
  auto needs =
      tableBlocks + nodesFor(tableBlocks, levels) + mapBlocks + nodesFor(mapBlocks, levels);

  // What a removal may use: rewriting a directory or two, and their trees.
  constexpr uint64_t kRemovalMargin = 16;
  if (!freeing) {
    needs += kRemovalMargin;
  }

  return needs;
}

uint64_t DesktopFormat::commitNeeds(const Object *changing, bool freeing) const {
  auto needs = commitBase(freeing);
  uint32_t levels = 0;
  for (const auto &[number, object] : objects_) {
    if (!object->dirty && !object->publishing && (object.get() != changing)) {
      continue;
    }

    auto blocks = std::max<uint64_t>(object->blocks.size(), object->header.blocks());
    needs += nodesFor(blocks + (object.get() == changing), levels);
  }

  return needs;
}

uint64_t DesktopFormat::takeData(const Object *changing, bool freeing) {
  // Counting every changed object's tree is linear in the objects loaded, so it is skipped while
  // the volume is far from full. A tree needs at most one node per 255 blocks it covers plus one
  // per level, and four levels cover 16 TB. The changed objects cover no more than the volume
  // between them, unless one is a sparse file far longer than what it stores, which this bound
  // does not account for.
  constexpr uint64_t kLevels = 4;
  auto bound = commitBase(freeing) + superblock_.blockCount / (desktopfs::kFanout - 1) +
               kLevels * (objects_.size() + 1);
  if ((free_ <= bound) && (free_ <= commitNeeds(changing, freeing))) {
    return 0;
  }

  return take();
}

base::Async<uint64_t> DesktopFormat::obtain(Reader &reader, const Object *changing, bool freeing) {
  if (auto block = takeData(changing, freeing)) {
    co_return block;
  }

  // With nothing pending and nothing kept, no commit or sweep would find more, unless a discard is
  // holding free blocks, which it gives back before letting go of committing_.
  if (pendingFree_.empty() && !snapshots_ && !discarding_) {
    co_return 0;
  }

  auto held = co_await committing_->lock();

  // Another commit may have run while this waited.
  if (auto block = takeData(changing, freeing)) {
    co_return block;
  }

  if (!co_await commitLocked(reader)) {
    co_return 0;
  }

  // Committed first, so the sweep's roots include everything this transaction did.
  if (snapshots_ && !co_await sweep(reader)) {
    co_return 0;
  }

  co_return takeData(changing, freeing);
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

  // A block at a time, since 64 slots share one and reading the table per slot is the cost this
  // avoids.
  constexpr uint64_t kPerBlock = desktopfs::kBlockSize / desktopfs::kObjectHeaderSize;
  uint8_t block[desktopfs::kBlockSize];

  for (uint64_t index = 0; (index * kPerBlock < count) && (index < table_.blocks.size()); ++index) {
    auto pointer = table_.blocks[static_cast<size_t>(index)];
    if (!pointer.block || !co_await readBlock(reader, pointer, block)) {
      // An unreadable table block is damage, but the volume still mounts: the numbers in that block
      // stay unavailable rather than being reused over whatever they describe.
      continue;
    }

    auto first = index * kPerBlock;
    auto last = first + kPerBlock;
    if (last > count) {
      last = count;
    }

    for (auto number = (first < desktopfs::kFirstObject) ? desktopfs::kFirstObject : first;
         number < last; ++number) {
      // Free means a cleared header only. readObjectHeader also rejects a header whose depth cannot
      // hold its length, which is damage rather than a free number; reusing it would overwrite what
      // it describes.
      desktopfs::ObjectHeader header;
      desktopfs::readObjectHeader(
          block + (number * desktopfs::kObjectHeaderSize) % desktopfs::kBlockSize, header);
      if (header.type == desktopfs::kTypeNone) {
        freeObjects_.push_back(number);
      }
    }
  }

  // Largest first, as takeObject and the trim at commit both expect.
  std::reverse(freeObjects_.begin(), freeObjects_.end());
  co_return true;
}

void DesktopFormat::give(uint64_t block) {
  if (!block || (block >= superblock_.blockCount)) {
    return;
  }

  // A block older than the newest snapshot may be held by one, and there is no per-block way to
  // tell, so for those accounting stops being incremental and only the sweep frees them. That is
  // the full cost of a snapshot.
  if (mayBeKept(block)) {
    return;
  }

  // The bit stays set until the commit that stops the previous checkpoint referring to this block.
  // The map written in that commit has it clear, since the new checkpoint does not reference it;
  // the allocator cannot use it yet, since the previous checkpoint still does.
  pendingFree_.push_back(block);
}

bool DesktopFormat::mayBeKept(uint64_t block) const {
  // A snapshot's root is a committed checkpoint, written whole before the snapshot is taken, so a
  // block allocated after that was free when the root was written and cannot be in it.
  return snapshots_ && !(takenSinceSnapshot_[block / 8] & (1u << (block % 8)));
}

bool DesktopFormat::reserve(uint64_t count, std::vector<uint64_t> &into) {
  into.clear();
  into.reserve(static_cast<size_t>(count));

  for (uint64_t index = 0; index < count; ++index) {
    auto block = take();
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

void DesktopFormat::release(const std::vector<desktopfs::Pointer> &blocks) {
  for (const auto &pointer : blocks) {
    give(pointer.block);
  }
}

void DesktopFormat::settle(Object &object, uint64_t index) {
  auto replaced = object.unsettled.find(index);
  if (replaced != object.unsettled.end()) {
    give(replaced->second.block);
    object.unsettled.erase(replaced);
  }
  object.unwritten.erase(index);
  object.changed.insert(index);
}

const desktopfs::Pointer &DesktopFormat::contents(const Object &object, size_t index) {
  if (!object.unwritten.empty() && object.unwritten.count(index)) {
    return object.unsettled.at(index);
  }
  return object.blocks[index];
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

base::Async<bool> DesktopFormat::records(Reader &reader, Inode directory,
                                         std::vector<desktopfs::Record> &into) {
  auto *object = co_await objectAt(reader, directory);
  if (!object || (object->header.type != desktopfs::kTypeDirectory)) {
    co_return false;
  }

  std::vector<uint8_t> bytes;
  if (!co_await readBytes(reader, *object, bytes)) {
    co_return false;
  }

  for (size_t start = 0; start + desktopfs::kBlockSize <= bytes.size();
       start += desktopfs::kBlockSize) {
    const auto *block = bytes.data() + start;
    size_t offset = 0;
    desktopfs::Record record;

    while (desktopfs::readRecord(block, offset, record)) {
      // A removed record is a hole in the block, not its end. It is dropped rather than kept, since
      // this returns the directory's contents and the packing is rebuilt from scratch on every
      // change.
      if (!record.object) {
        continue;
      }

      // A record naming an object the table lacks outlived its object. Dropped for the same reason:
      // a name that cannot be looked up must not block creating that name, and the next change to
      // this directory packs it away.
      if (!co_await objectAt(reader, record.object)) {
        desktop::base::logWarning(
            "A directory names object %llu, which is not in the object table.",
            static_cast<unsigned long long>(record.object));
        continue;
      }

      into.push_back(record);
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

  std::vector<std::vector<uint8_t>> blocks;
  if (!packRecords(from, blocks)) {
    co_return false;
  }

  co_return co_await setContents(reader, *object, blocks, blocks.size() * desktopfs::kBlockSize,
                                 freeing);
}

bool DesktopFormat::packRecords(const std::vector<desktopfs::Record> &from,
                                std::vector<std::vector<uint8_t>> &blocks) {
  // Packed afresh rather than edited in place. A directory is a few blocks and copy-on-write would
  // rewrite it anyway, so a free-record list would add bookkeeping for no benefit.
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
      untake(pointer.block);
    }
    written.clear();
  };

  for (const auto &block : blocks) {
    auto where = co_await obtain(reader, &object, freeing);
    if (!where) {
      abandon();
      co_return false;
    }

    desktopfs::Pointer pointer;
    if (!co_await writeBlock(reader, where, block.data(), pointer)) {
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
  release(object.blocks);
  object.blocks = std::move(written);
  for (uint64_t index = 0; index < object.blocks.size(); ++index) {
    object.changed.insert(index);
  }

  object.header.size = size;
  object.loaded = true;
  object.dirty = true;
  dirty_ = true;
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
  if (!co_await load(reader, object)) {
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

    // A hole in a compressed stream means a lost piece, which is corruption: nothing writes one.
    auto first = contents(object, static_cast<size_t>(index)).block;
    if (!first) {
      co_return false;
    }

    // As many consecutive blocks as fit in the buffer and remain in the stream, in one transfer.
    // The writer lays streams down contiguously, so this is usually the rest of the stream; reading
    // a block at a time cost a round trip per 4 KB.
    uint64_t run = 1;
    auto covered = desktopfs::kBlockSize - (at % desktopfs::kBlockSize);
    while ((run < perRead) && (covered < length) && (index + run < object.blocks.size()) &&
           (contents(object, static_cast<size_t>(index + run)).block == first + run)) {
      ++run;
      covered += desktopfs::kBlockSize;
    }

    auto held = co_await reader.read(deviceBlock(first), static_cast<uint32_t>(run * perBlock_));
    if (!held) {
      co_return false;
    }

    // Every block in the run is checked against its pointer, as readBlock does, so a walk never
    // descends into a bad sector's contents.
    for (uint64_t which = 0; which < run; ++which) {
      auto *bytes = held.data() + which * desktopfs::kBlockSize;
      if (desktopfs::checksum(bytes, desktopfs::kBlockSize) !=
          contents(object, static_cast<size_t>(index + which)).hash) {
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

  // The chunk count the file's length requires. A table claiming otherwise is not walked.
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

  // Chunks follow the table, which is padded to 8 bytes so the first chunk is aligned.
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

  // Past the end of the file, which is not a failure: the rest of the buffer already holds the
  // zeroes map() promises.
  if (offset >= end) {
    co_return true;
  }

  std::vector<uint8_t> packed;
  std::vector<uint8_t> plain(desktopfs::kChunkSize);

  // Each chunk's offset in the stream, the sum of the preceding chunks' sizes.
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
      desktop::base::logError("A compressed chunk of object %llu failed to decompress.",
                              static_cast<unsigned long long>(file));
      co_return false;
    }

    // The part of this chunk the caller requested, which is all of it except at the two ends.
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
  // Through records() rather than rereading blocks, so a listing and create()'s conflict check
  // agree.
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

  std::vector<desktopfs::Record> held;
  if (!co_await records(reader, place.directory, held)) {
    co_return nullptr;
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
  Inode number = 0;
  auto *object = co_await objectOf(reader, file, number);
  if (!object || (object->header.type != desktopfs::kTypeFile)) {
    co_return false;
  }

  if (!co_await load(reader, *object)) {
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

  auto first = offset / desktopfs::kBlockSize;
  auto last = (end + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize;

  for (auto index = first; index < last; ++index) {
    // Before reading the block list, since obtaining a block may commit, and a commit trims it.
    auto where = co_await obtain(reader, object, false);
    if (!where) {
      co_return false;
    }

    if (index >= object->blocks.size()) {
      object->blocks.resize(static_cast<size_t>(index) + 1);
    }

    auto had = object->blocks[static_cast<size_t>(index)];
    auto settled = !object->unsettled.count(index);
    auto unwritten = object->unwritten.count(index) != 0;

    // A fresh block rather than writing in place, since the block may be in a durable checkpoint.
    //
    // Its contents are the file's existing bytes, since a page granted here may never come back
    // dirty: it may be reclaimed, or written and collected by an earlier flush. Usually the new
    // block is left unwritten and reads go to the one it replaces, which stays held until the new
    // one settles, so nothing is copied. The exception is a replacement already written but not
    // settled: it is the only copy of what was written to it, and it is about to be freed, so its
    // contents are copied. A hole needs nothing, since it reads as zeroes.
    if (settled || unwritten) {
      object->blocks[static_cast<size_t>(index)] = {where, 0};
      object->unwritten.insert(index);
    } else {
      auto copy = co_await reader.claim();
      if (!copy) {
        untake(where);
        co_return false;
      }

      auto source = co_await reader.read(deviceBlock(had.block), perBlock_);
      if (!source) {
        untake(where);
        co_return false;
      }

      memcpy(copy.data(), source.data(), desktopfs::kBlockSize);
      if (!co_await reader.write(deviceBlock(where), perBlock_, copy)) {
        untake(where);
        co_return false;
      }

      object->blocks[static_cast<size_t>(index)] = {
          where, desktopfs::checksum(copy.data(), desktopfs::kBlockSize)};
    }

    // The block replaced keeps being published until the new one settles. A replacement that had
    // not settled was never published, so nothing still needs it.
    if (settled) {
      object->unsettled.emplace(index, had);
    } else {
      give(had.block);
    }
    object->changed.insert(index);
  }

  object->header.modified = modified;
  object->dirty = true;
  dirty_ = true;
  co_return co_await describe(reader, number, file.name, into);
}

base::Async<bool> DesktopFormat::wrote(Reader &reader, Inode file, uint64_t offset,
                                       const uint8_t *bytes, uint64_t length, bool settled) {
  auto *object = co_await objectAt(reader, file);
  if (!object || !object->loaded) {
    co_return false;
  }

  if ((offset % desktopfs::kBlockSize) || (length % desktopfs::kBlockSize)) {
    co_return false;
  }

  // The hash of the data written, recorded against its block. The library moves the bytes; this is
  // the only place the format sees them, and without it the pointer would carry the hash of the
  // block's previous contents.
  for (uint64_t done = 0; done < length; done += desktopfs::kBlockSize) {
    auto index = (offset + done) / desktopfs::kBlockSize;
    if (index >= object->blocks.size()) {
      co_return false;
    }

    auto &pointer = object->blocks[static_cast<size_t>(index)];
    auto hash = desktopfs::checksum(bytes + done, desktopfs::kBlockSize);

    // The block holds the file's bytes now, so reads come to it.
    object->unwritten.erase(index);

    // A settled block may already be in a durable checkpoint, which a write in place would leave
    // naming different contents. Only a library bug writes one, and rewriting identical bytes, as a
    // retried transfer can, changes nothing.
    auto replaced = object->unsettled.find(index);
    if (replaced == object->unsettled.end()) {
      if (hash != pointer.hash) {
        desktop::base::logError("Block %llu of the volume was written in place after it settled.",
                                static_cast<unsigned long long>(pointer.block));
      }
    } else if (settled) {
      // The replacement is final, so commits publish it from now on, and the block it replaced is
      // freed once one has.
      give(replaced->second.block);
      object->unsettled.erase(replaced);
    }

    pointer.hash = hash;
    object->changed.insert(index);
  }

  object->dirty = true;
  dirty_ = true;
  co_return true;
}

base::Async<bool> DesktopFormat::truncate(Reader &reader, const Place &file, uint64_t size,
                                          uint64_t modified, Entry &into) {
  Inode number = 0;
  auto *object = co_await objectOf(reader, file, number);
  if (!object || (object->header.type == desktopfs::kTypeDirectory)) {
    co_return false;
  }

  if (!co_await load(reader, *object)) {
    co_return false;
  }

  auto wanted = (size + desktopfs::kBlockSize - 1) / desktopfs::kBlockSize;

  // The new last block's slack is cleared, the part of this that is not arithmetic.
  //
  // The bytes past the new length are old file contents, and a block keeping them would expose them
  // again the next time the file grew: bytes past the length read as zeroes only because the fill
  // path zeroes past the current length. So the block is rewritten (to a new block, like everything
  // here) with its tail cleared. A last block that is a hole already reads as zeroes.
  //
  // Done before anything changes, since obtaining a block may commit, and the commit must find the
  // object as it was.
  auto tail = static_cast<size_t>(size % desktopfs::kBlockSize);
  desktopfs::Pointer cleared;
  if (tail && (wanted <= object->blocks.size()) &&
      contents(*object, static_cast<size_t>(wanted) - 1).block) {
    // Before claiming a buffer, since a commit made while obtaining it claims one too.
    auto where = co_await obtain(reader, object, false);
    if (!where) {
      co_return false;
    }

    auto scratch = co_await reader.claim();
    if (!scratch) {
      untake(where);
      co_return false;
    }

    auto source = co_await reader.read(
        deviceBlock(contents(*object, static_cast<size_t>(wanted) - 1).block), perBlock_);
    if (!source) {
      untake(where);
      co_return false;
    }

    memcpy(scratch.data(), source.data(), desktopfs::kBlockSize);
    memset(scratch.data() + tail, 0, desktopfs::kBlockSize - tail);

    if (!co_await reader.write(deviceBlock(where), perBlock_, scratch)) {
      untake(where);
      co_return false;
    }

    cleared = {where, desktopfs::checksum(scratch.data(), desktopfs::kBlockSize)};
  }

  // Shrinking frees the blocks past the new end. Growing leaves holes, which read as zeroes and
  // cost nothing until written.
  if (wanted < object->blocks.size()) {
    for (auto index = wanted; index < object->blocks.size(); ++index) {
      give(object->blocks[static_cast<size_t>(index)].block);
      settle(*object, index);
    }
  }

  object->blocks.resize(static_cast<size_t>(wanted));

  // The cleared block is written here and settled: the library ends its grant on the page holding
  // the new end, so nothing writes it in place.
  if (cleared.block) {
    give(object->blocks.back().block);
    object->blocks.back() = cleared;
    settle(*object, wanted - 1);
  }

  object->header.size = size;
  object->header.modified = modified;
  object->dirty = true;
  dirty_ = true;
  co_return co_await describe(reader, number, file.name, into);
}

base::Async<bool> DesktopFormat::setModified(Reader &reader, const Place &target, uint64_t modified,
                                             Entry &into) {
  Inode number = 0;
  auto *object = co_await objectOf(reader, target, number);
  if (!object || object->header.readOnly()) {
    co_return false;
  }

  object->header.modified = modified;
  object->dirty = true;
  dirty_ = true;
  co_return co_await describe(reader, number, target.name, into);
}

base::Async<bool> DesktopFormat::create(Reader &reader, Inode directory, const std::string &name,
                                        bool isDirectory, uint64_t modified, Entry &into) {
  co_return co_await make(reader, directory, name,
                          isDirectory ? desktopfs::kTypeDirectory : desktopfs::kTypeFile, {},
                          modified, into);
}

base::Async<bool> DesktopFormat::createLink(Reader &reader, Inode directory,
                                            const std::string &name, const std::string &target,
                                            uint64_t modified, Entry &into) {
  // One block, which readLink() relies on. The library's limit is below it.
  if (target.empty() || (target.size() > desktopfs::kBlockSize)) {
    co_return false;
  }

  co_return co_await make(reader, directory, name, desktopfs::kTypeSymlink, target, modified, into);
}

base::Async<bool> DesktopFormat::make(Reader &reader, Inode directory, const std::string &name,
                                      uint16_t type, const std::string &target, uint64_t modified,
                                      Entry &into) {
  if (name.empty() || (name.size() > desktopfs::kMaximumNameLength)) {
    co_return false;
  }

  // A directory's records are read, changed and written back with awaits between; see naming_.
  auto naming = co_await naming_->lock();

  std::vector<desktopfs::Record> held;
  if (!co_await records(reader, directory, held)) {
    co_return false;
  }

  if (indexOf(held, name) != held.size()) {
    co_return false;
  }

  auto number = takeObject();
  auto made = std::make_unique<Object>();
  made->header.type = type;
  made->header.modified = modified;
  made->header.created = modified;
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
    co_return false;
  }

  // A link's target is its contents, written now, since no File channel will ever write them.
  if (type == desktopfs::kTypeSymlink) {
    std::vector<std::vector<uint8_t>> contents(1, std::vector<uint8_t>(desktopfs::kBlockSize, 0));
    memcpy(contents.front().data(), target.data(), target.size());
    if (!co_await setContents(reader, *object, contents, target.size(), false)) {
      forgetObject(number, *object);
      co_return false;
    }
  }

  held.push_back(desktopfs::Record{
      .object = number,
      .length = 0,
      .type = type,
      .flags = 0,
      .name = name,
  });

  if (!co_await setRecords(reader, directory, held)) {
    forgetObject(number, *object);
    co_return false;
  }

  // Set with the directory's change, which nothing awaits between, so the commit that publishes
  // the name publishes the object.
  object->named = true;

  co_return co_await describe(reader, number, name, into);
}

base::Async<bool> DesktopFormat::remove(Reader &reader, Inode directory, const std::string &name) {
  // A directory's records are read, changed and written back with awaits between; see naming_.
  auto naming = co_await naming_->lock();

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

  // A non-empty directory is refused rather than emptied, since its contents are for their owners
  // to remove.
  if (object->header.type == desktopfs::kTypeDirectory) {
    std::vector<desktopfs::Record> inside;
    if (!co_await records(reader, number, inside)) {
      co_return false;
    }

    if (!inside.empty()) {
      co_return false;
    }
  }

  // Frees everything it occupied, data and tree alike, which loading puts in memory.
  if (!co_await load(reader, *object)) {
    co_return false;
  }

  // The directory record is removed first, since it is the last step that can fail. Clearing the
  // object first would, on failure, leave a record naming nothing: a name that could be neither
  // looked up nor created again.
  held.erase(held.begin() + static_cast<long>(at));
  if (!co_await setRecords(reader, directory, held, true)) {
    co_return false;
  }

  forgetObject(number, *object);
  co_return true;
}

base::Async<bool> DesktopFormat::orphan(Reader &reader, Inode directory, const std::string &name,
                                        Inode &into) {
  // A directory's records are read, changed and written back with awaits between; see naming_.
  auto naming = co_await naming_->lock();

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
  if (!object || (object->header.type != desktopfs::kTypeFile)) {
    co_return false;
  }

  // Loaded now, since no tree will be published for it again: from here on its block list is the
  // only description of its data, which commits clear in the map and the sweep keeps.
  if (!co_await load(reader, *object)) {
    co_return false;
  }

  held.erase(held.begin() + static_cast<long>(at));
  if (!co_await setRecords(reader, directory, held, true)) {
    co_return false;
  }

  // Set with the directory's change, which nothing awaits between, so a commit publishes either
  // the record and the object or neither. One already writing publishes both as they were when it
  // started, and the next one neither.
  object->orphaned = true;
  object->dirty = true;
  dirty_ = true;
  into = number;
  co_return true;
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

void DesktopFormat::forgetObject(Inode number, Object &object) {
  // Called with no await since the caller's change to the records that named the object, so no
  // commit can come between the two: it would publish the object with no name.
  //
  // A commit still writing took the object's tree with it, and frees the tree it publishes once it
  // finds the object gone. See commitLocked.
  release(object.blocks);
  giveTree(object.tree);
  for (const auto &[index, unsettled] : object.unsettled) {
    give(unsettled.block);
  }

  object.blocks.clear();
  object.tree = {};
  object.unsettled.clear();
  object.unwritten.clear();
  object.changed.clear();
  object.header = desktopfs::ObjectHeader{};
  object.loaded = true;
  object.named = true;
  object.dirty = true;
  giveObject(number);
  dirty_ = true;
}

base::Async<bool> DesktopFormat::rename(Reader &reader, Inode directory, const std::string &name,
                                        Inode into, const std::string &to, bool replace,
                                        Entry &renamed, Inode &displaced) {
  if (to.empty() || (to.size() > desktopfs::kMaximumNameLength)) {
    co_return false;
  }

  // Directory records are read, changed and written back with awaits between; see naming_.
  auto naming = co_await naming_->lock();

  auto moving = into != directory;
  std::vector<desktopfs::Record> source;
  std::vector<desktopfs::Record> destination;
  if (!co_await records(reader, directory, source) ||
      (moving && !co_await records(reader, into, destination))) {
    co_return false;
  }

  auto &target = moving ? destination : source;
  auto at = indexOf(source, name);
  auto existing = indexOf(target, to);
  if ((at == source.size()) || (!moving && (existing == at))) {
    co_return false;
  }

  auto number = source[at].object;

  // What the destination held, which goes in the same step as the rename. Prepared first, since
  // everything that can fail must fail before either directory changes.
  Object *replaced = nullptr;
  Inode replacedNumber = 0;
  if (existing != target.size()) {
    if (!replace) {
      co_return false;
    }

    replacedNumber = target[existing].object;
    replaced = co_await objectAt(reader, replacedNumber);
    auto *renaming = co_await objectAt(reader, number);
    // A file may replace a link and a link a file, but a directory only a directory.
    auto directories = [](const Object &object) {
      return object.header.type == desktopfs::kTypeDirectory;
    };
    if (!replaced || !renaming || (directories(*replaced) != directories(*renaming))) {
      co_return false;
    }

    if (replaced->header.type == desktopfs::kTypeDirectory) {
      std::vector<desktopfs::Record> inside;
      if (!co_await records(reader, replacedNumber, inside) || !inside.empty()) {
        co_return false;
      }
    }

    // A file is orphaned, as orphan() leaves one, and anything else freed with its tree, as
    // remove() frees it. Both need the block list and tree, which loading reads.
    if (!co_await load(reader, *replaced)) {
      co_return false;
    }
  }

  auto record = source[at];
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
    co_return false;
  }

  std::vector<std::vector<uint8_t>> fromBlocks;
  std::vector<std::vector<uint8_t>> intoBlocks;
  if (!packRecords(source, fromBlocks) || (moving && !packRecords(destination, intoBlocks))) {
    co_return false;
  }

  // A directory losing a name may use the margin a removal does (see takeData), as may one whose
  // new name replaces another, since what that frees is the point.
  std::vector<desktopfs::Pointer> fromWritten;
  std::vector<desktopfs::Pointer> intoWritten;
  if (!co_await writeContents(reader, *from, fromBlocks, moving || replaced, fromWritten)) {
    co_return false;
  }
  if (moving &&
      !co_await writeContents(reader, *receiving, intoBlocks, replaced != nullptr, intoWritten)) {
    for (const auto &pointer : fromWritten) {
      untake(pointer.block);
    }
    co_return false;
  }

  // From here to the end of the replaced object's change nothing awaits, so a commit takes either
  // the volume before the rename or after it: never the name in both directories or neither, and
  // never the replaced object without its name. See services/storage.md.
  installContents(*from, std::move(fromWritten), fromBlocks.size() * desktopfs::kBlockSize);
  if (moving) {
    installContents(*receiving, std::move(intoWritten), intoBlocks.size() * desktopfs::kBlockSize);
  }

  if (replaced && (replaced->header.type == desktopfs::kTypeFile)) {
    replaced->orphaned = true;
    replaced->dirty = true;
    dirty_ = true;
    displaced = replacedNumber;
  } else if (replaced) {
    forgetObject(replacedNumber, *replaced);
  }

  co_return co_await describe(reader, number, to, renamed);
}

// The seal, the last check before a mount serves anything: a volume that does not match what it
// was built as is not mounted.
base::Async<bool> DesktopFormat::verify(Reader &reader) {
  if (!superblock_.sealed()) {
    co_return true;
  }

  // Seal verification reads and hashes every allocated block.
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
  co_return true;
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

base::Async<bool> DesktopFormat::verifySeal(Reader &reader) {
  desktopfs::Digest digest;

  auto perRead = reader.bufferSize() / desktopfs::kBlockSize;
  auto used = [this](uint64_t block) { return (freeMap_[block / 8] & (1u << (block % 8))) != 0; };

  for (uint64_t block = 0; block < superblock_.blockCount;) {
    if (!used(block)) {
      ++block;
      continue;
    }

    // A run of in-use blocks, read in one transfer: a sealed volume is read in full, and reading a
    // block at a time would cost a round trip per 4 KB of an install.
    uint64_t run = 1;
    while ((run < perRead) && (block + run < superblock_.blockCount) && used(block + run)) {
      ++run;
    }

    auto held = co_await reader.read(deviceBlock(block), static_cast<uint32_t>(run * perBlock_));
    if (!held) {
      desktop::base::logError("Seal read failed on %s at block %llu.", superblock_.label.c_str(),
                              static_cast<unsigned long long>(block));
      co_return false;
    }

    // The superblock is hashed with its checksum and digest fields read as zeros, so the digest
    // does not depend on the two fields written after it was computed.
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
  if (!co_await readBytes(reader, *object, bytes)) {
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
  // The snapshot table is an ordinary object, created when the first snapshot is kept.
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

  if (!co_await load(reader, *object)) {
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

  // takeData rather than obtain: the caller holds committing_, so this cannot commit to make room.
  auto abandon = [&]() {
    for (const auto &pointer : written) {
      untake(pointer.block);
    }
  };

  for (size_t index = 0; index < blocks; ++index) {
    auto where = takeData(object, false);
    if (!where) {
      abandon();
      co_return false;
    }

    desktopfs::Pointer pointer;
    if (!co_await writeBlock(reader, where, image.data() + index * desktopfs::kBlockSize,
                             pointer)) {
      untake(where);
      abandon();
      co_return false;
    }

    written.push_back(pointer);
  }

  // Installed only once the whole table is written, so a failure above leaves the snapshots
  // unchanged. The old blocks are freed directly rather than through give(), which refuses while a
  // snapshot exists; no snapshot references the table's own blocks, since the table is outside
  // every root's tree.
  for (const auto &pointer : object->blocks) {
    if (pointer.block) {
      pendingFree_.push_back(pointer.block);
    }
  }

  object->blocks = std::move(written);
  for (uint64_t index = 0; index < object->blocks.size(); ++index) {
    object->changed.insert(index);
  }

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

  auto held = co_await committing_->lock();

  // Commit everything first, so the kept root is one on the volume rather than only in memory.
  if (!co_await commitLocked(reader)) {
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

  // Everything taken so far may be in the kept root. Cleared before the awaits below, which can
  // only make blocks taken meanwhile look older than they are.
  std::fill(takenSinceSnapshot_.begin(), takenSinceSnapshot_.end(), 0);

  // Blocks freed with no snapshot held, while the commit above wrote or since the one before it,
  // which the kept root may still name. They stay marked used, and the next sweep frees those no
  // root reaches.
  pendingFree_.clear();

  if (!co_await writeSnapshots(reader, kept)) {
    co_return false;
  }

  // Counted before the following commit, so its allocation already knows what may be freed.
  snapshots_ = kept.size();
  co_return co_await commitLocked(reader);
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

  // The table itself, then everything it names.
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

  // The superblock and checkpoint slots, which belong to no root and are never free.
  for (uint64_t block = 0; block < desktopfs::kCheckpointFirst + superblock_.checkpointCount;
       ++block) {
    marks[block / 8] |= static_cast<uint8_t>(1u << (block % 8));
  }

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

  // The snapshot table, which no root's tree reaches but the checkpoint names.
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

  if (!ok) {
    co_return false;
  }

  // What the roots reach, plus what was allocated since the last commits and so is in no committed
  // root, including during the sweep's own reads, plus what this transaction stopped using and may
  // not reuse until it commits.
  auto keep = [&marks](uint64_t block) {
    if (block && (block / 8 < marks.size())) {
      marks[block / 8] |= static_cast<uint8_t>(1u << (block % 8));
    }
  };

  for (auto block : takenBefore_) {
    keep(block);
  }

  for (auto block : taken_) {
    keep(block);
  }

  for (auto block : pendingFree_) {
    keep(block);
  }

  // Blocks an object holds that its committed tree does not. Normally all in taken_ too, unless
  // taken before the commit before last, which an unsettled replacement can be however long ago.
  // An orphan's data blocks are among them, since it stays changed; its tree is kept as well, since
  // no committed root reaches it and release() frees it.
  for (const auto &[number, object] : objects_) {
    if (object->dirty || !object->unsettled.empty()) {
      for (const auto &pointer : object->blocks) {
        keep(pointer.block);
      }
    }

    for (const auto &[index, replaced] : object->unsettled) {
      keep(replaced.block);
    }

    if (object->orphaned) {
      for (const auto &level : object->tree.levels) {
        for (const auto &pointer : level) {
          keep(pointer.block);
        }
      }
    }
  }

  freeMap_ = std::move(marks);
  std::fill(mapDirty_.begin(), mapDirty_.end(), true);
  cursor_ = 0;
  free_ = 0;
  for (uint64_t block = 0; block < superblock_.blockCount; ++block) {
    free_ += !(freeMap_[block / 8] & (1u << (block % 8)));
  }
  dirty_ = true;

  if (discards_) {
    undiscarded_ = {};
    undiscardedAll_ = true;
  }
  co_return true;
}

base::Async<bool> DesktopFormat::forgetSnapshot(Reader &reader, const std::string &name) {
  auto held = co_await committing_->lock();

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

  // Counted before the sweep, since the sweep reads the table back and its result must agree with
  // what may be freed afterward.
  snapshots_ = kept.size();

  // The table must be on the volume before the sweep walks it, and the sweep's result must be on
  // the volume before anything allocates against it.
  co_return (co_await commitLocked(reader)) && (co_await sweep(reader)) &&
      (co_await commitLocked(reader));
}

base::Async<bool> DesktopFormat::space(Reader &reader, Space &into) {
  (void)reader;

  into.blockSize = desktopfs::kBlockSize;
  into.totalBlocks = superblock_.blockCount;
  into.files = objects_.size();

  // The in-memory map, so blocks this transaction allocated are already counted as used and blocks
  // it freed are not yet free (the previous checkpoint still references them). It lags by at most
  // one commit, toward reporting less free space. Blocks a discard holds are free: an allocation
  // that needs them waits for it in obtain(), and a pass after a sweep can hold most of the volume
  // for as long as the device takes. Less what is kept for committing, which nothing else can use.
  auto kept = commitNeeds(nullptr, false);
  auto free = free_ + discarding_;
  into.freeBlocks = (free > kept) ? (free - kept) : 0;
  into.discardedBlocks = discarded_;
  co_return true;
}

base::Async<bool> DesktopFormat::discardFree(Reader &reader) {
  // Freed blocks wait until there are a megabyte of them, so a volume changing a little at a time
  // does not send a discard for each block a commit replaced.
  constexpr size_t kDiscardAtLeast = 256;
  if (!discards_ || (!undiscardedAll_ && (undiscarded_.size() < kDiscardAtLeast))) {
    co_return true;
  }

  // Taken before the first await, so blocks freed meanwhile wait for the next pass.
  std::vector<std::pair<uint64_t, uint64_t>> runs;
  if (undiscardedAll_) {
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

  for (const auto &[first, end] : runs) {
    if (!co_await discardWithin(reader, first, end)) {
      // Most likely the volume going away. A device that fails discards is not asked again, since
      // nothing depends on them.
      base::logWarning("Discarding free blocks failed; this volume sends no more discards.");
      discards_ = false;
      undiscarded_ = {};
      co_return false;
    }
  }

  co_return true;
}

base::Async<bool> DesktopFormat::discardWithin(Reader &reader, uint64_t first, uint64_t end) {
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

  end = std::min(end, superblock_.blockCount);
  for (auto at = first; at < end;) {
    // A discarded block is marked used while the device works on it, so nothing allocates and
    // writes it meanwhile, which the device would not order against the discard. committing_ is
    // held for as long, so no commit writes the map with it marked: a volume stopped then would
    // have lost the block for good.
    auto held = co_await committing_->lock();

    // Only what is free now, since blocks may have been taken while this waited.
    while ((at < end) && used(at)) {
      at = ((at % 8) || (freeMap_[at / 8] != 0xff)) ? (at + 1) : (at + 8);
    }

    auto stop = at;
    while ((stop < end) && (stop - at < kPiece) && !used(stop)) {
      ++stop;
    }

    if (at == stop) {
      break;
    }

    auto count = stop - at;
    mark(at, stop, true);
    free_ -= count;
    discarding_ += count;

    auto ok = co_await reader.discard(deviceBlock(at), count * perBlock_);

    mark(at, stop, false);
    free_ += count;
    discarding_ -= count;
    if (!ok) {
      co_return false;
    }

    discarded_ += count;
    at = stop;
  }

  co_return true;
}

base::Async<bool> DesktopFormat::commit(Reader &reader) {
  auto held = co_await committing_->lock();
  co_return co_await commitLocked(reader);
}

void DesktopFormat::stopUsing(Transaction &transaction, uint64_t block) const {
  // As give(): a block a snapshot may hold is left to the sweep.
  if (block && (block < superblock_.blockCount) && !mayBeKept(block)) {
    transaction.stopped.push_back(block);
  }
}

base::Async<bool> DesktopFormat::commitLocked(Reader &reader) {
  if (!dirty_) {
    co_return true;
  }

  // What the commit before this one took has been installed in some object by now, so this one's
  // trees reach it; see taken_.
  takenBefore_ = std::move(taken_);
  taken_.clear();

  // Free numbers at the end of the table are trimmed, so a volume whose files were removed has a
  // shorter table rather than carrying cleared slots forever. Only the end: the table is indexed by
  // number, so a hole in the middle stays.
  while (!freeObjects_.empty() && (freeObjects_.front() == nextObject_ - 1)) {
    freeObjects_.erase(freeObjects_.begin());
    --nextObject_;
  }

  // Nothing may remain here for a number beyond the table: objectAt rejects such numbers, and a
  // later create that grew the table back would find the stale entry.
  std::erase_if(objects_, [this](const auto &entry) { return entry.first >= nextObject_; });

  // Everything this commit publishes is taken here, before its first await. Every other call runs
  // while it writes (see the note on the class), and what one changes then is the next commit's:
  // clearing `dirty` only once this one finished would forget it, and reading objects as the
  // writing reached them would publish a mix, such as a directory naming an object removed after
  // the directory was written.
  Transaction transaction;
  transaction.objectCount = nextObject_;
  for (auto &[number, object] : objects_) {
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

    Publication publication;
    publication.number = number;
    publication.identity = object->identity;
    publication.header = object->header;

    // An object changed without its block list loaded (only its time, say) keeps its tree.
    publication.edited = object->loaded;
    if (publication.edited) {
      // Trimmed to the length, so blocks past the end of a file are not kept in a tree nothing
      // would walk.
      auto count = object->header.blocks();
      object->blocks.resize(static_cast<size_t>(count));

      publication.changed.assign(object->changed.begin(), object->changed.end());
      std::sort(publication.changed.begin(), publication.changed.end());
      object->changed.clear();

      // Unsettled blocks are published as they were before allocate replaced them.
      const auto &from = *object;
      publication.edit = plan(object->tree, count, publication.changed,
                              [&from](uint64_t index) { return publishedAt(from, index); });
      publication.tree = std::move(object->tree);
      object->tree = {};

      for (const auto &[index, replaced] : object->unsettled) {
        auto block = (index < count) ? object->blocks[static_cast<size_t>(index)].block : 0;
        if (block && (block != replaced.block)) {
          publication.unnamed.push_back(block);
        }
      }
    }

    object->dirty = false;
    object->publishing = publication.edited;
    transaction.objects.push_back(std::move(publication));
  }

  transaction.freed = std::move(pendingFree_);
  pendingFree_.clear();
  dirty_ = false;

  desktopfs::Checkpoint next;
  auto published = co_await publish(reader, transaction, next);

  // The object a publication was taken from, if it is still there: a removal while this wrote may
  // have freed its number for another.
  auto current = [this](const Publication &publication) -> Object * {
    for (auto &[number, object] : objects_) {
      if (number == publication.number) {
        return (object->identity == publication.identity) ? object.get() : nullptr;
      }
    }
    return nullptr;
  };

  if (!published) {
    // No checkpoint names what was written, so the changes are the next commit's again, and what
    // they freed stays held until it. What this commit stopped using is still named by the
    // checkpoint it would have replaced, and what it wrote is lost. An object removed meanwhile
    // left its tree to this commit, which frees it: the tree that checkpoint names.
    for (auto &publication : transaction.objects) {
      auto *object = current(publication);
      if (object) {
        object->publishing = false;
      }

      if (object && (object->header.type != desktopfs::kTypeNone)) {
        object->dirty = true;
        if (publication.edited) {
          object->tree = std::move(publication.tree);
          object->changed.insert(publication.changed.begin(), publication.changed.end());
        }
        continue;
      }

      giveTree(publication.tree);
    }

    // The map blocks it would have rewritten, which the next commit must.
    for (const auto &[index, count] : transaction.mapUsed) {
      mapDirty_[static_cast<size_t>(index)] = true;
    }

    pendingFree_.insert(pendingFree_.begin(), transaction.freed.begin(), transaction.freed.end());
    dirty_ = true;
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

  // The table and map as just written.
  auto adopt = [](Structure &structure, const desktopfs::ObjectHeader &header, const Edit &edit) {
    structure.header = header;
    structure.blocks.resize(static_cast<size_t>(edit.count));
    for (const auto &[index, pointer] : edit.data) {
      structure.blocks[static_cast<size_t>(index)] = pointer;
    }
    apply(structure.tree, edit);
  };

  adopt(table_, transaction.tableHeader, transaction.tableEdit);
  adopt(map_, transaction.mapHeader, transaction.mapEdit);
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
  leafObject_ = desktopfs::kObjectNone;
  leaf_.clear();
  ++leafGeneration_;

  desktop::base::logDebug(
      "Committed generation %llu: %llu changed object(s), %llu block(s) of "
      "trees, table and map.",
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

    auto &edit = publication.edit;
    std::vector<uint64_t> nodes;
    size_t used = 0;
    if (!reserve(edit.nodes.size(), nodes) || !co_await writeEdit(reader, edit, nodes, used)) {
      co_return false;
    }

    for (auto index = used; index < nodes.size(); ++index) {
      untake(nodes[index]);
    }
    transaction.written += used;

    for (const auto &node : edit.nodes) {
      stopUsing(transaction, node.was.block);
    }

    for (const auto &node : edit.dropped) {
      stopUsing(transaction, node.block);
    }

    publication.header.levels = edit.levels;
    publication.header.root = edit.root;
  }

  // From here until publishMap has decided what it writes, nothing awaits.
  //
  // The object table's blocks holding a slot this commit publishes, which are read back with those
  // slots written over them. The free map's slot is one, since its root changes with every commit.
  // A table whose length changed rewrites the block its end falls in, whose slots past the end must
  // read as cleared, and any blocks a longer table adds. Reserved before the map, which marks them.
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

  slots.emplace_back(desktopfs::kObjectFreeMap, desktopfs::ObjectHeader{});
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
  if (!reserve(rewritten.size(), tableData) || !reserve(tableEdit.nodes.size(), tableNodes)) {
    co_return false;
  }

  // The table blocks replaced and those past a shorter table's end, freed before the map is
  // written so this commit's map has them clear. They stay readable until the commit finishes,
  // since nothing is untaken before then, which lets the rewritten ones be read below.
  for (auto index : rewritten) {
    if (index < table_.blocks.size()) {
      stopUsing(transaction, table_.blocks[static_cast<size_t>(index)].block);
    }
  }

  for (auto index = tableBlocks; index < table_.blocks.size(); ++index) {
    stopUsing(transaction, table_.blocks[static_cast<size_t>(index)].block);
  }

  for (const auto &node : tableEdit.nodes) {
    stopUsing(transaction, node.was.block);
  }

  for (const auto &node : tableEdit.dropped) {
    stopUsing(transaction, node.block);
  }

  // Blocks the map leaves clear that stay in use: unsettled replacements, which the checkpoint does
  // not reference, so a volume stopped before they settle has nothing using them. Both those the
  // transaction took and those allocated since, which settling or replacing may have made
  // different blocks.
  std::vector<uint64_t> holding;
  for (const auto &publication : transaction.objects) {
    holding.insert(holding.end(), publication.unnamed.begin(), publication.unnamed.end());
  }

  // And the blocks of objects this commit publishes as cleared, because no name reached them when
  // it started, whether or not one has since, and those of objects being created since. Not an
  // object orphaned since: this commit publishes it with the name it had when it started, and its
  // blocks with it. An orphan's blocks include those its unsettled blocks replaced, which no
  // published tree names either.
  for (const auto &[number, object] : objects_) {
    for (const auto &[index, replaced] : object->unsettled) {
      if (index < object->blocks.size()) {
        auto block = object->blocks[static_cast<size_t>(index)].block;
        if (block && (block != replaced.block)) {
          holding.push_back(block);
        }
      }
    }

    auto waiting = !object->named && !object->orphaned;
    for (const auto &unnamed : transaction.unnamed) {
      waiting |= (unnamed.number == number) && (unnamed.identity == object->identity);
    }

    if (waiting) {
      for (const auto &pointer : object->blocks) {
        holding.push_back(pointer.block);
      }

      for (const auto &[index, replaced] : object->unsettled) {
        holding.push_back(replaced.block);
      }
    }
  }

  if (!co_await publishMap(reader, transaction, holding)) {
    co_return false;
  }

  // The table blocks: what the last checkpoint had in each, with this commit's slots written over
  // it. A block past the old end starts as cleared slots, and slots past the new end are cleared,
  // since they are not part of the table and must not be readable if it grows back over them.
  for (auto &[number, header] : slots) {
    if (number == desktopfs::kObjectFreeMap) {
      header = transaction.mapHeader;
    }
  }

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

  size_t used = 0;
  if (!co_await writeEdit(reader, tableEdit, tableNodes, used)) {
    co_return false;
  }

  for (auto index = used; index < tableNodes.size(); ++index) {
    untake(tableNodes[index]);
  }
  transaction.written += rewritten.size() + used;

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
  next.snapshotTable = checkpoint_.snapshotTable;
  next.time = checkpoint_.time;
  next.table = transaction.tableHeader;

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

  memcpy(held.data(), slot, desktopfs::kBlockSize);
  auto where = superblock_.checkpointFirst + (next.generation % superblock_.checkpointCount);
  if (!co_await reader.write(deviceBlock(where), perBlock_, held)) {
    co_return false;
  }

  co_return co_await reader.flush();
}

base::Async<bool> DesktopFormat::publishMap(Reader &reader, Transaction &transaction,
                                            const std::vector<uint64_t> &held) {
  // Nothing awaits until the map's blocks are decided and their contents copied, so nothing
  // allocates or frees meanwhile. The map blocks to rewrite are those changed since the last commit
  // wrote the map, those in which the last commit's map has bits clear that are set here, and those
  // holding a bit this one clears.
  auto mapBlocks = map_.blocks.size();
  std::vector<bool> rewriting(mapBlocks, false);
  for (auto index : mapCleared_) {
    rewriting[static_cast<size_t>(index)] = true;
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

    edit = plan(map_.tree, mapBlocks, changed,
                [this](uint64_t index) { return map_.blocks[static_cast<size_t>(index)]; });

    auto wanted = changed.size() + edit.nodes.size();
    std::vector<uint64_t> more;
    if ((own.size() < wanted) && !reserve(wanted - own.size(), more)) {
      for (auto block : own) {
        untake(block);
      }
      co_return false;
    }
    own.insert(own.end(), more.begin(), more.end());

    replacing.clear();
    for (auto index : changed) {
      replacing.push_back(map_.blocks[index].block);
    }

    for (const auto &node : edit.nodes) {
      replacing.push_back(node.was.block);
    }

    auto added = false;
    for (auto block : own) {
      added |= rewrite(block);
    }

    for (auto block : replacing) {
      added |= !mayBeKept(block) && rewrite(block);
    }

    if (!added) {
      break;
    }
  }

  std::fill(mapDirty_.begin(), mapDirty_.end(), false);
  for (auto block : replacing) {
    stopUsing(transaction, block);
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
  size_t used = 0;
  if (!co_await writeEdit(reader, edit, nodes, used)) {
    co_return false;
  }

  for (auto index = used; index < nodes.size(); ++index) {
    untake(nodes[index]);
  }
  transaction.written += changed.size() + used;

  transaction.mapHeader = desktopfs::ObjectHeader{};
  transaction.mapHeader.type = desktopfs::kTypeFile;
  transaction.mapHeader.size = freeMap_.size();
  transaction.mapHeader.levels = edit.levels;
  transaction.mapHeader.root = edit.root;
  transaction.mapEdit = std::move(edit);
  co_return true;
}

base::Async<Extent> DesktopFormat::extent(Reader &reader, Inode file, uint64_t offset,
                                          ExtentUse use) {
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
  // two agree for unmodified objects.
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

  // Only a loaded object has unwritten blocks, and only a read is sent elsewhere for them.
  auto reading = object->loaded && (use == ExtentUse::kRead) && !object->unwritten.empty();
  auto blockAt = [&](size_t at) {
    return reading ? contents(*object, at).block : (*pointers)[at].block;
  };

  auto first = blockAt(slot);

  // As far as the run extends: consecutive blocks, or consecutive holes. Either is a run the caller
  // can handle in one step, and reporting one block at a time would be the slow read path this
  // format avoids.
  auto blocks = uint64_t{1};
  auto limit = header.blocks() - index;
  while ((blocks < limit) && (slot + blocks < pointers->size())) {
    auto next = blockAt(slot + blocks);
    if (first ? (next != first + blocks) : (next != 0)) {
      break;
    }
    ++blocks;
  }

  // Whole blocks, which is what a run consists of and what a checksum covers. The last block of a
  // file extends past its last byte; that slack is read with the rest and zeroed by the library,
  // and written with the rest, since a block with an untouched tail would no longer match its hash.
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
