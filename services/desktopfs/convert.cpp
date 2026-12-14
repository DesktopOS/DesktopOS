/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs's conversion to another key
 *   Desktop Core Program
 **********************************************************/
#include "desktopformat.h"

#include <algorithm>
#include <base/log.h>
#include <string.h>

// Converting a mounted volume to another key generation, or to the clear, in place. See
// services/storage.md#converting.
//
// convert() starts it: from then on everything is written under the new generation, and every
// checkpoint records the conversion (kFeatureConverting), so a mount goes on with it. The pass goes
// over the objects in order of number, writing each data block under another generation again into
// a new block, as writeback would, and marking each node under another generation changed, so the
// commit that publishes the object writes the node again. Checkpoints record how far it has got.
// Once every object is done, the commit that finishes it writes what of the volume's own structures
// is still under another generation, and records no conversion.
//
// What is written under the old generation after convert() switched is only what was being written
// then: writeback the library had under way, which the library waits out before it asks for the
// pass (Volume::convert), and directory changes, which convert() waits out by taking naming_. Each
// piece holds naming_ and committing_, so no commit publishes part of a piece and no directory
// changes while its blocks are rewritten.
namespace desktop::filesystem {
namespace {

// What a piece rewrites, or objects it goes over, as a scrub's piece reads: what a commit, an fsync
// or a directory change may wait for it.
constexpr uint64_t kConvertPiece = 1024;

// How many pieces go by between the commits the pass makes, which record how far it has got and
// free the blocks it replaced: 16 MB. Nothing else commits a volume nothing writes to.
constexpr unsigned kPiecesPerCommit = 4;

bool same(const desktopfs::Pointer &one, const desktopfs::Pointer &other) {
  return (one.block == other.block) && (one.birth == other.birth) && (one.key == other.key) &&
         (one.check == other.check);
}
} // namespace

base::Async<bool> DesktopFormat::convert(Reader &reader, uint16_t generation, const uint8_t *key,
                                         size_t length) {
  if (locked_ || halted_ || readOnly() || reader.readOnly() || !committing_ || !naming_) {
    co_return false;
  }
  if (generation ? (length != desktopfs::kCipherKeySize) : (length != 0)) {
    co_return false;
  }

  std::unique_ptr<desktopfs::Cipher> cipher;
  if (generation) {
    cipher = std::make_unique<desktopfs::Cipher>();
    if (!cipher->setKey(key)) {
      desktop::base::logError("%s cannot be encrypted: this processor has no AES instructions.",
                              superblock_.label.c_str());
      co_return false;
    }
  }

  // No directory part way through a change, and no commit or intent log record being written, while
  // the key changes.
  auto naming = co_await naming_->lock();
  auto held = co_await committing_->lock();
  if (halted_ || converting_ || (generation == key_)) {
    co_return false;
  }

  // A snapshot keeps blocks under the key they were written with, which a conversion leaving that
  // key could not let go of.
  if (newest_) {
    desktop::base::logWarning(
        "%s holds snapshots, which keep blocks under its key; it is converted "
        "once they are forgotten.",
        superblock_.label.c_str());
    co_return false;
  }

  if (cipher) {
    ciphers_[generation] = std::move(cipher);
  }
  converting_ = true;
  convertFrom_ = key_;
  key_ = generation;
  convertObject_ = desktopfs::kObjectRoot;
  convertIndex_ = 0;
  convertFinishing_ = false;
  convertRewritten_ = 0;
  convertStopped_.clear();
  convertLoaded_.clear();
  desktop::base::logInfo("%s is being converted from key generation %u to %u.",
                         superblock_.label.c_str(), static_cast<unsigned>(convertFrom_),
                         static_cast<unsigned>(key_));

  // Recorded at once, since from here blocks go to the device under the new generation, which a
  // mount from the checkpoint before would not ask for. A commit that fails leaves it to the next.
  dirty_ = true;
  co_return co_await commitLocked(reader);
}

bool DesktopFormat::encryption(Encryption &into) const {
  if (superblock_.sealed()) {
    return false;
  }

  // A locked volume's conversion is in the part of its checkpoint it cannot read yet.
  into = {};
  into.key = locked_ ? checkpoint_.key : key_;
  into.converting = converting_ && !locked_;
  into.from = into.converting ? convertFrom_ : 0;
  into.done = into.converting ? std::min(convertObject_, nextObject_) : 0;
  into.total = into.converting ? nextObject_ : 0;
  into.rewritten = convertRewritten_;
  into.stopped = convertStopped_;
  return true;
}

base::Async<bool> DesktopFormat::convertPass(Reader &reader) {
  if (!converting_ || locked_ || halted_ || !convertTurn_ || !naming_ || !committing_) {
    co_return false;
  }

  auto turn = co_await convertTurn_->lock();
  auto stopped = std::move(convertStopped_);
  convertStopped_.clear();
  unsigned pieces = 0;
  for (;;) {
    if (!converting_) {
      co_return true;
    }
    if (!co_await reader.quiet()) {
      co_return false;
    }

    auto ok = true;
    auto more = false;
    {
      auto naming = co_await naming_->lock();
      auto held = co_await committing_->lock();
      if (!converting_ || halted_) {
        co_return !halted_;
      }
      more = co_await convertPiece(reader, ok);
      if (ok && more && (++pieces % kPiecesPerCommit == 0)) {
        ok = co_await commitLocked(reader);
        if (!ok) {
          convertStopped_ = "a commit failed";
        }
      }

      // Every object done. A loaded one still holding a block under another generation would be
      // lost with that generation's key, so it is gone over again, whatever left it so.
      if (ok && !more) {
        for (const auto &[number, object] : objects_) {
          auto left = false;
          object->blocks.each([&](uint64_t, const desktopfs::Pointer &pointer) {
            left = left || (pointer.key != key_);
          });
          if (object->loaded && object->named && !object->orphaned && left) {
            desktop::base::logError("Object %llu of %s still has blocks under the key it is "
                                    "leaving, and is converted again.",
                                    static_cast<unsigned long long>(number),
                                    superblock_.label.c_str());
            convertObject_ = number;
            convertIndex_ = 0;
            more = true;
            break;
          }
        }
      }

      // Then the structures no commit writes again, and the commit that finishes it.
      if (ok && !more) {
        convertFinishing_ = true;
        ok = co_await refreshStructures(reader);
        if (ok) {
          dirty_ = true;
          ok = co_await commitLocked(reader);
        }
        if (!ok) {
          convertFinishing_ = false;
          if (convertStopped_.empty()) {
            convertStopped_ = "the commit finishing it failed";
          }
        }
      }
    }

    // Said once, not each time a stopped pass is asked again and stops for the same reason.
    if (!ok) {
      if (convertStopped_ != stopped) {
        desktop::base::logWarning("Converting %s stopped: %s.", superblock_.label.c_str(),
                                  convertStopped_.c_str());
      }
      co_return false;
    }
    if (!more) {
      co_return true;
    }
  }
}

base::Async<bool> DesktopFormat::convertPiece(Reader &reader, bool &ok) {
  unloadConverted();

  uint64_t budget = kConvertPiece;
  while (budget && (convertObject_ < nextObject_)) {
    auto number = convertObject_;
    auto *object = co_await objectAt(reader, number);

    // A number no object has; an object being made, all of whose blocks are new; and an orphan,
    // which no checkpoint names: nothing to rewrite.
    if (!object || !object->named || object->orphaned) {
      ++convertObject_;
      convertIndex_ = 0;
      --budget;
      continue;
    }

    if (!object->loaded) {
      if (!co_await load(reader, *object)) {
        convertStopped_ = "object " + std::to_string(number) + " could not be read";
        ok = false;
        co_return false;
      }
      convertLoaded_.emplace_back(number, object->identity);
    }

    // Its data blocks under another generation, from where the last piece stopped, as many as this
    // one has left. A run let go of is read back as the scan reaches it.
    std::vector<uint64_t> indices;
    auto index = convertIndex_;
    while ((index < object->blocks.size()) && (indices.size() < budget)) {
      auto until = heldUntil(*object, index, object->blocks.size());
      if (until == index) {
        auto identity = object->identity;
        if (co_await ensure(reader, *object, index, index + 1)) {
          object = co_await objectAt(reader, number);
        }
        if (!object || (object->identity != identity)) {
          convertStopped_ = "object " + std::to_string(number) + " could not be read";
          ok = false;
          co_return false;
        }
        continue;
      }

      const auto &blocks = object->blocks;
      for (index = blocks.next(index); (index < until) && (indices.size() < budget);
           index = blocks.next(index + 1)) {
        if (blocks[index].key != key_) {
          indices.push_back(index);
        }
      }
      index = std::min(index, until);
    }
    if (!indices.empty()) {
      if (!co_await convertBlocks(reader, *object, indices)) {
        ok = false;
        co_return false;
      }
      budget -= indices.size();
    }
    convertIndex_ = index;

    // Then the nodes above them, which the next commit writes.
    if (index >= object->blocks.size()) {
      if (!co_await markStaleNodes(reader, *object)) {
        convertStopped_ = "object " + std::to_string(number) + " could not be read";
        ok = false;
        co_return false;
      }
      ++convertObject_;
      convertIndex_ = 0;
      budget -= std::min<uint64_t>(budget, 1);
    }
  }

  co_return convertObject_ < nextObject_;
}

base::Async<bool> DesktopFormat::convertBlocks(Reader &reader, Object &object,
                                               const std::vector<uint64_t> &indices) {
  constexpr size_t kBlock = desktopfs::kBlockSize;
  auto metadata = object.header.type != desktopfs::kTypeFile;
  auto key = key_;

  // The pointers as they are now. Each new block goes in place of its own only if that is still
  // there: a file written meanwhile has a block of its own there already, under the new key.
  std::vector<desktopfs::Pointer> from;
  for (auto index : indices) {
    from.push_back(blockOf(object, index));
  }

  // A background buffer, whose transfers go through the reader's second connection and past its
  // cache, as a scrub's do.
  auto held = co_await reader.claimBackground();
  if (!held) {
    convertStopped_ = "no buffer could be had";
    co_return false;
  }
  auto slots = held.size() / kBlock;
  std::vector<uint8_t> copy(kBlock);

  uint64_t goal = 0;
  for (size_t first = 0; first < from.size();) {
    auto count = std::min(slots, from.size() - first);

    // Read together, and failing that each alone, then decrypted and checked. One that does not
    // match is read through readBlock, which falls back to a mirrored block's copy; failing that it
    // is rewritten as it reads, and stays damaged, rather than holding the conversion up. One the
    // device cannot read stops it, since a device failing or gone reads nothing.
    std::vector<Reader::Segment> segments;
    for (size_t at = 0; at < count; ++at) {
      segments.push_back({deviceBlock(from[first + at].block), perBlock_, at * kBlock, 0});
    }
    auto whole = co_await reader.readSegments(segments, held);
    for (size_t at = 0; at < count; ++at) {
      const auto &pointer = from[first + at];
      auto *bytes = held.data() + at * kBlock;
      if (pointer.key && !ciphers_.contains(pointer.key)) {
        convertStopped_ = "a block is under key generation " + std::to_string(pointer.key) +
                          ", which the volume was not given";
        co_return false;
      }

      auto read = whole || co_await reader.readSegments({segments[at]}, held);
      if (read && decipher(pointer.key, pointer.block, bytes) &&
          (checkOf(bytes) == pointer.check)) {
        continue;
      }
      if (co_await readBlock(reader, pointer, copy.data())) {
        memcpy(bytes, copy.data(), kBlock);
        continue;
      }
      if (!read) {
        convertStopped_ = "block " + std::to_string(pointer.block) + " could not be read";
        co_return false;
      }
      desktop::base::logWarning("Block %llu of %s does not match the pointer naming it, and is "
                                "converted as it reads.",
                                static_cast<unsigned long long>(pointer.block),
                                superblock_.label.c_str());
    }

    // A new block for each: a file's next to the one before, as writeback places them, and a
    // directory's or a link's with its partner. When there are not enough, a commit frees what the
    // blocks converted so far replaced, and they are taken again.
    std::vector<uint64_t> places;
    for (auto attempt = 0; attempt < 2; ++attempt) {
      for (size_t at = 0; at < count; ++at) {
        auto near = places.empty() ? goal : blockAt(places.back()) + 1;
        auto place = metadata ? takeData(&object, false, 0, 0, true)
                              : takeData(&object, false, near, count - at);
        if (!place) {
          break;
        }
        places.push_back(place);
      }
      if (places.size() == count) {
        break;
      }

      for (auto place : places) {
        untake(place);
      }
      places.clear();
      if (attempt || pendingFree_.empty() || !co_await commitLocked(reader)) {
        break;
      }
    }
    if (places.size() != count) {
      convertStopped_ = "it needs more free space";
      co_return false;
    }

    // Each under the new generation and its new block's tweak, written in runs of consecutive
    // blocks; a mirrored one's copy holds the same bytes.
    for (size_t at = 0; at < count; ++at) {
      encipher(key, blockAt(places[at]), held.data() + at * kBlock);
    }
    for (size_t at = 0; at < count;) {
      auto start = blockAt(places[at]);
      auto mirrored = (places[at] & kPlaceMirrored) != 0;
      size_t run = 1;
      while (!mirrored && (at + run < count) && (places[at + run] == start + run)) {
        ++run;
      }

      auto written = co_await reader.writeFrom(
          deviceBlock(start), static_cast<uint32_t>(run * perBlock_), held, at * kBlock);
      if (written && mirrored) {
        written =
            co_await reader.writeFrom(deviceBlock(partner(start)), perBlock_, held, at * kBlock);
      }
      if (!written) {
        for (auto place : places) {
          untake(place);
        }
        convertStopped_ = "the device failed a write";
        co_return false;
      }
      at += run;
    }

    // In place of what each had, freed once the next commit no longer names it.
    for (size_t at = 0; at < count; ++at) {
      auto index = indices[first + at];
      const auto &was = from[first + at];
      if ((index >= object.blocks.size()) || !same(object.blocks[index], was)) {
        untake(places[at]);
        continue;
      }

      give(was);
      auto flags =
          static_cast<uint16_t>((was.flags & ~desktopfs::kPointerMirrored) |
                                ((places[at] & kPlaceMirrored) ? desktopfs::kPointerMirrored : 0));
      object.blocks.set(index, {blockAt(places[at]), was.check, 0, flags, key});
      markChanged(object, index);
      ++convertRewritten_;
    }
    changed(object);

    goal = blockAt(places.back()) + 1;
    first += count;
  }

  co_return true;
}

base::Async<bool> DesktopFormat::markStaleNodes(Reader &reader, Object &object) {
  // A node is rewritten by marking the first block below it, whose run is read back if it was let
  // go of.
  auto number = object.number;
  auto identity = object.identity;
  auto count = object.header.blocks();
  std::vector<uint64_t> firsts;
  for (size_t level = 0; level < object.tree.levels.size(); ++level) {
    object.tree.levels[level].each([&](uint64_t at, const desktopfs::Pointer &node) {
      auto first = at << (desktopfs::kFanoutShift * (level + 1));
      if ((node.key != key_) && (first < count)) {
        firsts.push_back(first);
      }
    });
  }
  if (firsts.empty()) {
    co_return true;
  }

  auto *held = &object;
  for (auto first : firsts) {
    if (!co_await ensure(reader, *held, first, first + 1)) {
      co_return false;
    }
    held = co_await objectAt(reader, number);
    if (!held || (held->identity != identity)) {
      co_return false;
    }
  }
  for (auto first : firsts) {
    markChanged(*held, first);
  }
  changed(*held);
  co_return true;
}

void DesktopFormat::unloadConverted() {
  std::erase_if(convertLoaded_, [this](const std::pair<Inode, uint64_t> &entry) {
    auto known = objects_.find(entry.first);
    if ((known == objects_.end()) || (known->second->identity != entry.second) ||
        !known->second->loaded) {
      return true;
    }

    // Only a file as the last commit published it, which the pass is not going over and nothing
    // else uses: anything else keeps its block list, as an object loaded otherwise does.
    auto &object = *known->second;
    if ((object.header.type != desktopfs::kTypeFile) || (object.number == convertObject_) ||
        object.dirty || object.publishing || object.busy || !object.changed.empty() ||
        !object.placed.empty() || !object.reserved.empty() || !object.named || object.orphaned) {
      return false;
    }

    object.header.occupied = object.blocks.count();
    object.header.counted = true;
    object.blocks.clear();
    object.tree = {};
    object.trimmed = kUntrimmed;
    object.loaded = false;
    return true;
  });
}

std::vector<uint64_t> DesktopFormat::stale(const Structure &structure) const {
  std::vector<uint64_t> indices;
  for (size_t index = 0; index < structure.blocks.size(); ++index) {
    const auto &pointer = structure.blocks[index];
    if (pointer.block && (pointer.key != key_)) {
      indices.push_back(index);
    }
  }

  for (size_t level = 0; level < structure.tree.levels.size(); ++level) {
    const auto &nodes = structure.tree.levels[level];
    for (size_t at = 0; at < nodes.size(); ++at) {
      auto first = uint64_t{at} << (desktopfs::kFanoutShift * (level + 1));
      if (nodes[at].block && (nodes[at].key != key_) && (first < structure.blocks.size())) {
        indices.push_back(first);
      }
    }
  }

  std::sort(indices.begin(), indices.end());
  indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
  return indices;
}

base::Async<bool> DesktopFormat::refreshStructures(Reader &reader) {
  // Each holds nothing without a snapshot, which a conversion has none of, unless what forgetting
  // the last one left: written afresh, with what it holds, if any block of it is under another key.
  // The checkpoint names their headers, so the next commit publishes them.
  for (auto *structure : {&snapshots_, &dead_, &kept_}) {
    if (stale(*structure).empty()) {
      continue;
    }

    std::vector<uint8_t> bytes;
    if (!co_await readData(reader, structure->blocks, bytes)) {
      convertStopped_ = "the volume's own structures could not be read";
      co_return false;
    }
    bytes.resize(static_cast<size_t>(structure->header.size));

    Structure fresh;
    if (!co_await writeStructure(reader, bytes, false, fresh)) {
      convertStopped_ = "it needs more free space";
      co_return false;
    }
    giveStructure(*structure);
    *structure = std::move(fresh);
  }
  co_return true;
}
} // namespace desktop::filesystem
