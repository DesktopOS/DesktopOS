/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   desktopfs as a file system format
 *   Desktop Core Program
 **********************************************************/
#include "desktopformat.h"

#include <base/log.h>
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
  auto root = co_await headerOf(reader, desktopfs::kObjectRoot);
  if (!root.found || (root.header.type != desktopfs::kTypeDirectory)) {
    desktop::base::logError("The volume's root is missing or is not a directory.");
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

  leafObject_ = desktopfs::kObjectNone;
  leaf_.clear();

  if (!header.levels) {
    leaf_.push_back(header.root);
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
      leaf_.assign(desktopfs::kFanout, desktopfs::Pointer{});
    } else {
      if (!co_await readBlock(reader, pointer, node)) {
        co_return false;
      }

      leaf_.reserve(desktopfs::kFanout);
      for (uint32_t slot = 0; slot < desktopfs::kFanout; ++slot) {
        leaf_.push_back(desktopfs::readPointer(node, slot));
      }
    }
  }

  leafObject_ = object;
  leafFirst_ = first;
  leafCount_ = leaf_.size();
  co_return true;
}

base::Async<bool> DesktopFormat::readObject(Reader &reader, const desktopfs::ObjectHeader &header,
                                            std::vector<uint8_t> &into) {
  into.assign(static_cast<size_t>(header.blocks()) * desktopfs::kBlockSize, 0);

  for (uint64_t index = 0; index < header.blocks(); ++index) {
    desktopfs::Pointer pointer;
    if (!co_await pointerAt(reader, header, index, pointer)) {
      co_return false;
    }

    // A hole reads as the zeroes the buffer already holds.
    if (!pointer.block) {
      continue;
    }

    if (!co_await readBlock(reader, pointer, into.data() + index * desktopfs::kBlockSize)) {
      co_return false;
    }
  }

  co_return true;
}

base::Async<DesktopFormat::Found> DesktopFormat::headerOf(Reader &reader, Inode object) {
  Found answer;

  if ((object == desktopfs::kObjectNone) || (object >= checkpoint_.nextObject)) {
    co_return answer;
  }

  for (const auto &known : headers_) {
    if (known.first == object) {
      answer.header = known.second;
      answer.found = true;
      co_return answer;
    }
  }

  auto at = object * desktopfs::kObjectHeaderSize;
  if (at + desktopfs::kObjectHeaderSize > checkpoint_.table.size) {
    co_return answer;
  }

  desktopfs::Pointer pointer;
  if (!co_await pointerAt(reader, checkpoint_.table, at / desktopfs::kBlockSize, pointer)) {
    co_return answer;
  }

  // An object table with a hole in it is a table that has lost an object, which is corruption
  // rather than a sparse file: it is written whole by whoever wrote the checkpoint.
  if (!pointer.block) {
    co_return answer;
  }

  uint8_t block[desktopfs::kBlockSize];
  if (!co_await readBlock(reader, pointer, block)) {
    co_return answer;
  }

  if (!desktopfs::readObjectHeader(block + (at % desktopfs::kBlockSize), answer.header)) {
    co_return answer;
  }

  headers_.emplace_back(object, answer.header);
  answer.found = true;
  co_return answer;
}

base::Async<bool> DesktopFormat::list(Reader &reader, Inode directory, std::vector<Entry> &into) {
  auto found = co_await headerOf(reader, directory);
  if (!found.found || (found.header.type != desktopfs::kTypeDirectory)) {
    co_return false;
  }

  std::vector<uint8_t> bytes;
  if (!co_await readObject(reader, found.header, bytes)) {
    co_return false;
  }

  for (size_t start = 0; start + desktopfs::kBlockSize <= bytes.size();
       start += desktopfs::kBlockSize) {
    const auto *block = bytes.data() + start;
    size_t offset = 0;
    desktopfs::Record record;

    while (desktopfs::readRecord(block, offset, record)) {
      // A record whose object is zero is one that was removed and whose space may be reused. It is
      // not the end of anything, so the scan carries on past it.
      if (!record.object) {
        continue;
      }

      auto about = co_await headerOf(reader, record.object);
      if (!about.found) {
        desktop::base::logWarning("A directory names object %llu, which this volume does not hold.",
                                  static_cast<unsigned long long>(record.object));
        continue;
      }

      Entry entry;
      entry.name = record.name;
      entry.inode = record.object;
      entry.size = about.header.size;
      entry.kind = kindOf(about.header.type);
      entry.executable = about.header.executable();
      entry.modified = about.header.modified;
      entry.readOnly = about.header.readOnly();
      into.push_back(std::move(entry));
    }
  }

  co_return true;
}

base::Async<bool> DesktopFormat::readLink(Reader &reader, Inode link, std::string &into) {
  auto found = co_await headerOf(reader, link);
  if (!found.found || (found.header.type != desktopfs::kTypeSymlink)) {
    co_return false;
  }

  // A link's target is the whole of its contents, so it is read the way anything small is. A target
  // longer than a path can be is refused here rather than handed on: what would follow is a walk of
  // something nothing could have written.
  if (found.header.size > desktopfs::kBlockSize) {
    co_return false;
  }

  std::vector<uint8_t> bytes;
  if (!co_await readObject(reader, found.header, bytes)) {
    co_return false;
  }

  into.assign(reinterpret_cast<const char *>(bytes.data()), static_cast<size_t>(found.header.size));
  co_return !into.empty();
}

base::Async<Extent> DesktopFormat::extent(Reader &reader, Inode file, uint64_t offset) {
  Extent answer;

  auto found = co_await headerOf(reader, file);
  if (!found.found) {
    co_return answer;
  }

  const auto &header = found.header;
  if (offset >= header.size) {
    co_return answer;
  }

  auto index = offset / desktopfs::kBlockSize;
  if (!co_await leafFor(reader, header, file, index)) {
    co_return answer;
  }

  auto slot = static_cast<size_t>(index - leafFirst_);
  if (slot >= leaf_.size()) {
    co_return answer;
  }

  auto first = leaf_[slot].block;

  // As far as the run goes: consecutive blocks while there are blocks, and consecutive holes while
  // there are holes. Both are runs the caller can act on in one step, and telling it about them one
  // block at a time would be the read path this format exists to avoid.
  auto blocks = uint64_t{1};
  auto limit = header.blocks() - index;
  while ((blocks < limit) && (slot + blocks < leaf_.size())) {
    auto next = leaf_[slot + blocks].block;
    if (first ? (next != first + blocks) : (next != 0)) {
      break;
    }
    ++blocks;
  }

  // Trimmed to what the file actually covers, so that the last block of a file does not offer the
  // slack past its length as though it were part of it.
  auto length = blocks * desktopfs::kBlockSize;
  auto within = header.size - index * desktopfs::kBlockSize;
  if (length > within) {
    length = within;
  }

  // Whole device blocks, because that is what a transfer moves. A file whose last block is partly
  // used is read whole and the library zeroes the tail.
  auto blockSize = reader.blockSize();
  length = (length + blockSize - 1) / blockSize * blockSize;

  answer.block = first ? deviceBlock(first) : 0;
  answer.length = length;
  co_return answer;
}
} // namespace desktop::filesystem
